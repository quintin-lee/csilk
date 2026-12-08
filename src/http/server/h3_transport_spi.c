/**
 * @file h3_transport_spi.c
 * @brief Internal implementation of the HTTP/3 Transport SPI registered as a
 *        named capability (CSILK_CAP_H3_TRANSPORT_SPI).
 *
 * Keeps core server/worker/client/ctx struct layouts encapsulated inside
 * csilk_http while letting contrib/http3 plug into HTTP/3 lifecycle and
 * request dispatch with zero new exported ABI symbols.
 *
 * @copyright MIT License
 */

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/platform.h"
#include "csilk/core/h3_spi.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "internal/module_spi.h"
#include "internal/srv_impl.h"
#include "internal/srv_internal.h"
#include "base/header_map.h"

static csilk_once_t                    g_h3_spi_once = CSILK_ONCE_INIT;
static _Atomic(csilk_h3_datagram_fn)   g_h3_dgram_cb = nullptr;
static _Atomic(csilk_h3_conn_close_fn) g_h3_conn_close_cb = nullptr;
static _Thread_local char              g_h3_spi_recv_buf[65536];

static void
_spi_register_response_ops(const csilk_h3_response_ops_t* ops)
{
    _csilk_register_h3_response_ops(ops);
}

static const csilk_h3_response_ops_t*
_spi_get_response_ops(void)
{
    return _csilk_get_h3_response_ops();
}

static void
_spi_h3_conn_close_trampoline(csilk_client_t* client)
{
    csilk_h3_conn_close_fn cb = atomic_load_explicit(&g_h3_conn_close_cb, memory_order_acquire);
    if (cb) {
        cb(client);
    }
}

static int
_spi_server_configure(csilk_server_t*             server,
                      int                         port,
                      void*                       ssl_ctx,
                      csilk_h3_worker_init_fn     worker_init,
                      csilk_h3_worker_stop_fn     worker_stop,
                      csilk_h3_send_response_fn   send_response,
                      csilk_h3_conn_close_fn      conn_close,
                      csilk_h3_server_teardown_fn teardown)
{
    if (!server || port <= 0) {
        return -1;
    }
    if (conn_close) {
        atomic_store_explicit(&g_h3_conn_close_cb, conn_close, memory_order_release);
    }
    if (!server->h3_state) {
        server->h3_state = calloc(1, sizeof(csilk_h3_state_t));
        if (!server->h3_state) {
            return -1;
        }
        if (teardown) {
            _csilk_server_register_teardown(server, teardown);
        }
    }
    server->h3_state->port = port;
    if (ssl_ctx) {
        server->h3_state->ssl_ctx = ssl_ctx;
    }
    server->h3_state->worker_init = worker_init;
    server->h3_state->worker_stop = worker_stop;
    server->h3_state->send_response = send_response;
    server->h3_state->conn_close = conn_close ? _spi_h3_conn_close_trampoline : nullptr;
    return 0;
}

static int
_spi_server_get_port(csilk_server_t* server)
{
    return (server && server->h3_state) ? server->h3_state->port : 0;
}

static void*
_spi_server_get_ssl_ctx(csilk_server_t* server)
{
    return (server && server->h3_state) ? server->h3_state->ssl_ctx : nullptr;
}

static void*
_spi_server_get_transport(csilk_server_t* server)
{
    return (server && server->h3_state) ? server->h3_state->transport : nullptr;
}

static void
_spi_server_set_transport(csilk_server_t* server, void* transport)
{
    if (server && server->h3_state) {
        server->h3_state->transport = transport;
    }
}

static void
_spi_server_clear_state(csilk_server_t* server)
{
    if (!server || !server->h3_state) {
        return;
    }
    free(server->h3_state);
    server->h3_state = nullptr;
}

static csilk_h3_worker_init_fn
_spi_server_get_worker_init(csilk_server_t* server)
{
    return (server && server->h3_state) ? server->h3_state->worker_init : nullptr;
}

