/**
 * @file http1_pipeline.c
 * @brief HTTP/1.1 post-response cleanup and pipeline logic.
 */

#include <assert.h>
#include <llhttp.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal/internal.h"
#include "internal/srv_internal.h"
#include "internal/ctx_internal.h"
#include "base/header_map.h"
#include "csilk/core/http/h2.h"
#include "http/h1/http1_internal.h"
#include "internal/srv_impl.h"

/* --- Pipelined request tail --- */

/** @brief Append bytes to the client's pending pipelined tail.
 *
 * The bytes are copied out of the (soon-to-be-released) read buffer so they
 * survive until the current response completes. */
CSILK_INTERNAL int
_csilk_client_buffer_pipeline(csilk_client_t* client, const char* data, size_t len)
{
    if (!client || !data || len == 0) {
        return 0;
    }
    char* nb = realloc(client->pipeline_buf, client->pipeline_len + len);
    if (!nb) {
        return -1;
    }
    memcpy(nb + client->pipeline_len, data, len);
    client->pipeline_buf = nb;
    client->pipeline_len += len;
    return 0;
}

/** @brief Dispatch buffered pipelined requests after a response is produced.
 *
 * Must run OUTSIDE llhttp_execute() (the parser may not be re-entered from a
 * callback). Each buffered chunk is registered with the context so zero-copy
 * views stay valid through dispatch, then released once parsing returns. */
CSILK_INTERNAL void
_csilk_client_drain_pipeline(csilk_client_t* client)
{
    if (!client || client->pipeline_draining || client->pipeline_len == 0) {
        return;
    }

    extern void on_close(csilk_io_handle_t * handle);
    llhttp_t*   parser = _csilk_client_parser(client);

    client->pipeline_draining = 1;
    while (client->pipeline_len > 0) {
        /* Only parse the next request once the previous one has fully
         * completed (post-response set state back to READING). An async
         * handler leaves the context in use, so defer until it finishes. */
        if (_csilk_conn_get_state(client) != CSILK_CONN_READING) {
            break;
        }

        char*  buf = client->pipeline_buf;
        size_t len = client->pipeline_len;
        client->pipeline_buf = NULL;
        client->pipeline_len = 0;

        if (!client->ctx.arena && client->owner_pool) {
            extern csilk_arena_t* pool_get_arena(worker_pool_t * wp);
            client->ctx.arena = pool_get_arena(client->owner_pool);
        }
        if (_csilk_ctx_register_read_buffer(&client->ctx, buf) != 0) {
            free(buf);
            if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
            }
            break;
        }

        client->in_read_execute = 1;
        enum llhttp_errno err = llhttp_execute(parser, buf, len);
        client->in_read_execute = 0;

        const char* pos = llhttp_get_error_pos(parser);
        size_t      consumed =
            (pos && pos >= buf && (size_t)(pos - buf) <= len) ? (size_t)(pos - buf) : len;

        if (consumed > 0 && consumed < len && err != HPE_PAUSED_UPGRADE) {
            if (_csilk_client_buffer_pipeline(client, buf + consumed, len - consumed) != 0) {
                client->msg_active = 0;
                _csilk_ctx_release_read_buffers(&client->ctx);
                break;
            }
        }
        bool fatal_parse_err = (err != HPE_OK && err != HPE_PAUSED && err != HPE_PAUSED_UPGRADE &&
                                err != HPE_CLOSED_CONNECTION);
        if (!client->msg_active || err == HPE_PAUSED_UPGRADE || fatal_parse_err) {
            if (err == HPE_PAUSED_UPGRADE || fatal_parse_err) {
                client->msg_active = 0;
            }
            _csilk_ctx_release_read_buffers(&client->ctx);
        }

        if (err == HPE_PAUSED_UPGRADE) {
            break;
        }
        if (err != HPE_OK && err != HPE_PAUSED) {
            CSILK_LOG_E("Connection: pipelined parse error: %s", llhttp_errno_name(err));
            if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
            }
            break;
        }
        if (err == HPE_PAUSED) {
            if (consumed == 0) {
                /* Parser was already paused at entry; resuming without
                 * progress would spin. Drop the tail and stop. */
                break;
            }
            llhttp_resume(parser);
        }
    }
    client->pipeline_draining = 0;

    if (_csilk_conn_get_state(client) == CSILK_CONN_READING &&
        !csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
        extern void _csilk_client_read_start(csilk_client_t * client);
        _csilk_client_read_start(client);
    }
}

