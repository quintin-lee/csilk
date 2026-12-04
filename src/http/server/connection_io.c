/**
 * @file connection_io.c
 * @brief Connection I/O callbacks: accept, read, reject.
 */

#include <openssl/ssl.h>
#include "http/h1/http1_internal.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"

/* Forward declarations for cross-file references */
static void pool_get_read_buf(worker_pool_t* wp, size_t suggested_size, csilk_io_buf_t* buf);
void        alloc_buffer(csilk_io_handle_t* handle, size_t suggested_size, csilk_io_buf_t* buf);
void        on_read_timeout(csilk_io_timer_t* handle);
void        on_close(csilk_io_handle_t* handle);
void        _csilk_conn_set_state(csilk_client_t* client, csilk_conn_state_t new_state);
void        client_list_remove(csilk_server_t* server, csilk_client_t* client);
void        on_read(csilk_io_stream_t* stream, ssize_t nread, const csilk_io_buf_t* buf);

/* --- Rejected connection --- */

/** @brief Close callback for rejected (connection-limited) TCP handles.
 *
 *  When the server reaches max_connections, excess connections are accepted
 *  and immediately closed. The handle (a temporary csilk_io_tcp_t allocated in
 *  reject_connection) is freed here. This drains the kernel TCP backlog
 *  without allocating a full csilk_client_t.
 *
 *  @param handle The temporary TCP handle to free.
 */
static void
on_rejected_close(csilk_io_handle_t* handle)
{
    free(handle);
}

static void
reject_connection(csilk_io_stream_t* server_stream)
{
    csilk_io_tcp_t* tmp = malloc(sizeof(csilk_io_tcp_t));
    if (!tmp) {
        return;
    }
    if (csilk_io_tcp_init(server_stream->loop, tmp) != 0) {
        free(tmp);
        return;
    }
    (void)csilk_io_accept(server_stream, (csilk_io_stream_t*)tmp);
    csilk_io_close((csilk_io_handle_t*)tmp, on_rejected_close);
}

/* --- Accept new connection --- */

/** @brief Connection callback — accept a new incoming TCP connection.
 *
 * This is the entry point for every new TCP connection. The sequence is:
 *
 *   1. Connection limiter: if active_connections >= max_connections, accept
 *      and immediately close (drains the kernel backlog without processing).
 *
 *   2. Client acquisition: get a client struct from the pool (pool_get).
 *      Pool reuse avoids calloc/free churn for every connection.
 *
 *   3. TCP handle init: csilk_io_tcp_init + csilk_io_accept to attach the fd.
 *      TCP_NODELAY is applied if configured (disables Nagle's algorithm).
 *
 *   4. Counters: atomic_fetch_add active_connections.
 *
 *   5. Parser init: llhttp_init with the server's callback table.
 *      The parser state machine is reset for each new connection.
 *
 *   6. TLS setup: if ssl_ctx is configured, set up BIO pairs and start
 *      the TLS handshake (setup_client_tls).
 *
 *   7. Timer setup: read_timeout and request_timeout are one-shot timers
 *      that fire if no data arrives within the configured window.
 *
 *   8. Arena init: per-connection bump allocator for request-scoped
 *      allocations (path strings, query params, arena handler chains).
 *
 *   9. Read: csilk_io_read_start registers the on_read callback with
 *      the I/O backend (libuv or io_uring).
 *
 * If any step fails (allocation, accept, init), the client is cleaned up
 * via close callbacks and returned to the pool.
 *
 * @param server_stream The listening server stream.
 * @param status        Connection status (negative on error).
 */
