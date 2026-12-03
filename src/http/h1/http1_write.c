/**
 * @file http1_write.c
 * @brief HTTP/1.1 write pipeline and sendfile handling.
 */

#include <assert.h>
#include <llhttp.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "internal/internal.h"
#include "internal/srv_internal.h"
#include "internal/ctx_internal.h"
#include "base/header_map.h"
#include "csilk/core/http/h2.h"
#include "http/h1/http1_internal.h"
#include "internal/srv_impl.h"

/* --- Sendfile completion --- */

static void
on_sendfile_complete(csilk_io_fs_t* req)
{
    csilk_ctx_t*    c = (csilk_ctx_t*)req->data;
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;

    csilk_io_fs_req_cleanup(req);
    free(req);
    req = NULL; /* Prevent use-after-free of req */
    c = NULL;   /* Prevent dangling pointer access */

    if (!client) {
        return;
    }

    int keep_alive = llhttp_should_keep_alive(_csilk_client_parser(client));
    client->keep_alive = (int)keep_alive;

    if (_csilk_server_get_write_timeout_ms(client->server) > 0) {
        csilk_io_timer_stop(&client->write_timer);
    }

    extern void on_idle_timeout(csilk_io_timer_t * handle);
    extern void on_close(csilk_io_handle_t * handle);
    extern void _csilk_client_read_start(csilk_client_t * client);
    extern void _csilk_trigger_hooks(csilk_server_t * s, csilk_ctx_t * c, csilk_hook_type_t type);
    extern void csilk_ctx_cleanup(csilk_ctx_t * c);

    if (keep_alive) {
        unsigned int idle_timeout = _csilk_server_get_idle_timeout_ms(client->server);
        csilk_io_timer_start(&client->timer, on_idle_timeout, idle_timeout, 0);
        _csilk_client_read_start(client);
    } else {
        if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
            csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
        }
    }

    _csilk_trigger_hooks(client->server, &client->ctx, CSILK_HOOK_REQUEST_END);
    csilk_ctx_cleanup(&client->ctx);

    _csilk_client_pending_io_dec(client);
    _csilk_client_unref(client);
}

/* --- Write completion --- */

void
on_write(csilk_io_write_t* req, int status)
{
    if (status < 0) {
        CSILK_LOG_E("Write error: %s", csilk_io_strerror(status));
    }
    csilk_client_t* client = NULL;
    if (req->handle) {
        client = (csilk_client_t*)req->handle->data;
        if (client) {
            if (client->pending_writes > 0) {
                client->pending_writes--;
            }
            csilk_io_timer_stop(&client->write_timer);
        }
    }

    if (req->data) {
        free(req->data);
        req->data = NULL;
    }

    if (client && client->ctx.file_fd >= 0) {
        int              sendfile_err = 0;
        csilk_io_os_fd_t sock_fd;
        if (csilk_io_fileno((const csilk_io_handle_t*)&client->handle, &sock_fd) == 0) {
            csilk_io_fs_t* fs_req = malloc(sizeof(csilk_io_fs_t));
            if (fs_req) {
                fs_req->data = &client->ctx;
                int    fd = client->ctx.file_fd;
                size_t offset = client->ctx.file_offset;
                size_t size = client->ctx.file_size;

                csilk_io_loop_t* loop = NULL;
                if (client->owner_pool && client->owner_pool->loop_ptr) {
                    loop = client->owner_pool->loop_ptr;
                } else if (client->handle.loop) {
                    loop = client->handle.loop;
                } else if (client->server && client->server->loop) {
                    loop = client->server->loop;
                } else {
                    loop = csilk_io_default_loop();
                }

                _csilk_client_ref(client);
                _csilk_client_pending_io_inc(client);
                int r = csilk_io_fs_sendfile(
                    loop, fs_req, sock_fd, fd, offset, size, on_sendfile_complete);
                if (r < 0) {
                    _csilk_client_pending_io_dec(client);
                    _csilk_client_unref(client);
                    free(fs_req);
                    close(fd);
                    client->ctx.file_fd = -1;
                    sendfile_err = 1;
                } else {
                    if (client && req == &client->primary_write_req) {
                        client->primary_write_in_flight = 0;
                    } else {
                        free(req);
                    }
                    _csilk_client_pending_io_dec(client);
                    _csilk_client_unref(client);
                    return;
                }
            } else {
                close(client->ctx.file_fd);
                client->ctx.file_fd = -1;
                sendfile_err = 1;
            }
        } else {
            close(client->ctx.file_fd);
            client->ctx.file_fd = -1;
            sendfile_err = 1;
        }

        if (sendfile_err) {
            extern void on_close(csilk_io_handle_t * handle);
            if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
            }
        }
    }

    if (client && req == &client->primary_write_req) {
        client->primary_write_in_flight = 0;
    } else {
        free(req);
    }

    if (client) {
        extern void _csilk_check_and_trigger_drain(csilk_client_t * client);
        _csilk_check_and_trigger_drain(client);
        if (client->close_after_write && client->pending_writes == 0 &&
            !csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
            extern void on_close(csilk_io_handle_t * handle);
            client->close_after_write = 0;
            csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
        }
        _csilk_client_pending_io_dec(client);
        _csilk_client_unref(client);
    }
}

/* --- Client write --- */

/* Push @p len bytes through SSL, draining the write BIO between retries.
 * SSL_write may accept only part of the buffer or return WANT_READ/WANT_WRITE;
 * ignoring its result silently truncates the response. On unrecoverable
 * failure we close the connection instead of emitting a torn payload. */