static csilk_h3_worker_stop_fn
_spi_server_get_worker_stop(csilk_server_t* server)
{
    return (server && server->h3_state) ? server->h3_state->worker_stop : nullptr;
}

static void*
_spi_worker_get_current_pool(void)
{
    return _csilk_worker_get_current_pool();
}

static void
_spi_worker_set_current_pool(void* wp)
{
    _csilk_worker_set_current_pool((worker_pool_t*)wp);
}

static int
_spi_worker_get_index(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    return wp ? wp->worker_index : 0;
}

static void
_spi_worker_set_h3_transport(void* wp_arg, void* transport)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    if (wp) {
        wp->h3_transport = transport;
    }
}

static void*
_spi_worker_get_h3_transport(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    return wp ? wp->h3_transport : nullptr;
}

static int
_spi_worker_udp_active(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    return (wp && wp->h3_udp_active) ? 1 : 0;
}

/** Unified datagram delivery callback (single body for both I/O backends;
 *  io_uring calls it directly, libuv routes through _spi_on_h3_udp_uv_bridge).
 *  `handle->data` is the worker_pool_t token wired up by _spi_worker_udp_start. */
static void
_spi_on_h3_udp_recv(csilk_io_udp_t*        handle,
                    size_t                 nread,
                    const csilk_io_buf_t*  buf,
                    const struct sockaddr* addr)
{
    if (nread == 0 || !addr || !buf || !buf->base) {
        return;
    }
    csilk_h3_datagram_fn cb = atomic_load_explicit(&g_h3_dgram_cb, memory_order_acquire);
    if (!cb || !handle->data) {
        return;
    }
    socklen_t addrlen =
        (addr->sa_family == AF_INET6) ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
    cb(handle->data, (const uint8_t*)buf->base, nread, addr, addrlen);
}
#ifndef CSILK_USE_URING
static void
_spi_on_h3_uv_alloc(csilk_io_handle_t* handle, size_t suggested_size, csilk_io_buf_t* buf)
{
    (void)handle;
    (void)suggested_size;
    buf->base = g_h3_spi_recv_buf;
    buf->len = sizeof(g_h3_spi_recv_buf);
}

/* libuv-only adapter: uv_udp_recv_cb → unified csilk_io_udp_recv_cb.
 * The uv alloc/recv callback pair is a libuv backend seam; io_uring drives
 * datagrams through its provided-buffer ring instead. */
static void
_spi_on_h3_udp_uv_bridge(csilk_io_udp_t*        handle,
                         ssize_t                nread,
                         const csilk_io_buf_t*  buf,
                         const struct sockaddr* addr,
                         unsigned int           flags)
{
    (void)flags;
    _spi_on_h3_udp_recv(handle, (nread > 0) ? (size_t)nread : 0, buf, addr);
}
#endif

static int
_spi_worker_udp_start(void* wp_arg, csilk_io_loop_t* loop, int fd, csilk_h3_datagram_fn on_dgram)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    if (!wp || !loop || fd < 0 || !on_dgram) {
        return -1;
    }
    atomic_store_explicit(&g_h3_dgram_cb, on_dgram, memory_order_release);
    csilk_io_udp_init(loop, &wp->h3_udp_handle);
    wp->h3_udp_handle.data = wp;
    csilk_io_udp_open(&wp->h3_udp_handle, (csilk_io_os_sock_t)fd);
    /* Last remaining UDP seam: the libuv backend has no unified
     * csilk_io_udp_recv_start(handle, cb) — its alloc model requires the raw
     * uv callback pair; io_uring exposes the unified call. */
#ifndef CSILK_USE_URING
    csilk_io_udp_recv_start_raw(&wp->h3_udp_handle, _spi_on_h3_uv_alloc, _spi_on_h3_udp_uv_bridge);
#else
    csilk_io_udp_recv_start(&wp->h3_udp_handle, _spi_on_h3_udp_recv);