void
on_new_connection(csilk_io_stream_t* server_stream, int status)
{
    if (status < 0) {
        CSILK_LOG_E("Connection: new connection error: %s", csilk_io_strerror(status));
        return;
    }

    worker_pool_t*  wp = (worker_pool_t*)server_stream->data;
    csilk_server_t* server = wp->server;

    if (_csilk_server_try_acquire_connection(server) < 0) {
        reject_connection(server_stream);
        return;
    }

    extern csilk_client_t* pool_get(worker_pool_t * wp);
    csilk_client_t*        client = pool_get(wp);
    if (!client) {
        _csilk_server_release_connection(server);
        reject_connection(server_stream);
        return;
    }

    client->server = server;
    client->owner_pool = wp;
    int r = csilk_io_tcp_init(server_stream->loop, &client->handle);
    if (r < 0) {
        CSILK_LOG_E("Connection: csilk_io_tcp_init error: %s", csilk_io_strerror(r));
        _csilk_server_release_connection(server);
        extern void pool_put(worker_pool_t * wp, csilk_client_t * client);
        pool_put(wp, client);
        return;
    }
    client->handle.data = client;

    _csilk_ctx_init(&client->ctx, server, client);
    client->ctx.arena = NULL; /* Lazy arena: deferred until request bytes arrive */

    extern void client_list_add(csilk_server_t * server, csilk_client_t * client);
    client_list_add(server, client);

    if (csilk_io_accept(server_stream, (csilk_io_stream_t*)&client->handle) == 0) {
        CSILK_LOG_D("Connection: accepted new TCP connection (client pointer: %p)", (void*)client);
        _csilk_conn_set_state(client, CSILK_CONN_ACCEPTED);
        _csilk_client_ref(client);
        if (server->config.tcp_nodelay) {
            csilk_io_tcp_nodelay(&client->handle, 1);
        }
        client->protocol = CSILK_PROTO_HTTP1;
        llhttp_init(_csilk_client_parser(client), HTTP_REQUEST, _csilk_server_h1_settings(server));
        _csilk_client_parser(client)->data = client;

        _csilk_trigger_hooks(server, &client->ctx, CSILK_HOOK_CONN_OPEN);

        /* Initialize timers before setup_client_tls so on_close can safely
         * stop and close all 4 timer handles if TLS setup fails. */
        csilk_io_timer_init(server_stream->loop, &client->timer);
        client->timer.data = client;
        csilk_io_timer_init(server_stream->loop, &client->read_timer);
        client->read_timer.data = client;
        csilk_io_timer_init(server_stream->loop, &client->write_timer);
        client->write_timer.data = client;
        csilk_io_timer_init(server_stream->loop, &client->request_timer);
        client->request_timer.data = client;

        if (server->ssl_ctx) {
            CSILK_LOG_D("Connection: setting up TLS for connection: %p", (void*)client);
            _csilk_conn_set_state(client, CSILK_CONN_TLS);
            extern int setup_client_tls(csilk_client_t * client);
            if (setup_client_tls(client) < 0) {
                extern void on_close(csilk_io_handle_t * handle);
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
                return;
            }
        }

        CSILK_LOG_T("Connection: connection timers initialized, starting read listener");
        unsigned int read_timeout = _csilk_server_get_read_timeout_ms(server);
        if (read_timeout > 0) {
            csilk_io_timer_start(&client->read_timer, on_read_timeout, read_timeout, 0);
        }
        unsigned int req_timeout = _csilk_server_get_request_timeout_ms(server);
        if (req_timeout > 0) {
            csilk_io_timer_start(&client->request_timer, on_read_timeout, req_timeout, 0);
        }

        if (!server->ssl_ctx) {
            _csilk_conn_set_state(client, CSILK_CONN_READING);
        }

        r = csilk_io_read_start((csilk_io_stream_t*)&client->handle, alloc_buffer, on_read);
        if (r < 0) {
            CSILK_LOG_E("Connection: csilk_io_read_start error: %s", csilk_io_strerror(r));
            if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                extern void on_close(csilk_io_handle_t * handle);
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
            }
        }
    } else {
        client_list_remove(server, client);
        _csilk_server_release_connection(server);
        if (client->ctx.arena) {
            extern void pool_put_arena(worker_pool_t * wp, csilk_arena_t * arena);
            pool_put_arena(wp, client->ctx.arena);
            client->ctx.arena = NULL;
        }
        extern void pool_put(worker_pool_t * wp, csilk_client_t * client);
        pool_put(wp, client);
    }
}

/* --- TCP read --- */

/** @brief I/O read callback — processes incoming data from a client
 * connection.
 *
 * This is the heart of the event-driven I/O model. Every byte from every
 * connection arrives here. The dispatch logic has three paths:
 *
 *   TLS path (client->ssl is set):
 *     Data is written to the read BIO, then process_tls_read() drives the
 *     TLS handshake (if not yet complete) or decrypts and feeds the result
 *     to the llhttp parser (or WebSocket frame parser). Encrypted output
 *     from the write BIO is flushed via flush_tls_write().
 *
 *   WebSocket path (client->ctx.is_websocket):
 *     Data is parsed directly as WebSocket frames by csilk_ws_parse_frame().
 *     No HTTP parsing occurs on this connection after the upgrade.
 *
 *   HTTP path (default):
 *     Data is fed directly to llhttp_execute(). The callbacks in
 *     server->settings (on_url, on_header_field, on_body, etc.) incrementally
 *     build the request struct. When the request is complete,
 *     on_message_complete fires to dispatch routing.
 *
 * On positive nread: feed data to the appropriate handler.
 * On nread == UV_EOF: peer closed the connection; close the client.
 * On nread < 0 (error): log and close.
 *
 * The idle timer is always stopped when data arrives (keep-alive wait
 * is reset). The read timeout is restarted.
 *
 * @param stream The client TCP stream.
 * @param nread  Number of bytes read (negative for error/EOF).
 * @param buf    The buffer that was read into (freed by this callback).
 */
