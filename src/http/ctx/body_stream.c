/**
 * @file body_stream.c
 * @brief Streaming request body consumption and TCP read backpressure SPI.
 *
 * Registers CSILK_CAP_BODY_STREAM_OPS so handlers and route prefixes can
 * process multi-megabyte request bodies incrementally as HTTP/1.1 or HTTP/2
 * chunks arrive without buffering the entire payload in memory or hitting
 * max_body_size.
 *
 * @copyright MIT License
 */

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/platform.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "internal/srv_impl.h"
#include "internal/srv_internal.h"

#define CSILK_BODY_STREAM_EXT_KEY "csilk.http.body_stream_mgr"
#define CSILK_BODY_STREAM_MAX_ROUTES 16
#define CSILK_BODY_STREAM_PREFIX_MAX 256
#define CSILK_BODY_STREAM_METHOD_MAX 16

typedef struct {
    char                method[CSILK_BODY_STREAM_METHOD_MAX];
    char                prefix[CSILK_BODY_STREAM_PREFIX_MAX];
    size_t              prefix_len;
    csilk_body_chunk_cb on_chunk;
    void*               user_data;
} body_stream_route_t;

typedef struct {
    csilk_mutex_t       mutex;
    body_stream_route_t routes[CSILK_BODY_STREAM_MAX_ROUTES];
    size_t              count;
    _Atomic size_t      count_atomic;
} body_stream_mgr_t;

static csilk_once_t   g_body_stream_spi_once = CSILK_ONCE_INIT;
static _Atomic size_t g_body_stream_total_routes = 0;

static void* _bs_mgr_create(void* arg);
static void  _bs_mgr_free(csilk_server_t* server);
static int   _bs_method_matches(const char* pattern, const char* req_method);
static int   _bs_prefix_matches(const char* prefix, size_t prefix_len, const char* req_path);
static int   _bs_set_handler(csilk_ctx_t* c, csilk_body_chunk_cb on_chunk, void* user_data);
static int   _bs_register_route_prefix(csilk_server_t*     server,
                                       const char*         method,
                                       const char*         prefix,
                                       csilk_body_chunk_cb on_chunk,
                                       void*               user_data);
static int
_bs_unregister_route_prefix(csilk_server_t* server, const char* method, const char* prefix);
static int  _bs_pause(csilk_ctx_t* c);
static int  _bs_resume(csilk_ctx_t* c);
static int  _bs_is_streaming(const csilk_ctx_t* c);
static void _bs_spi_register_once_cb(void);
static void _bs_ensure_spi_registered(void);

static const csilk_body_stream_ops_t g_body_stream_ops = {
    .set_handler = _bs_set_handler,
    .register_route_prefix = _bs_register_route_prefix,
    .unregister_route_prefix = _bs_unregister_route_prefix,
    .pause = _bs_pause,
    .resume = _bs_resume,
    .is_streaming = _bs_is_streaming,
};

static void*
_bs_mgr_create(void* arg)
{
    (void)arg;
    body_stream_mgr_t* mgr = calloc(1, sizeof(*mgr));
    if (!mgr) {
        return NULL;
    }
    if (csilk_mutex_init(&mgr->mutex) != 0) {
        free(mgr);
        return NULL;
    }
    atomic_init(&mgr->count_atomic, 0);
    return mgr;
}

static void
_bs_mgr_free(csilk_server_t* server)
{
    if (!server) {
        return;
    }
    body_stream_mgr_t* mgr =
        (body_stream_mgr_t*)csilk_server_get_ext(server, CSILK_BODY_STREAM_EXT_KEY);
    if (!mgr) {
        return;
    }
    size_t rem = atomic_exchange_explicit(&mgr->count_atomic, 0, memory_order_acq_rel);
    if (rem > 0) {
        atomic_fetch_sub_explicit(&g_body_stream_total_routes, rem, memory_order_release);
    }
    csilk_mutex_destroy(&mgr->mutex);
    free(mgr);
}

static int
_bs_method_matches(const char* pattern, const char* req_method)
{
    if (!pattern || pattern[0] == '\0' || strcmp(pattern, "*") == 0) {
        return 1;
    }
    if (!req_method) {
        return 0;
    }
    return strcasecmp(pattern, req_method) == 0;
}

