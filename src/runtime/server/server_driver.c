/**
 * @file server_driver.c
 * @brief Pluggable driver injection & runtime observability collector registry
 *        backed by the unified csilk_ext_registry_t.
 *
 * @copyright MIT License
 */

#include <stdlib.h>
#include <string.h>

#include "internal/ext_registry.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/server/server.h"
#include "csilk/core/sync.h"
#include "internal/srv_internal.h"

#define CSILK_EXT_NS_OBS_METRICS "obs.metrics"
#define CSILK_EXT_NS_OBS_STATS "obs.admin_stats"
#define CSILK_EXT_NS_OBS_MONITOR "obs.admin_monitor"
#define CSILK_EXT_NS_OBS_READY "obs.ready"
#define CSILK_EXT_NS_OBS_ROUTE "obs.route"
#define CSILK_EXT_NS_OPS_H3 "ops.h3_response"
#define CSILK_EXT_NS_OPS_MQ "ops.mq_runtime"
#define CSILK_EXT_NS_OPS_CTX_REF "ops.ctx_async_ref"
#define CSILK_EXT_NS_PLUGIN_CAP "plugin.cap"

typedef struct {
    csilk_metrics_collect_fn fn;
} obs_metrics_entry_t;

typedef struct {
    csilk_admin_stats_fn fn;
} obs_admin_stats_entry_t;

typedef struct {
    csilk_admin_monitor_fn on_open;
    csilk_admin_monitor_fn on_close;
} obs_admin_monitor_entry_t;

typedef struct {
    csilk_ready_check_fn fn;
} obs_ready_check_entry_t;

typedef struct {
    csilk_ctx_t*          c;
    csilk_metrics_emit_fn emit;
    void*                 writer;
} obs_metrics_visit_ctx_t;

typedef struct {
    csilk_admin_stats_visit_fn visitor;
    void*                      user_data;
} obs_stats_visit_ctx_t;

typedef struct {
    csilk_ctx_t* c;
    const char** reason_out;
    int          failed;
} obs_ready_visit_ctx_t;

typedef struct {
    csilk_obs_route_visit_fn visitor;
    void*                    user_data;
} obs_route_visit_ctx_t;

static _Atomic(const csilk_h3_response_ops_t*)   g_h3_response_ops = nullptr;
static _Atomic(const csilk_mq_runtime_ops_t*)    g_mq_runtime_ops = nullptr;
static _Atomic(const csilk_ctx_async_ref_ops_t*) g_ctx_async_ref_ops = nullptr;
static _Atomic(csilk_ai_trace_attach_fn)         g_ai_trace_attach = nullptr;
static _Atomic(const csilk_wasm_runtime_ops_t*)  g_wasm_runtime_ops = nullptr;

typedef struct {
    int (*attach)(csilk_ctx_t* ctx, const void* trace);
} csilk_ai_trace_cap_ops_t;

static int
ai_trace_cap_attach(csilk_ctx_t* ctx, const void* trace)
{
    return _csilk_obs_attach_ai_trace(ctx, (const struct csilk_ai_trace_s*)trace);
}

static const csilk_ai_trace_cap_ops_t g_ai_trace_cap_ops = {
    .attach = ai_trace_cap_attach,
};

static void
obs_entry_free_dtor(const void* value, void* user_data)
{
    (void)user_data;
    free((void*)value);
}

static int
obs_register_capped(const char* ns, const char* name, void* entry, size_t max_slots)
{
    csilk_ext_registry_t* reg = _csilk_ext_registry_global();
    if (!reg || !entry) {
        free(entry);
        return -1;
    }

    if (_csilk_ext_registry_get(reg, NULL, ns, name, NULL, NULL) != 0 &&
        _csilk_ext_registry_count(reg, NULL, ns) >= max_slots) {
        free(entry);
        return -1;
    }

    if (_csilk_ext_registry_register(reg, NULL, ns, name, entry, NULL, obs_entry_free_dtor, true) !=
        0) {
        free(entry);
        return -1;
    }
    return 0;
}