void
on_read(csilk_io_stream_t* stream, ssize_t nread, const csilk_io_buf_t* buf)
{
    csilk_client_t* client = (csilk_client_t*)stream->data;
    char*           base = buf ? buf->base : NULL;
    size_t          buflen = buf ? buf->len : 0;
    int             is_registered = 0;

    if (!client || _csilk_conn_get_state(client) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(client) == CSILK_CONN_CLOSED) {
        if (base) {
            extern void pool_put_read_buf(worker_pool_t * wp, char* base, size_t size);
            pool_put_read_buf(NULL, base, buflen);
        }
        return;
    }

    worker_pool_t* wp = client->owner_pool;
    _csilk_client_ref(client);

    csilk_io_timer_stop(&client->timer);
    unsigned int read_timeout = _csilk_server_get_read_timeout_ms(client->server);
    if (read_timeout > 0) {
        csilk_io_timer_start(&client->read_timer, on_read_timeout, read_timeout, 0);
    }
    if (nread > 0) {
        if (!client->ctx.arena && wp) {
            extern csilk_arena_t* pool_get_arena(worker_pool_t * wp);
            client->ctx.arena = pool_get_arena(wp);
        }
        if (client->ssl) {
            BIO_write(client->read_bio, base, (int)nread);
            extern void process_tls_read(csilk_client_t * client);
            process_tls_read(client);
        } else if (client->ctx.is_websocket) {
            _csilk_conn_set_state(client, CSILK_CONN_STREAMING);
            if (client->server && client->server->ws_parse_cb) {
                client->server->ws_parse_cb(&client->ctx, (const uint8_t*)base, (size_t)nread);
            }
        } else {
            _csilk_conn_set_state(client, CSILK_CONN_READING);

            /* Register the receive buffer so it stays alive for zero-copy header/body views.
             * Use pooled registration when the buffer comes from the worker-local pool
             * (buf->len > 0 indicates a tier-backed buffer). */
            if (_csilk_ctx_register_pooled_read_buffer(&client->ctx, base, buflen) != 0) {
                CSILK_LOG_E("Connection: failed to register read buffer, out of memory");
                if (base) {
                    extern void pool_put_read_buf(worker_pool_t * wp, char* base, size_t size);
                    pool_put_read_buf(wp, base, buflen);
                    base = NULL;
                }
                if (!csilk_io_is_closing((csilk_io_handle_t*)stream)) {
                    extern void on_close(csilk_io_handle_t * handle);
                    csilk_io_close((csilk_io_handle_t*)stream, on_close);
                }
                _csilk_client_unref(client);
                return;
            }
            is_registered = 1;

            client->in_read_execute = 1;
            enum llhttp_errno err = llhttp_execute(_csilk_client_parser(client), base, nread);
            client->in_read_execute = 0;

            /* Preserve any bytes belonging to a pipelined follow-up request
             * before releasing the receive buffer; the response path paused
             * the parser at the end of the first message. */
            if (err == HPE_PAUSED) {
                const char* pos = llhttp_get_error_pos(_csilk_client_parser(client));
                if (base && pos && pos >= base && (size_t)(pos - base) <= nread) {
                    size_t consumed = (size_t)(pos - base);
                    if (consumed < nread && _csilk_client_buffer_pipeline(
                                                client, base + consumed, nread - consumed) != 0) {
                        CSILK_LOG_E("Connection: failed to buffer pipelined request tail");
                    }
                }
            }

            /* Release the receive buffer only when no HTTP/1 message is active
             * (i.e. a completed synchronous keep-alive request already ran
             * csilk_ctx_cleanup() while in_read_execute == 1, or only inter-request
             * whitespace was parsed) or on upgrade / fatal parse error.
             *
             * Gating on err != HPE_OK is insufficient because on_message_complete()
             * calls llhttp_pause() and returns 0, and keep-alive responses call
             * llhttp_resume() synchronously, so llhttp_execute() returns HPE_OK for
             * normal completed requests too.
             *
             * Conversely, when err == HPE_OK with msg_active == 1, either the
             * request is split across reads (headers parsed, body pending) or an
             * async/sendfile/SSE handler kept the context alive; the buffer must
             * stay registered so zero-copy URL/header/body views remain valid until
             * the later csilk_ctx_cleanup() (with in_read_execute == 0) reclaims it. */
            bool fatal_parse_err = (err != HPE_OK && err != HPE_PAUSED &&
                                    err != HPE_PAUSED_UPGRADE && err != HPE_CLOSED_CONNECTION);
            if (!client->msg_active || err == HPE_PAUSED_UPGRADE || fatal_parse_err) {
                if (err == HPE_PAUSED_UPGRADE || fatal_parse_err) {
                    client->msg_active = 0;
                }
                _csilk_ctx_release_read_buffers(&client->ctx);
                base = NULL;
                is_registered = 0;
            }

            if (err == HPE_CLOSED_CONNECTION) {
                llhttp_init(_csilk_client_parser(client),
                            HTTP_REQUEST,
                            _csilk_server_h1_settings(client->server));
                _csilk_client_parser(client)->data = client;
            } else if (err != HPE_OK && err != HPE_PAUSED && err != HPE_PAUSED_UPGRADE) {
                CSILK_LOG_E("Connection: HTTP parse error: %s %s",
                            llhttp_errno_name(err),
                            _csilk_client_parser(client)->reason
                                ? _csilk_client_parser(client)->reason
                                : "unknown reason");

                if (!csilk_io_is_closing((csilk_io_handle_t*)stream)) {
                    extern void on_close(csilk_io_handle_t * handle);
                    csilk_io_close((csilk_io_handle_t*)stream, on_close);
                }
            }
        }

    } else if (nread < 0) {
        if (nread != -1 && nread != -4095 /* UV_EOF */) {
            CSILK_LOG_E("Connection: read error: %s", csilk_io_err_name((int)nread));
        }
        if (!csilk_io_is_closing((csilk_io_handle_t*)stream)) {
            extern void on_close(csilk_io_handle_t * handle);
            csilk_io_close((csilk_io_handle_t*)stream, on_close);
        }
    }

    if (client->pipeline_len > 0) {
        _csilk_client_drain_pipeline(client);
    }

    if (base && !is_registered) {
        extern void pool_put_read_buf(worker_pool_t * wp, char* base, size_t size);
        pool_put_read_buf(wp, base, buflen);
    }

    _csilk_client_unref(client);
}