static int
_bs_prefix_matches(const char* prefix, size_t prefix_len, const char* req_path)
{
    if (!prefix || prefix_len == 0 || !req_path) {
        return 0;
    }
    if (strncmp(req_path, prefix, prefix_len) != 0) {
        return 0;
    }
    if (prefix[prefix_len - 1] == '/') {
        return 1;
    }
    return req_path[prefix_len] == '\0' || req_path[prefix_len] == '/';
}

static int
_bs_set_handler(csilk_ctx_t* c, csilk_body_chunk_cb on_chunk, void* user_data)
{
    if (!c || !on_chunk) {
        return -EINVAL;
    }
    _bs_ensure_spi_registered();
    c->body_stream_cb = (void*)on_chunk;
    c->body_stream_udata = user_data;
    c->body_stream_active = 1;
    c->body_stream_finalized = 0;
    return 0;
}

static int
_bs_register_route_prefix(csilk_server_t*     server,
                          const char*         method,
                          const char*         prefix,
                          csilk_body_chunk_cb on_chunk,
                          void*               user_data)
{
    if (!server || !prefix || prefix[0] == '\0' || !on_chunk) {
        return -EINVAL;
    }
    size_t plen = strlen(prefix);
    if (plen >= CSILK_BODY_STREAM_PREFIX_MAX) {
        return -ENAMETOOLONG;
    }
    const char* m = (method && method[0] != '\0') ? method : "*";
    if (strlen(m) >= CSILK_BODY_STREAM_METHOD_MAX) {
        return -EINVAL;
    }

    _bs_ensure_spi_registered();

    body_stream_mgr_t* mgr = (body_stream_mgr_t*)csilk_server_ensure_ext(
        server, CSILK_BODY_STREAM_EXT_KEY, _bs_mgr_create, NULL, _bs_mgr_free);
    if (!mgr) {
        return -ENOMEM;
    }

    csilk_mutex_lock(&mgr->mutex);
    for (size_t i = 0; i < mgr->count; i++) {
        if (strcasecmp(mgr->routes[i].method, m) == 0 && mgr->routes[i].prefix_len == plen &&
            memcmp(mgr->routes[i].prefix, prefix, plen) == 0) {
            mgr->routes[i].on_chunk = on_chunk;
            mgr->routes[i].user_data = user_data;
            csilk_mutex_unlock(&mgr->mutex);
            return 0;
        }
    }
    if (mgr->count >= CSILK_BODY_STREAM_MAX_ROUTES) {
        csilk_mutex_unlock(&mgr->mutex);
        return -ENOSPC;
    }

    body_stream_route_t* slot = &mgr->routes[mgr->count];
    memcpy(slot->method, m, strlen(m) + 1);
    memcpy(slot->prefix, prefix, plen + 1);
    slot->prefix_len = plen;
    slot->on_chunk = on_chunk;
    slot->user_data = user_data;
    mgr->count++;
    atomic_store_explicit(&mgr->count_atomic, mgr->count, memory_order_release);
    atomic_fetch_add_explicit(&g_body_stream_total_routes, 1, memory_order_release);
    csilk_mutex_unlock(&mgr->mutex);
    return 0;
}

static int
_bs_unregister_route_prefix(csilk_server_t* server, const char* method, const char* prefix)
{
    if (!server || !prefix || prefix[0] == '\0') {
        return -EINVAL;
    }
    body_stream_mgr_t* mgr =
        (body_stream_mgr_t*)csilk_server_get_ext(server, CSILK_BODY_STREAM_EXT_KEY);
    if (!mgr) {
        return -ENOENT;
    }

    const char* m = (method && method[0] != '\0') ? method : "*";
    size_t      plen = strlen(prefix);
    int         removed = 0;

    csilk_mutex_lock(&mgr->mutex);
    for (size_t i = 0; i < mgr->count; i++) {
        if (strcasecmp(mgr->routes[i].method, m) == 0 && mgr->routes[i].prefix_len == plen &&
            memcmp(mgr->routes[i].prefix, prefix, plen) == 0) {
            if (i + 1 < mgr->count) {
                memmove(&mgr->routes[i],
                        &mgr->routes[i + 1],
                        (mgr->count - i - 1) * sizeof(mgr->routes[0]));
            }
            mgr->count--;
            memset(&mgr->routes[mgr->count], 0, sizeof(mgr->routes[0]));
            atomic_store_explicit(&mgr->count_atomic, mgr->count, memory_order_release);
            atomic_fetch_sub_explicit(&g_body_stream_total_routes, 1, memory_order_release);
            removed = 1;
            break;
        }
    }
    csilk_mutex_unlock(&mgr->mutex);
    return removed ? 0 : -ENOENT;
}