#endif
    wp->h3_udp_active = true;
    return 0;
}

static void
_spi_worker_udp_stop(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    if (!wp || !wp->h3_udp_active) {
        return;
    }
    csilk_io_udp_recv_stop(&wp->h3_udp_handle);
    csilk_io_udp_close(&wp->h3_udp_handle);
    wp->h3_udp_active = false;
}

static void*
_spi_worker_pool_new_test(csilk_server_t* server, int worker_index, csilk_io_loop_t* loop)
{
    worker_pool_t* wp = calloc(1, sizeof(worker_pool_t));
    if (!wp) {
        return nullptr;
    }
    wp->server = server;
    wp->worker_index = worker_index;
    wp->loop_ptr = loop;
    atomic_init(&wp->client_pool_count, 0);
    atomic_init(&wp->active_connections, 0);
    atomic_init(&wp->arena_pool_count, 0);
    return wp;
}

static void
_spi_worker_pool_free_test(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    if (!wp) {
        return;
    }
    int client_cnt = atomic_load_explicit(&wp->client_pool_count, memory_order_relaxed);
    for (int i = 0; i < client_cnt; i++) {
        free(wp->client_pool[i]);
        wp->client_pool[i] = nullptr;
    }
    atomic_store_explicit(&wp->client_pool_count, 0, memory_order_relaxed);

    int arena_cnt = atomic_load_explicit(&wp->arena_pool_count, memory_order_relaxed);
    for (int i = 0; i < arena_cnt; i++) {
        csilk_arena_free(wp->arena_pool[i]);
        wp->arena_pool[i] = nullptr;
    }
    atomic_store_explicit(&wp->arena_pool_count, 0, memory_order_relaxed);
    free(wp);
}

static int
_spi_worker_pool_active_conns(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    return wp ? atomic_load_explicit(&wp->active_connections, memory_order_relaxed) : 0;
}

static int
_spi_worker_pool_cached_clients(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    return wp ? atomic_load_explicit(&wp->client_pool_count, memory_order_relaxed) : 0;
}

static void*
_spi_worker_pool_first_active_client(void* wp_arg)
{
    worker_pool_t* wp = (worker_pool_t*)wp_arg;
    return wp ? wp->active_clients : nullptr;
}

static void*
_spi_client_acquire(csilk_server_t* server, void* wp_arg, void* h3_conn)
{
    worker_pool_t*  wp = (worker_pool_t*)wp_arg;
    csilk_client_t* cl = wp ? pool_get(wp) : calloc(1, sizeof(csilk_client_t));
    if (!cl) {
        return nullptr;
    }
    cl->protocol = CSILK_PROTO_HTTP3;
    cl->h3_conn = h3_conn;
    cl->server = server;
    cl->owner_pool = wp;
    cl->ctx._internal_client = cl;
    cl->ctx.server = server;
    cl->ctx.arena = wp ? pool_get_arena(wp) : csilk_arena_new(CSILK_DEFAULT_ARENA_SIZE);
    cl->ctx.file_fd = -1;
    cl->ctx.handler_index = -1;
    cl->ctx.request_seq = 1;
    cl->ctx.write_high_water_mark = CSILK_WRITE_HWM_DEFAULT;
    cl->ctx.write_low_water_mark = CSILK_WRITE_LWM_DEFAULT;
    cl->ctx.max_write_buffer_size = CSILK_WRITE_MAX_BUFFER_DEFAULT;
    _csilk_conn_set_state(cl, CSILK_CONN_ACCEPTED);
    if (wp && server) {
        client_list_add(server, cl);
    }
    return cl;
}