static void
_csilk_tls_write_all(csilk_client_t* client, const uint8_t* data, size_t len)
{
    extern void flush_tls_write(csilk_client_t * client);
    extern void on_close(csilk_io_handle_t * handle);

    size_t off = 0;
    int    spins = 0;
    while (off < len) {
        size_t chunk = (len - off) > (size_t)INT_MAX ? (size_t)INT_MAX : (len - off);
        int    n = SSL_write(client->ssl, data + off, (int)chunk);
        if (n > 0) {
            off += (size_t)n;
            spins = 0;
            continue;
        }
        int err = SSL_get_error(client->ssl, n);
        if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
            flush_tls_write(client);
            if (++spins > 64) {
                break;
            }
            continue;
        }
        break;
    }
    flush_tls_write(client);

    if (off < len) {
        CSILK_LOG_E("TLS: write truncated (%zu/%zu bytes); closing connection", off, len);
        if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
            csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
        }
    }
}

void
_csilk_client_write(csilk_client_t* client, const uint8_t* data, size_t len)
{
    if (!client || _csilk_conn_get_state(client) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(client) == CSILK_CONN_CLOSED) {
        return;
    }

    assert(len <= INT_MAX);

    if (client->ssl) {
        _csilk_tls_write_all(client, data, len);
        return;
    }

    csilk_io_write_t* req;
    int               is_inline = 0;
    if (!client->primary_write_in_flight) {
        client->primary_write_in_flight = 1;
        req = &client->primary_write_req;
        is_inline = 1;
    } else {
        req = malloc(sizeof(csilk_io_write_t));
        if (!req) {
            return;
        }
    }

    char* buf_copy = malloc(len);
    if (!buf_copy) {
        if (is_inline) {
            client->primary_write_in_flight = 0;
        } else {
            free(req);
        }
        return;
    }
    memcpy(buf_copy, data, len);

    csilk_io_buf_t buf = csilk_io_buf_init(buf_copy, (unsigned int)len);
    req->data = buf_copy;
    _csilk_client_ref(client);
    _csilk_client_pending_io_inc(client);
    client->pending_writes++;
    int r = csilk_io_write(req, (csilk_io_stream_t*)&client->handle, &buf, 1, on_write);
    if (r < 0) {
        if (client->pending_writes > 0) {
            client->pending_writes--;
        }
        _csilk_client_pending_io_dec(client);
        _csilk_client_unref(client);
        free(buf_copy);
        if (is_inline) {
            client->primary_write_in_flight = 0;
        } else {
            free(req);
        }
    }
}

/* --- Send data helpers --- */

CSILK_INTERNAL size_t
_csilk_client_get_write_queue_size(csilk_client_t* client)
{
    if (!client) {
        return 0;
    }
#ifndef CSILK_USE_URING
    return ((csilk_io_stream_t*)&client->handle)->write_queue_size;
#else
    return client->pending_write_bytes;
#endif
}

CSILK_INTERNAL void
_csilk_check_and_trigger_drain(csilk_client_t* client)
{
    if (!client) {
        return;
    }
    csilk_ctx_t* c = &client->ctx;
    if (c->write_paused) {
        size_t q = _csilk_client_get_write_queue_size(client);
        if (q <= c->write_low_water_mark) {
            c->write_paused = 0;
            if (c->on_drain) {
                void (*drain_cb)(csilk_ctx_t*, void*) = c->on_drain;
                void* drain_data = c->on_drain_data;
                drain_cb(c, drain_data);
            }
        }
    }
}

CSILK_INTERNAL void
_csilk_send_data(csilk_ctx_t* c, const uint8_t* data, size_t len)
{
    if (!c || c->conn_closed || !c->_internal_client) {
        return;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (_csilk_conn_get_state(client) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(client) == CSILK_CONN_CLOSED) {
        return;
    }
    _csilk_client_write(client, data, len);
}

CSILK_INTERNAL void
_csilk_send_data_owned(csilk_ctx_t* c, char* data, size_t len)
{
    if (!data) {
        return;
    }
    if (!c || c->conn_closed || !c->_internal_client) {
        free(data);
        return;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (_csilk_conn_get_state(client) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(client) == CSILK_CONN_CLOSED) {
        free(data);
        return;
    }

    if (client->ssl) {
        _csilk_tls_write_all(client, (const uint8_t*)data, len);
        free(data);
        return;
    }

    csilk_io_write_t* req;
    int               is_inline = 0;
    if (!client->primary_write_in_flight) {
        client->primary_write_in_flight = 1;
        req = &client->primary_write_req;
        is_inline = 1;
    } else {
        req = malloc(sizeof(csilk_io_write_t));
        if (!req) {
            free(data);
            return;
        }
    }

    req->data = data;
    csilk_io_buf_t buf = csilk_io_buf_init(data, (unsigned int)len);
    _csilk_client_ref(client);
    _csilk_client_pending_io_inc(client);
    client->pending_writes++;
    int r = csilk_io_write(req, (csilk_io_stream_t*)&client->handle, &buf, 1, on_write);
    if (r < 0) {
        if (client->pending_writes > 0) {
            client->pending_writes--;
        }
        _csilk_client_pending_io_dec(client);
        _csilk_client_unref(client);
        free(data);
        if (is_inline) {
            client->primary_write_in_flight = 0;
        } else {
            free(req);
        }
    }
}