/* --- Post-response cleanup --- */

CSILK_INTERNAL void
_csilk_handle_post_response(csilk_client_t* client, int keep_alive)
{
    csilk_io_timer_stop(&client->read_timer);

    unsigned int write_timeout = _csilk_server_get_write_timeout_ms(client->server);
    if (write_timeout > 0) {
        extern void on_write_timeout(csilk_io_timer_t * handle);
        csilk_io_timer_start(&client->write_timer, on_write_timeout, write_timeout, 0);
    }

    int   is_ws = client->ctx.is_websocket;
    int   is_sse = client->ctx.is_sse;
    void* ws_msg_cb = client->ctx.on_ws_message;
    void* ws_send_cb = client->ctx.on_ws_send;

    extern void _csilk_trigger_hooks(csilk_server_t * s, csilk_ctx_t * c, csilk_hook_type_t type);
    extern void csilk_ctx_cleanup(csilk_ctx_t * c);
    _csilk_trigger_hooks(client->server, &client->ctx, CSILK_HOOK_REQUEST_END);

    csilk_ctx_cleanup(&client->ctx);

    if (is_ws) {
        client->ctx.is_websocket = is_ws;
        client->ctx.on_ws_message = ws_msg_cb;
        client->ctx.on_ws_send = ws_send_cb;
    }
    if (is_sse) {
        client->ctx.is_sse = 1;
    }

    if (client->ctx.is_websocket || client->ctx.is_sse) {
        return;
    }

    /* Idle keep-alive arena recycling: release arena back to pool while idling */
    if (keep_alive && client->ctx.arena && client->owner_pool) {
        extern void pool_put_arena(worker_pool_t * wp, csilk_arena_t * arena);
        pool_put_arena(client->owner_pool, client->ctx.arena);
        client->ctx.arena = NULL;
    }

    CSILK_LOG_I("_csilk_handle_post_response called, keep_alive=%d", keep_alive);
    if (keep_alive) {
        /* If the server is shutting down and this handle was already queued
         * for close, restarting the read here would resurrect a closing
         * connection (read callback firing on a recycled client). */
        if (csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
            CSILK_LOG_I("_csilk_handle_post_response: handle closing, skipping read restart");
            return;
        }
        CSILK_LOG_I("_csilk_handle_post_response: restarting read");
        extern void _csilk_conn_set_state(csilk_client_t * client, csilk_conn_state_t new_state);
        extern void on_idle_timeout(csilk_io_timer_t * handle);
        extern void _csilk_client_read_start(csilk_client_t * client);
        _csilk_conn_set_state(client, CSILK_CONN_READING);
        unsigned int idle_timeout = _csilk_server_get_idle_timeout_ms(client->server);
        csilk_io_timer_start(&client->timer, on_idle_timeout, idle_timeout, 0);
        if (client->pipeline_draining) {
            /* The outer drain loop owns parser resume and read restart. */
            return;
        }
        llhttp_resume(_csilk_client_parser(client));
        _csilk_client_read_start(client);
        /* A pipelined tail may have been buffered while an async handler was
         * still running; drain it now that the context is free. */
        if (client->pipeline_len > 0) {
            _csilk_client_drain_pipeline(client);
        }
    } else {
        if (client->pending_writes > 0) {
            /* Defer closing the socket until queued async writes complete
             * (critical for io_uring where csilk_io_close shuts down the fd
             * synchronously before in-flight IORING_OP_SEND SQEs finish). */
            CSILK_LOG_I("_csilk_handle_post_response: deferring close until write done");
            client->close_after_write = 1;
        } else {
            CSILK_LOG_I("_csilk_handle_post_response: closing handle");
            extern void on_close(csilk_io_handle_t * handle);
            if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                /* Do not pre-set CSILK_CONN_CLOSING here; on_close() performs the
                 * state transition, hook trigger, list removal, timer stop, and
                 * base ref release atomically once the close callback fires. */
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
            }
        }
    }
}