static void
obs_metrics_visit(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)name;
    (void)user_data;
    obs_metrics_visit_ctx_t*   vctx = (obs_metrics_visit_ctx_t*)ctx;
    const obs_metrics_entry_t* ent = (const obs_metrics_entry_t*)value;
    if (ent && ent->fn) {
        ent->fn(vctx->c, vctx->emit, vctx->writer);
    }
}

static void
obs_stats_visit(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)user_data;
    obs_stats_visit_ctx_t*         vctx = (obs_stats_visit_ctx_t*)ctx;
    const obs_admin_stats_entry_t* ent = (const obs_admin_stats_entry_t*)value;
    if (name && ent && ent->fn) {
        vctx->visitor(name, ent->fn, vctx->user_data);
    }
}

static void
obs_monitor_open_visit(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)name;
    (void)user_data;
    const obs_admin_monitor_entry_t* ent = (const obs_admin_monitor_entry_t*)value;
    if (ent && ent->on_open) {
        ent->on_open((csilk_ctx_t*)ctx);
    }
}

static void
obs_monitor_close_visit(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)name;
    (void)user_data;
    const obs_admin_monitor_entry_t* ent = (const obs_admin_monitor_entry_t*)value;
    if (ent && ent->on_close) {
        ent->on_close((csilk_ctx_t*)ctx);
    }
}

static void
obs_ready_visit(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)name;
    (void)user_data;
    obs_ready_visit_ctx_t*         vctx = (obs_ready_visit_ctx_t*)ctx;
    const obs_ready_check_entry_t* ent = (const obs_ready_check_entry_t*)value;
    if (!vctx->failed && ent && ent->fn) {
        if (ent->fn(vctx->c, vctx->reason_out) != 0) {
            vctx->failed = 1;
        }
    }
}

static void
obs_route_visit(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)name;
    (void)user_data;
    obs_route_visit_ctx_t*         vctx = (obs_route_visit_ctx_t*)ctx;
    const csilk_obs_route_entry_t* ent = (const csilk_obs_route_entry_t*)value;
    if (ent && ent->name && ent->handler) {
        vctx->visitor(ent, vctx->user_data);
    }
}

static int
obs_route_read_cb(const void* value, void* user_data, void* ctx)
{
    (void)user_data;
    const csilk_obs_route_entry_t* ent = (const csilk_obs_route_entry_t*)value;
    if (!ent) {
        return -1;
    }
    *(csilk_obs_route_entry_t*)ctx = *ent;
    return 0;
}

/* --- Driver injection --- */

/** @brief Set the pluggable storage driver. */
void
csilk_server_set_storage_driver(csilk_server_t* server, csilk_storage_driver_t* driver)
{
    if (server) {
        server->storage_driver = driver;
    }
}

/** @brief Set the pluggable cryptographic driver. */
void
csilk_server_set_crypto_driver(csilk_server_t* server, csilk_crypto_driver_t* driver)
{
    if (server) {
        server->crypto_driver = driver;
    }
}

/** @brief Set the pluggable cipher driver. */
void
csilk_server_set_cipher_driver(csilk_server_t* server, csilk_cipher_driver_t* driver)
{
    if (server) {
        server->cipher_driver = driver;
    }
}

/* --- Runtime observability collector registry --- */

CSILK_INTERNAL int
_csilk_metrics_register_collector(const char* name, csilk_metrics_collect_fn fn)
{
    if (!name || !name[0] || !fn) {
        return -1;
    }
    obs_metrics_entry_t* ent = malloc(sizeof(obs_metrics_entry_t));
    if (!ent) {
        return -1;
    }
    ent->fn = fn;
    return obs_register_capped(CSILK_EXT_NS_OBS_METRICS, name, ent, CSILK_OBS_MAX_COLLECTORS);
}

