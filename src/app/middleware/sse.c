/**
 * @file sse.c
 * @brief Server-Sent Events (SSE) implementation.
 * @copyright MIT License
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal/internal.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"

/**
 * @brief SSE write completion callback.
 *
 * Called after an asynchronous write to the SSE client socket
 * completes (or fails). On failure, logs the error via CSILK_LOG_E.
 * In either case frees the write request and the associated buffer.
 *
 * @param req     The completed csilk_io_write_t request. req->data points to the
 *                heap-allocated buffer that was written.
 * @param status  0 on success, negative on error (UV_E* codes).
 */
static void
on_sse_write(csilk_io_write_t* req, int status)
{
    if (status < 0) {
        CSILK_LOG_E("SSE write error: %s", csilk_io_strerror(status));
    } else {
        CSILK_LOG_T("SSE: write completed successfully");
    }
    csilk_client_t* client = NULL;
    if (req->handle) {
        client = (csilk_client_t*)req->handle->data;
    }
    if (req->data) {
        free(req->data);
    }
    free(req);

    if (client) {
        _csilk_check_and_trigger_drain(client);
        _csilk_client_pending_io_dec(client);
        _csilk_client_unref(client);
    }
}

/**
 * @brief Initialize an SSE connection with proper headers and status.
 *
 * Sets the Content-Type, Cache-Control, Connection, and X-Accel-Buffering
 * headers, marks the context as an SSE connection (is_sse = 1), and writes
 * the raw HTTP 200 OK response headers directly to the client socket.
 *
 * @param c  The request context.
 *
 * @note After calling csilk_sse_init(), the connection is established and
 *       the caller should not call csilk_next() — SSE hijacks the socket.
 * @warning The headers are written as a raw string bypassing the normal
 *          response pipeline. The connection remains open for the lifetime
 *          of the SSE stream.
 */
void
csilk_sse_init(csilk_ctx_t* c)
{
    if (!c) {
        return;
    }

    CSILK_LOG_I("SSE: initializing event-stream connection for request %p", (void*)c);

    csilk_ctx_set_header(c, "Content-Type", "text/event-stream");
    csilk_ctx_set_header(c, "Cache-Control", "no-cache");
    csilk_ctx_set_header(c, "Connection", "keep-alive");
    csilk_ctx_set_header(c, "X-Accel-Buffering", "no");

    csilk_status(c, CSILK_STATUS_OK);
    csilk_ctx_set_sse(c, 1);
    c->response.body_len = 0;

    csilk_server_t* server = csilk_ctx_get_server(c);
    if (server) {
        server->sse_send_cb = csilk_sse_send;
    }

    void* internal_client = _csilk_get_internal_client(c);
    if (!internal_client) {
        CSILK_LOG_E("SSE: failed to initialize - internal client stream missing for request %p",
                    (void*)c);
        return;
    }

    const char* hdr = "HTTP/1.1 200 OK\r\n"
                      "Content-Type: text/event-stream\r\n"
                      "Cache-Control: no-cache\r\n"
                      "Connection: keep-alive\r\n"
                      "X-Accel-Buffering: no\r\n"
                      "\r\n";

    size_t            hdr_len = strlen(hdr);
    csilk_io_write_t* req = calloc(1, sizeof(csilk_io_write_t));
    if (!req) {
        CSILK_LOG_E("SSE: malloc failed for csilk_io_write_t request");
        return;
    }

    char* buf = malloc(hdr_len);
    if (!buf) {
        CSILK_LOG_E("SSE: malloc failed for header write buffer");
        free(req);
        return;
    }
    memcpy(buf, hdr, hdr_len);
    csilk_io_buf_t uv_buf = csilk_io_buf_init(buf, (unsigned int)hdr_len);
    req->data = buf;
    req->cb = (void*)on_sse_write;
    csilk_client_t* cl = (csilk_client_t*)internal_client;
    _csilk_conn_set_state(cl, CSILK_CONN_STREAMING);
    csilk_io_stream_t* stream = (csilk_io_stream_t*)&cl->handle;
#ifndef CSILK_USE_URING
    req->handle = stream;
#endif
    _csilk_client_ref(cl);
    _csilk_client_pending_io_inc(cl);
    int r = csilk_io_write(req, stream, &uv_buf, 1, on_sse_write);
    if (r < 0) {
        _csilk_client_pending_io_dec(cl);
        _csilk_client_unref(cl);
        free(buf);
        free(req);
    }
}