/* --- Get client IP --- */

/** @brief Get the remote client's IP address as a string.
 *
 * Resolves the client's IP address (IPv4 or IPv6) from the underlying TCP
 * socket using the I/O backend's getpeername. The result is allocated in arena memory
 * so it is valid for the duration of the request.
 *
 * @param c The request context.
 * @return A string with the client IP (e.g., "127.0.0.1" or "::1"), or NULL
 *         if the context is NULL or the address cannot be resolved.
 */
const char*
csilk_ctx_get_client_ip(csilk_ctx_t* c)
{
    if (!c) {
        return NULL;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;

    /* Forwarded headers are attacker-controlled unless the deployment sits
     * behind a trusted reverse proxy. Honor them only when explicitly opted in,
     * or when there is no live socket to derive the peer address from
     * (synthetic/unit-test contexts). */
    bool trust_forwarded = (client == NULL);
    if (client) {
        csilk_server_t* srv = csilk_ctx_get_server(c);
        if (srv && atomic_load_explicit(&srv->trust_proxy_headers, memory_order_acquire) != 0) {
            trust_forwarded = true;
        }
    }

    if (trust_forwarded) {
        const char* xff = csilk_ctx_get_header(c, "X-Forwarded-For");
        if (xff && xff[0] != '\0') {
            const char* comma = strchr(xff, ',');
            if (comma) {
                size_t len = (size_t)(comma - xff);
                char   ip[64];
                if (len < sizeof(ip)) {
                    memcpy(ip, xff, len);
                    ip[len] = '\0';
                    return csilk_arena_strdup(c->arena, ip);
                }
            }
            return csilk_arena_strdup(c->arena, xff);
        }
        const char* x_real = csilk_ctx_get_header(c, "X-Real-IP");
        if (x_real && x_real[0] != '\0') {
            return csilk_arena_strdup(c->arena, x_real);
        }
    }

    if (!client) {
        return NULL;
    }
    struct sockaddr_storage addr;
    int                     len = sizeof(addr);
    if (csilk_io_tcp_getpeername(&client->handle, (struct sockaddr*)&addr, &len) == 0) {
        char ip[46];
        if (addr.ss_family == AF_INET) {
            csilk_io_ip4_name((const struct sockaddr_in*)&addr, ip, sizeof(ip));
        } else {
            csilk_io_ip6_name((const struct sockaddr_in6*)&addr, ip, sizeof(ip));
        }
        return csilk_arena_strdup(c->arena, ip);
    }

    return NULL;
}

/**
 * @brief Begin reading from a client connection via the loop.
 * @param[in] client Client whose underlying stream is subscribed to reads.
 * @note Installs alloc_buffer/on_read and starts csilk_io_read_start on the client's
 *       stream handle.
 */
void
_csilk_client_read_start(csilk_client_t* client)
{
    csilk_io_read_start((csilk_io_stream_t*)&client->handle, alloc_buffer, on_read);
}

/**
 * @brief Stop reading from a client connection.
 * @param[in] client Client whose underlying stream read is halted.
 * @note Calls csilk_io_read_stop on the client's stream handle.
 */
void
_csilk_client_read_stop(csilk_client_t* client)
{
    csilk_io_read_stop((csilk_io_stream_t*)&client->handle);
}