static void
_spi_client_release(csilk_server_t* server, void* wp_arg, void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    worker_pool_t*  wp = (worker_pool_t*)wp_arg;
    if (!cl) {
        return;
    }
    if (!wp) {
        wp = cl->owner_pool;
    }
    _csilk_conn_set_state(cl, CSILK_CONN_CLOSING);
    _csilk_conn_set_state(cl, CSILK_CONN_CLOSED);
    if (wp) {
        if (server) {
            client_list_remove(server, cl);
        }
        csilk_ctx_cleanup(&cl->ctx);
        if (cl->ctx.arena) {
            pool_put_arena(wp, cl->ctx.arena);
            cl->ctx.arena = nullptr;
        }
        pool_put(wp, cl);
    } else {
        csilk_ctx_cleanup(&cl->ctx);
        if (cl->ctx.arena) {
            csilk_arena_free(cl->ctx.arena);
            cl->ctx.arena = nullptr;
        }
        free(cl);
    }
}

static void*
_spi_client_get_h3_conn(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    return cl ? cl->h3_conn : nullptr;
}

static csilk_server_t*
_spi_client_get_server(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    return cl ? cl->server : nullptr;
}

static void*
_spi_client_get_wp(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    return cl ? cl->owner_pool : nullptr;
}

static bool
_spi_client_is_h3(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    return cl && cl->protocol == CSILK_PROTO_HTTP3;
}

static uint64_t
_spi_client_get_generation(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    return cl ? cl->generation : 0;
}

static int
_spi_client_is_closing_or_closed(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    if (!cl) {
        return 1;
    }
    csilk_conn_state_t st = _csilk_conn_get_state(cl);
    return (st == CSILK_CONN_CLOSING || st == CSILK_CONN_CLOSED) ? 1 : 0;
}

static void
_spi_client_set_streaming(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    if (cl) {
        _csilk_conn_set_state(cl, CSILK_CONN_STREAMING);
    }
}

static void
_spi_client_set_reading_if_writing(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    if (cl && _csilk_conn_get_state(cl) == CSILK_CONN_WRITING) {
        _csilk_conn_set_state(cl, CSILK_CONN_READING);
    }
}

static csilk_ctx_t*
_spi_client_get_ctx(void* client_arg)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    return cl ? &cl->ctx : nullptr;
}

static csilk_ctx_t*
_spi_stream_ctx_new(void* client_arg, int32_t stream_id)
{
    csilk_client_t* cl = (csilk_client_t*)client_arg;
    if (!cl) {
        return nullptr;
    }
    csilk_ctx_t* ctx = calloc(1, sizeof(csilk_ctx_t));
    if (!ctx) {
        return nullptr;
    }
    ctx->arena = csilk_arena_new(CSILK_DEFAULT_ARENA_SIZE);
    _csilk_stream_ctx_init(ctx, cl, stream_id);
    return ctx;
}

static void
_spi_stream_ctx_free(csilk_ctx_t* ctx)
{
    if (!ctx) {
        return;
    }
    csilk_ctx_cleanup(ctx);
    if (ctx->arena) {
        csilk_arena_free(ctx->arena);
        ctx->arena = nullptr;
    }
    free(ctx);
}

static void*
_spi_ctx_get_client(csilk_ctx_t* c)
{
    return c ? c->_internal_client : nullptr;
}

static csilk_server_t*
_spi_ctx_get_server(csilk_ctx_t* c)
{
    return c ? c->server : nullptr;
}

static int32_t
_spi_ctx_get_stream_id(csilk_ctx_t* c)
{
    return c ? c->stream_id : 0;
}

static int
_spi_ctx_get_response_started(csilk_ctx_t* c)
{
    return c ? c->response_started : 0;
}

static void
_spi_ctx_set_response_started(csilk_ctx_t* c, int started, int is_async)
{
    if (!c) {
        return;
    }
    c->response_started = started;
    if (is_async) {
        c->is_async = 1;
    }
}

static int
_spi_ctx_is_write_paused(csilk_ctx_t* c)
{
    return c ? c->write_paused : 0;
}

static void
_spi_ctx_set_write_paused(csilk_ctx_t* c, int paused)
{
    if (c) {
        c->write_paused = paused;
    }
}