CSILK_INTERNAL void
_csilk_metrics_collect_all(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer)
{
    if (!emit || !writer) {
        return;
    }
    obs_metrics_visit_ctx_t vctx = {.c = c, .emit = emit, .writer = writer};
    _csilk_ext_registry_foreach(
        _csilk_ext_registry_global(), NULL, CSILK_EXT_NS_OBS_METRICS, obs_metrics_visit, &vctx);
}

CSILK_INTERNAL int
_csilk_admin_register_stats(const char* name, csilk_admin_stats_fn fn)
{
    if (!name || !name[0] || !fn) {
        return -1;
    }
    obs_admin_stats_entry_t* ent = malloc(sizeof(obs_admin_stats_entry_t));
    if (!ent) {
        return -1;
    }
    ent->fn = fn;
    return obs_register_capped(CSILK_EXT_NS_OBS_STATS, name, ent, CSILK_OBS_MAX_COLLECTORS);
}

CSILK_INTERNAL void
_csilk_admin_foreach_stats(csilk_admin_stats_visit_fn visitor, void* user_data)
{
    if (!visitor) {
        return;
    }
    obs_stats_visit_ctx_t vctx = {.visitor = visitor, .user_data = user_data};
    _csilk_ext_registry_foreach(
        _csilk_ext_registry_global(), NULL, CSILK_EXT_NS_OBS_STATS, obs_stats_visit, &vctx);
}

CSILK_INTERNAL int
_csilk_admin_register_monitor(const char*            name,
                              csilk_admin_monitor_fn on_open,
                              csilk_admin_monitor_fn on_close)
{
    if (!name || !name[0] || (!on_open && !on_close)) {
        return -1;
    }
    obs_admin_monitor_entry_t* ent = malloc(sizeof(obs_admin_monitor_entry_t));
    if (!ent) {
        return -1;
    }
    ent->on_open = on_open;
    ent->on_close = on_close;
    return obs_register_capped(CSILK_EXT_NS_OBS_MONITOR, name, ent, CSILK_OBS_MAX_COLLECTORS);
}

CSILK_INTERNAL void
_csilk_admin_notify_monitor_open(csilk_ctx_t* c)
{
    if (!c) {
        return;
    }
    _csilk_ext_registry_foreach(
        _csilk_ext_registry_global(), NULL, CSILK_EXT_NS_OBS_MONITOR, obs_monitor_open_visit, c);
}

CSILK_INTERNAL void
_csilk_admin_notify_monitor_close(csilk_ctx_t* c)
{
    if (!c) {
        return;
    }
    _csilk_ext_registry_foreach(
        _csilk_ext_registry_global(), NULL, CSILK_EXT_NS_OBS_MONITOR, obs_monitor_close_visit, c);
}

/* --- Optional HTTP/3 streaming response ops registry --- */

CSILK_INTERNAL void
_csilk_register_h3_response_ops(const csilk_h3_response_ops_t* ops)
{
    atomic_store_explicit(&g_h3_response_ops, ops, memory_order_release);
    csilk_ext_registry_t* reg = _csilk_ext_registry_global();
    if (reg) {
        if (ops) {
            (void)_csilk_ext_registry_register(
                reg, NULL, CSILK_EXT_NS_OPS_H3, "default", ops, NULL, NULL, true);
        } else {
            (void)_csilk_ext_registry_unregister(reg, NULL, CSILK_EXT_NS_OPS_H3, "default");
        }
    }
}

CSILK_INTERNAL const csilk_h3_response_ops_t*
_csilk_get_h3_response_ops(void)
{
    return atomic_load_explicit(&g_h3_response_ops, memory_order_acquire);
}