static int
_bs_pause(csilk_ctx_t* c)
{
    if (!c) {
        return -EINVAL;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (!client) {
        return -ENOTCONN;
    }
    if (!client->read_paused) {
        _csilk_client_read_stop(client);
        client->read_paused = 1;
    }
    return 0;
}

static int
_bs_resume(csilk_ctx_t* c)
{
    if (!c) {
        return -EINVAL;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (!client) {
        return -ENOTCONN;
    }
    if (client->read_paused) {
        client->read_paused = 0;
        _csilk_client_read_start(client);
    }
    return 0;
}

static int
_bs_is_streaming(const csilk_ctx_t* c)
{
    return (c && c->body_stream_active) ? 1 : 0;
}

static void
_bs_spi_register_once_cb(void)
{
    (void)csilk_plugin_register_capability(CSILK_CAP_BODY_STREAM_OPS, &g_body_stream_ops);
}

static void
_bs_ensure_spi_registered(void)
{
    csilk_once(&g_body_stream_spi_once, _bs_spi_register_once_cb);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor(150))) static void
_csilk_body_stream_spi_ctor(void)
{
    _bs_ensure_spi_registered();
}
#endif

CSILK_INTERNAL void
_csilk_body_stream_spi_register(void)
{
    _bs_ensure_spi_registered();
}

CSILK_INTERNAL int
_csilk_body_stream_has_routes(csilk_server_t* server)
{
    if (!server || atomic_load_explicit(&g_body_stream_total_routes, memory_order_acquire) == 0) {
        return 0;
    }
    body_stream_mgr_t* mgr =
        (body_stream_mgr_t*)csilk_server_get_ext(server, CSILK_BODY_STREAM_EXT_KEY);
    if (!mgr) {
        return 0;
    }
    return atomic_load_explicit(&mgr->count_atomic, memory_order_acquire) > 0 ? 1 : 0;
}

CSILK_INTERNAL int
_csilk_body_stream_try_attach(csilk_server_t* server, csilk_ctx_t* c)
{
    if (!c) {
        return 0;
    }
    if (c->body_stream_active) {
        return 1;
    }
    if (!server || atomic_load_explicit(&g_body_stream_total_routes, memory_order_acquire) == 0) {
        return 0;
    }
    body_stream_mgr_t* mgr =
        (body_stream_mgr_t*)csilk_server_get_ext(server, CSILK_BODY_STREAM_EXT_KEY);
    if (!mgr || atomic_load_explicit(&mgr->count_atomic, memory_order_acquire) == 0) {
        return 0;
    }

    csilk_body_chunk_cb matched_cb = NULL;
    void*               matched_udata = NULL;

    csilk_mutex_lock(&mgr->mutex);
    for (size_t i = 0; i < mgr->count; i++) {
        const body_stream_route_t* r = &mgr->routes[i];
        if (_bs_method_matches(r->method, c->request.method) &&
            _bs_prefix_matches(r->prefix, r->prefix_len, c->request.path)) {
            matched_cb = r->on_chunk;
            matched_udata = r->user_data;
            break;
        }
    }
    csilk_mutex_unlock(&mgr->mutex);

    if (!matched_cb) {
        return 0;
    }

    c->body_stream_cb = (void*)matched_cb;
    c->body_stream_udata = matched_udata;
    c->body_stream_active = 1;
    c->body_stream_finalized = 0;
    return 1;
}

CSILK_INTERNAL int
_csilk_body_stream_feed(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last)
{
    if (!c || !c->body_stream_active || !c->body_stream_cb) {
        return -1;
    }
    if (c->body_stream_finalized) {
        return (len == 0 && is_last) ? 0 : -1;
    }
    csilk_body_chunk_cb cb = (csilk_body_chunk_cb)c->body_stream_cb;
    int                 rc = cb(c, data, len, is_last, c->body_stream_udata);
    if (is_last) {
        c->body_stream_finalized = 1;
    }
    return rc == 0 ? 0 : -1;
}