static void
_spi_ctx_get_watermarks(csilk_ctx_t* c, size_t* hwm, size_t* lwm, size_t* max_buf)
{
    if (!c) {
        return;
    }
    if (hwm) {
        *hwm = c->write_high_water_mark;
    }
    if (lwm) {
        *lwm = c->write_low_water_mark;
    }
    if (max_buf) {
        *max_buf = c->max_write_buffer_size;
    }
}

static void
_spi_ctx_maybe_drain(csilk_ctx_t* c, size_t write_queue_size)
{
    if (!c) {
        return;
    }
    if (c->write_paused && write_queue_size <= c->write_low_water_mark) {
        c->write_paused = 0;
        if (c->on_drain) {
            c->on_drain(c, c->on_drain_data);
        }
    }
}

static int
_spi_ctx_get_response_status(csilk_ctx_t* c)
{
    return c ? c->response.status : 0;
}

static const char*
_spi_ctx_get_response_body(csilk_ctx_t* c, size_t* len_out)
{
    if (!c) {
        if (len_out) {
            *len_out = 0;
        }
        return nullptr;
    }
    if (len_out) {
        *len_out = c->response.body_len;
    }
    return c->response.body;
}

static void
_spi_ctx_foreach_response_header(csilk_ctx_t* c, csilk_h3_header_visit_fn visitor, void* user_data)
{
    if (!c || !visitor) {
        return;
    }
    for (int i = 0; i < CSILK_HEADER_BUCKETS; i++) {
        for (csilk_header_t* h = c->response.headers.buckets[i]; h; h = h->next) {
            visitor(h->key, h->key_len, h->value, h->value_len, user_data);
        }
    }
}

static void
_spi_ctx_trigger_request_end(csilk_ctx_t* c)
{
    if (c && c->server) {
        _csilk_trigger_hooks(c->server, c, CSILK_HOOK_REQUEST_END);
    }
}

static void
_spi_ctx_dispatch_stream(void*              client_arg,
                         csilk_ctx_t*       ctx,
                         int32_t            stream_id,
                         const char*        method,
                         const char*        path,
                         const char* const* header_names,
                         const char* const* header_values,
                         uint32_t           num_headers,
                         const char*        body,
                         size_t             body_len)
{
    csilk_client_t* client = (csilk_client_t*)client_arg;
    if (!client) {
        return;
    }
    if (!ctx) {
        ctx = &client->ctx;
    }

    client->protocol = CSILK_PROTO_HTTP3;
    ctx->stream_id = stream_id;
    ctx->handler_index = -1;
    ctx->request_seq++;
    if (!ctx->_internal_client) {
        ctx->_internal_client = client;
    }
    if (!ctx->server) {
        ctx->server = client->server;
    }

    ctx->request.method = csilk_arena_strdup(ctx->arena, (method && method[0]) ? method : "GET");
    if (!ctx->request.method) {
        ctx->request.method = "GET";
    }

    ctx->request.path = csilk_arena_strdup(ctx->arena, (path && path[0]) ? path : "/");
    if (!ctx->request.path) {
        ctx->request.path = csilk_arena_strdup(ctx->arena, "/");
    }

    for (uint32_t i = 0; i < num_headers; i++) {
        if (header_names && header_values && header_names[i] && header_values[i]) {
            map_set(ctx->arena, &ctx->request.headers, header_names[i], header_values[i]);
        }
    }

    if (body && body_len > 0) {
        ctx->request.body = (char*)body;
        ctx->request.body_len = body_len;
        ctx->request.body_ownership = CSILK_OWN_BORROWED;
    } else {
        ctx->request.body = nullptr;
        ctx->request.body_len = 0;
        ctx->request.body_ownership = CSILK_OWN_NONE;
    }

    if (_csilk_conn_get_state(client) == CSILK_CONN_ACCEPTED) {
        _csilk_conn_set_state(client, CSILK_CONN_READING);
    }
    _csilk_conn_set_state(client, CSILK_CONN_PROCESSING);
    _csilk_dispatch_request(ctx);
}