CSILK_INTERNAL void
_csilk_register_ctx_async_ref_ops(const csilk_ctx_async_ref_ops_t* ops)
{
    atomic_store_explicit(&g_ctx_async_ref_ops, ops, memory_order_release);
    csilk_ext_registry_t* reg = _csilk_ext_registry_global();
    if (reg) {
        if (ops) {
            (void)_csilk_ext_registry_register(
                reg, NULL, CSILK_EXT_NS_OPS_CTX_REF, "default", ops, NULL, NULL, true);
        } else {
            (void)_csilk_ext_registry_unregister(reg, NULL, CSILK_EXT_NS_OPS_CTX_REF, "default");
        }
    }
}

CSILK_INTERNAL const csilk_ctx_async_ref_ops_t*
_csilk_get_ctx_async_ref_ops(void)
{
    return atomic_load_explicit(&g_ctx_async_ref_ops, memory_order_acquire);
}

/* --- Runtime readiness check & MQ ops registry --- */

CSILK_INTERNAL int
_csilk_ready_register_check(const char* name, csilk_ready_check_fn fn)
{
    if (!name || !name[0] || !fn) {
        return -1;
    }
    obs_ready_check_entry_t* ent = malloc(sizeof(obs_ready_check_entry_t));
    if (!ent) {
        return -1;
    }
    ent->fn = fn;
    return obs_register_capped(CSILK_EXT_NS_OBS_READY, name, ent, CSILK_OBS_MAX_COLLECTORS);
}

CSILK_INTERNAL int
_csilk_ready_run_checks(csilk_ctx_t* c, const char** reason_out)
{
    if (reason_out) {
        *reason_out = NULL;
    }
    obs_ready_visit_ctx_t vctx = {.c = c, .reason_out = reason_out, .failed = 0};
    _csilk_ext_registry_foreach(
        _csilk_ext_registry_global(), NULL, CSILK_EXT_NS_OBS_READY, obs_ready_visit, &vctx);
    return vctx.failed ? -1 : 0;
}

CSILK_INTERNAL void
_csilk_register_mq_runtime_ops(const csilk_mq_runtime_ops_t* ops)
{
    atomic_store_explicit(&g_mq_runtime_ops, ops, memory_order_release);
    csilk_ext_registry_t* reg = _csilk_ext_registry_global();
    if (reg) {
        if (ops) {
            (void)_csilk_ext_registry_register(
                reg, NULL, CSILK_EXT_NS_OPS_MQ, "default", ops, NULL, NULL, true);
        } else {
            (void)_csilk_ext_registry_unregister(reg, NULL, CSILK_EXT_NS_OPS_MQ, "default");
        }
    }
    (void)csilk_plugin_register_capability(CSILK_CAP_MQ_RUNTIME_OPS, ops);
}

CSILK_INTERNAL const csilk_mq_runtime_ops_t*
_csilk_get_mq_runtime_ops(void)
{
    return atomic_load_explicit(&g_mq_runtime_ops, memory_order_acquire);
}

/* --- Named subsystem HTTP route registry --- */

CSILK_INTERNAL int
_csilk_obs_register_route(const char*     name,
                          const char*     method,
                          const char*     default_path,
                          csilk_handler_t handler)
{
    if (!name || !name[0] || !method || !method[0] || !default_path || !default_path[0] ||
        !handler) {
        return -1;
    }
    csilk_obs_route_entry_t* ent = malloc(sizeof(csilk_obs_route_entry_t));
    if (!ent) {
        return -1;
    }
    ent->name = name;
    ent->method = method;
    ent->default_path = default_path;
    ent->handler = handler;
    return obs_register_capped(CSILK_EXT_NS_OBS_ROUTE, name, ent, CSILK_OBS_MAX_ROUTES);
}

CSILK_INTERNAL int
_csilk_obs_get_route(const char* name, csilk_obs_route_entry_t* out_entry)
{
    if (!name || !name[0] || !out_entry) {
        return -1;
    }
    return _csilk_ext_registry_read(_csilk_ext_registry_global(),
                                    NULL,
                                    CSILK_EXT_NS_OBS_ROUTE,
                                    name,
                                    obs_route_read_cb,
                                    out_entry);
}