/**
 * @brief Send an SSE event (optional event type + data).
 *
 * Formats and writes a Server-Sent Event message to the client. If an event
 * type is provided, an "event:" line is emitted. The data is written as a
 * "data:" line. Both are terminated by an empty line ("\n") as required by
 * the SSE specification (RFC 8895 §2).
 *
 * @param c     The request context (must be in SSE mode).
 * @param event Optional event type string (e.g. "message", "update").
 *              May be NULL, in which case no "event:" line is emitted.
 * @param data  The event payload string. May be NULL (produces a "data:" line
 *              with no content). Must not contain embedded "\n\n" sequences
 *              unless multi-line data is intended per SSE spec.
 *
 * @note Each send allocates a new buffer and write request. For high-
 *       frequency event streams, consider batching or a pooled allocator.
 * @warning This function does NOT check for backpressure. If the client
 *          reads slower than the server writes, the kernel buffer may fill
 *          and writes will fail with EAGAIN (reported via on_sse_write).
 */
int
csilk_sse_send(csilk_ctx_t* c, const char* event, const char* data)
{
    size_t q = 0;
    void*  internal_client = _csilk_get_internal_client(c);
    if (!c || !internal_client || !c->is_sse) {
        CSILK_LOG_E("SSE: send failed - invalid context, client, or non-SSE mode (request: %p)",
                    (void*)c);
        return -1;
    }

    csilk_client_t* cl = (csilk_client_t*)internal_client;
    if (_csilk_conn_get_state(cl) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(cl) == CSILK_CONN_CLOSED) {
        return -1;
    }

    /* Backpressure check */
    q = _csilk_client_get_write_queue_size(cl);
    if (c->write_high_water_mark > 0 && q >= c->write_high_water_mark) {
        c->write_paused = 1;
        return 0;
    }

    size_t ev_len = event ? strlen(event) : 0;
    size_t data_len = data ? strlen(data) : 0;

    size_t buf_size = ev_len + data_len + 32;
    char*  buf = malloc(buf_size);
    if (!buf) {
        CSILK_LOG_E("SSE: malloc failed for payload formatting buffer");
        return -1;
    }

    int pos = 0;
    if (event) {
        pos += snprintf(buf + pos, buf_size - pos, "event: %s\n", event);
    }
    if (data) {
        pos += snprintf(buf + pos, buf_size - pos, "data: %s\n", data);
    }
    pos += snprintf(buf + pos, buf_size - pos, "\n");

    csilk_io_write_t* req = calloc(1, sizeof(csilk_io_write_t));
    if (!req) {
        CSILK_LOG_E("SSE: malloc failed for csilk_io_write_t request structure");
        free(buf);
        return -1;
    }

    csilk_io_buf_t uv_buf = csilk_io_buf_init(buf, (unsigned int)pos);
    req->data = buf;
    req->cb = (void*)on_sse_write;
    csilk_io_stream_t* stream = (csilk_io_stream_t*)&cl->handle;
#ifndef CSILK_USE_URING
    req->handle = stream;
#endif
    _csilk_client_ref(cl);
    _csilk_client_pending_io_inc(cl);
    int r = csilk_io_write(req, stream, &uv_buf, 1, on_sse_write);
    if (r < 0) {
        _csilk_client_pending_io_dec(cl);
        _csilk_client_unref(cl);
        free(buf);
        free(req);
        return -1;
    }

    q = _csilk_client_get_write_queue_size(cl);
    if (c->write_high_water_mark > 0 && q >= c->write_high_water_mark) {
        c->write_paused = 1;
        return 0;
    }

    return 1;
}

/**
 * @brief Close the SSE connection.
 *
 * Closes the underlying stream handle for the SSE client connection.
 * Performs a graceful close via csilk_io_close(). Any pending write requests will
 * complete before the handle is fully closed.
 *
 * @param c  The request context (must be in SSE mode with an active client).
 */
void
csilk_sse_close(csilk_ctx_t* c)
{
    void* internal_client = _csilk_get_internal_client(c);
    if (!c || !internal_client) {
        CSILK_LOG_W("SSE: close ignored - context or client missing");
        return;
    }

    CSILK_LOG_I("SSE: closing connection for request %p", (void*)c);

    csilk_client_t*    cl = (csilk_client_t*)internal_client;
    csilk_io_stream_t* stream = (csilk_io_stream_t*)&cl->handle;
    extern void        on_close(csilk_io_handle_t * handle);
    if (!csilk_io_is_closing((csilk_io_handle_t*)stream)) {
        /* Do not pre-set CSILK_CONN_CLOSING here; on_close() performs the
         * state transition, hook trigger, list removal, timer stop, and
         * base ref release atomically once the close callback fires. */
        csilk_io_close((csilk_io_handle_t*)stream, on_close);
    }
}