static const csilk_h3_transport_spi_t g_h3_transport_spi = {
    .register_response_ops = _spi_register_response_ops,
    .get_response_ops = _spi_get_response_ops,
    .server_configure = _spi_server_configure,
    .server_get_port = _spi_server_get_port,
    .server_get_ssl_ctx = _spi_server_get_ssl_ctx,
    .server_get_transport = _spi_server_get_transport,
    .server_set_transport = _spi_server_set_transport,
    .server_clear_state = _spi_server_clear_state,
    .server_get_worker_init = _spi_server_get_worker_init,
    .server_get_worker_stop = _spi_server_get_worker_stop,
    .worker_get_current_pool = _spi_worker_get_current_pool,
    .worker_set_current_pool = _spi_worker_set_current_pool,
    .worker_get_index = _spi_worker_get_index,
    .worker_set_h3_transport = _spi_worker_set_h3_transport,
    .worker_get_h3_transport = _spi_worker_get_h3_transport,
    .worker_udp_active = _spi_worker_udp_active,
    .worker_udp_start = _spi_worker_udp_start,
    .worker_udp_stop = _spi_worker_udp_stop,
    .worker_pool_new_test = _spi_worker_pool_new_test,
    .worker_pool_free_test = _spi_worker_pool_free_test,
    .worker_pool_active_conns = _spi_worker_pool_active_conns,
    .worker_pool_cached_clients = _spi_worker_pool_cached_clients,
    .worker_pool_first_active_client = _spi_worker_pool_first_active_client,
    .client_acquire = _spi_client_acquire,
    .client_release = _spi_client_release,
    .client_get_h3_conn = _spi_client_get_h3_conn,
    .client_get_server = _spi_client_get_server,
    .client_get_wp = _spi_client_get_wp,
    .client_is_h3 = _spi_client_is_h3,
    .client_get_generation = _spi_client_get_generation,
    .client_is_closing_or_closed = _spi_client_is_closing_or_closed,
    .client_set_streaming = _spi_client_set_streaming,
    .client_set_reading_if_writing = _spi_client_set_reading_if_writing,
    .client_get_ctx = _spi_client_get_ctx,
    .stream_ctx_new = _spi_stream_ctx_new,
    .stream_ctx_free = _spi_stream_ctx_free,
    .ctx_get_client = _spi_ctx_get_client,
    .ctx_get_server = _spi_ctx_get_server,
    .ctx_get_stream_id = _spi_ctx_get_stream_id,
    .ctx_get_response_started = _spi_ctx_get_response_started,
    .ctx_set_response_started = _spi_ctx_set_response_started,
    .ctx_is_write_paused = _spi_ctx_is_write_paused,
    .ctx_set_write_paused = _spi_ctx_set_write_paused,
    .ctx_get_watermarks = _spi_ctx_get_watermarks,
    .ctx_maybe_drain = _spi_ctx_maybe_drain,
    .ctx_get_response_status = _spi_ctx_get_response_status,
    .ctx_get_response_body = _spi_ctx_get_response_body,
    .ctx_foreach_response_header = _spi_ctx_foreach_response_header,
    .ctx_trigger_request_end = _spi_ctx_trigger_request_end,
    .ctx_dispatch_stream = _spi_ctx_dispatch_stream,
};

static void
_h3_spi_register_once_cb(void)
{
    (void)csilk_plugin_register_capability(CSILK_CAP_H3_TRANSPORT_SPI, &g_h3_transport_spi);
}

CSILK_INTERNAL void
_csilk_h3_transport_spi_register(void)
{
    csilk_once(&g_h3_spi_once, _h3_spi_register_once_cb);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor(150))) static void
_csilk_h3_transport_spi_ctor(void)
{
    _csilk_h3_transport_spi_register();
}
#endif