CSILK_INTERNAL void
_csilk_obs_foreach_route(csilk_obs_route_visit_fn visitor, void* user_data)
{
    if (!visitor) {
        return;
    }
    obs_route_visit_ctx_t vctx = {.visitor = visitor, .user_data = user_data};
    _csilk_ext_registry_foreach(
        _csilk_ext_registry_global(), NULL, CSILK_EXT_NS_OBS_ROUTE, obs_route_visit, &vctx);
}

CSILK_INTERNAL void
_csilk_obs_register_ai_trace_attach(csilk_ai_trace_attach_fn fn)
{
    atomic_store_explicit(&g_ai_trace_attach, fn, memory_order_release);
    (void)csilk_plugin_register_capability(CSILK_CAP_AI_TRACE_ATTACH,
                                           fn ? &g_ai_trace_cap_ops : NULL);
}

CSILK_INTERNAL int
_csilk_obs_attach_ai_trace(csilk_ctx_t* ctx, const struct csilk_ai_trace_s* trace)
{
    csilk_ai_trace_attach_fn fn = atomic_load_explicit(&g_ai_trace_attach, memory_order_acquire);
    if (!fn) {
        return 0;
    }
    return fn(ctx, trace);
}

CSILK_INTERNAL void
_csilk_register_wasm_runtime_ops(const csilk_wasm_runtime_ops_t* ops)
{
    atomic_store_explicit(&g_wasm_runtime_ops, ops, memory_order_release);
    (void)csilk_plugin_register_capability(CSILK_CAP_WASM_RUNTIME_OPS, ops);
}

CSILK_INTERNAL const csilk_wasm_runtime_ops_t*
_csilk_get_wasm_runtime_ops(void)
{
    return atomic_load_explicit(&g_wasm_runtime_ops, memory_order_acquire);
}

/* --- Public Plugin SPI Wrappers --- */

int
csilk_obs_register_metrics(const char* name, csilk_metrics_collect_fn fn)
{
    return _csilk_metrics_register_collector(name, fn);
}

int
csilk_obs_register_admin_stats(const char* name, csilk_admin_stats_fn fn)
{
    return _csilk_admin_register_stats(name, fn);
}

int
csilk_obs_register_admin_monitor(const char*            name,
                                 csilk_admin_monitor_fn on_open,
                                 csilk_admin_monitor_fn on_close)
{
    return _csilk_admin_register_monitor(name, on_open, on_close);
}

int
csilk_obs_register_route(const char*     name,
                         const char*     method,
                         const char*     default_path,
                         csilk_handler_t handler)
{
    return _csilk_obs_register_route(name, method, default_path, handler);
}

int
csilk_plugin_register_capability(const char* name, const void* ops)
{
    if (!name || !name[0]) {
        return -1;
    }
    csilk_ext_registry_t* reg = _csilk_ext_registry_global();
    if (!reg) {
        return -1;
    }
    if (!ops) {
        (void)_csilk_ext_registry_unregister(reg, NULL, CSILK_EXT_NS_PLUGIN_CAP, name);
        return 0;
    }
    return _csilk_ext_registry_register(
        reg, NULL, CSILK_EXT_NS_PLUGIN_CAP, name, ops, NULL, NULL, true);
}

const void*
csilk_plugin_get_capability(const char* name)
{
    if (!name || !name[0]) {
        return NULL;
    }
    csilk_ext_registry_t* reg = _csilk_ext_registry_global();
    if (!reg) {
        return NULL;
    }
    const void* ops = NULL;
    if (_csilk_ext_registry_get(reg, NULL, CSILK_EXT_NS_PLUGIN_CAP, name, &ops, NULL) != 0) {
        return NULL;
    }
    return ops;
}
