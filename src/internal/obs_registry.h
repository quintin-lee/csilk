#ifndef CSILK_OBS_REGISTRY_H
#define CSILK_OBS_REGISTRY_H

/**
 * @file obs_registry.h
 * @brief Internal runtime registry for optional observability collectors and
 *        admin stats/monitor callbacks.
 *
 * Lives in csilk_runtime so optional domain modules (db, ai, mq) can
 * self-register without upward link dependencies on csilk_middleware or
 * csilk_observability, and Web Core / admin handlers can query registered
 * subsystems without #ifdef or __attribute__((weak)) probes.
 *
 * @copyright MIT License
 */

#include <stddef.h>

#include "csilk/core/json/json.h"
#include "csilk/core/types.h"

struct csilk_ai_trace_s;

/** @brief Maximum number of optional subsystem collector/admin slots. */
enum { CSILK_OBS_MAX_COLLECTORS = 8 };

/** @brief Maximum number of named subsystem HTTP route slots. */
enum { CSILK_OBS_MAX_ROUTES = 16 };

#ifndef CSILK_OBS_PRINTF_LIKE
#if defined(__GNUC__) || defined(__clang__)
#define CSILK_OBS_PRINTF_LIKE(fmt_idx, first_arg)                                                  \
    __attribute__((format(printf, fmt_idx, first_arg)))
#else
#define CSILK_OBS_PRINTF_LIKE(fmt_idx, first_arg)
#endif
#endif

#ifndef CSILK_OBS_TYPES_DEFINED
#define CSILK_OBS_TYPES_DEFINED
/** @brief Writer callback passed to Prometheus metrics collectors. */
typedef void (*csilk_metrics_emit_fn)(void* writer, const char* fmt, ...)
    CSILK_OBS_PRINTF_LIKE(2, 3);

/** @brief Collector callback invoked by /metrics for a registered subsystem. */
typedef void (*csilk_metrics_collect_fn)(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer);

/** @brief Stats snapshot callback invoked by /admin/stats for a subsystem. */
typedef csilk_json_t* (*csilk_admin_stats_fn)(csilk_ctx_t* c);

/** @brief WebSocket monitor lifecycle callback invoked by /admin/ws. */
typedef void (*csilk_admin_monitor_fn)(csilk_ctx_t* c);
#endif

/** @brief Visitor callback for iterating registered admin stats providers. */
typedef void (*csilk_admin_stats_visit_fn)(const char*          name,
                                           csilk_admin_stats_fn fn,
                                           void*                user_data);

/** @brief Readiness check callback; return 0 if healthy, -1 if unhealthy (setting *reason_out). */
typedef int (*csilk_ready_check_fn)(csilk_ctx_t* c, const char** reason_out);

#ifndef CSILK_WS_ROOM_DELIVER_FN_DEFINED
#define CSILK_WS_ROOM_DELIVER_FN_DEFINED
/** @brief Delivery callback invoked by optional MQ broker for WebSocket room messages. */
typedef void (*csilk_ws_room_deliver_fn)(csilk_server_t* server,
                                         const char*     room_name,
                                         const uint8_t*  payload,
                                         size_t          len);
#endif

#ifndef CSILK_MQ_RUNTIME_OPS_DEFINED
#define CSILK_MQ_RUNTIME_OPS_DEFINED
/**
 * @brief Optional MQ runtime operations table registered by csilk_mq.
 *
 * Allows Web Core (ws_room.c, session_store.c) to delegate to MQ at runtime
 * without compile-time #ifdef CSILK_HAS_MQ or upward link dependencies.
 */
typedef struct {
    int (*ws_subscribe)(csilk_ctx_t* c, const char* topic, csilk_ws_room_deliver_fn deliver);
    int (*ws_publish)(csilk_ctx_t* c, const char* topic, const uint8_t* payload, size_t len);
    int (*publish_raw)(void* mq, const char* topic, const char* payload, size_t len);
    void* (*ctx_get_mq)(const void* mq_ctx);
    void (*pump_nowait)(void* mq);
} csilk_mq_runtime_ops_t;
#endif

/**
 * @brief Register (idempotently by @p name) a Prometheus metrics collector.
 *
 * @param name Static subsystem identifier (e.g. "mq", "ai", "db").
 * @param fn   Collector callback.
 * @return 0 on success, -1 on invalid arguments or when all slots are full.
 */
CSILK_INTERNAL int _csilk_metrics_register_collector(const char* name, csilk_metrics_collect_fn fn);

/**
 * @brief Invoke all registered Prometheus metrics collectors.
 */
CSILK_INTERNAL void
_csilk_metrics_collect_all(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer);

/**
 * @brief Register (idempotently by @p name) an admin /stats JSON provider.
 */
CSILK_INTERNAL int _csilk_admin_register_stats(const char* name, csilk_admin_stats_fn fn);

/**
 * @brief Invoke @p visitor for each registered admin /stats JSON provider.
 */
CSILK_INTERNAL void _csilk_admin_foreach_stats(csilk_admin_stats_visit_fn visitor, void* user_data);

/**
 * @brief Register (idempotently by @p name) an admin WebSocket monitor hook.
 */
CSILK_INTERNAL int _csilk_admin_register_monitor(const char*            name,
                                                 csilk_admin_monitor_fn on_open,
                                                 csilk_admin_monitor_fn on_close);

/**
 * @brief Notify all registered subsystem monitors when an admin WS opens.
 */
CSILK_INTERNAL void _csilk_admin_notify_monitor_open(csilk_ctx_t* c);

/**
 * @brief Notify all registered subsystem monitors when an admin WS closes.
 */
CSILK_INTERNAL void _csilk_admin_notify_monitor_close(csilk_ctx_t* c);

/**
 * @brief Register (idempotently by @p name) a readiness probe callback.
 */
CSILK_INTERNAL int _csilk_ready_register_check(const char* name, csilk_ready_check_fn fn);

/**
 * @brief Run all registered readiness probes; returns 0 if all pass, -1 on first failure.
 */
CSILK_INTERNAL int _csilk_ready_run_checks(csilk_ctx_t* c, const char** reason_out);

/**
 * @brief Register (or clear with NULL) the optional MQ runtime operations table.
 */
CSILK_INTERNAL void _csilk_register_mq_runtime_ops(const csilk_mq_runtime_ops_t* ops);

/**
 * @brief Retrieve the currently registered MQ runtime operations table (or NULL).
 */
CSILK_INTERNAL const csilk_mq_runtime_ops_t* _csilk_get_mq_runtime_ops(void);

/**
 * @brief Named HTTP route entry registered by an optional subsystem.
 *
 * Allows optional modules (e.g. workflow) to expose generic csilk_handler_t
 * endpoints without linking against csilk_app.
 */
typedef struct {
    const char*     name;
    const char*     method;
    const char*     default_path;
    csilk_handler_t handler;
} csilk_obs_route_entry_t;

/** @brief Visitor callback for iterating registered subsystem routes. */
typedef void (*csilk_obs_route_visit_fn)(const csilk_obs_route_entry_t* entry, void* user_data);

/** @brief Register (idempotently by @p name) a generic subsystem route handler. */
CSILK_INTERNAL int _csilk_obs_register_route(const char*     name,
                                             const char*     method,
                                             const char*     default_path,
                                             csilk_handler_t handler);

/** @brief Look up a registered subsystem route entry by @p name (0 on hit, -1 on miss). */
CSILK_INTERNAL int _csilk_obs_get_route(const char* name, csilk_obs_route_entry_t* out_entry);

/** @brief Iterate all registered subsystem route entries. */
CSILK_INTERNAL void _csilk_obs_foreach_route(csilk_obs_route_visit_fn visitor, void* user_data);

/** @brief Optional AI trace attach callback registered by csilk_observability. */
typedef int (*csilk_ai_trace_attach_fn)(csilk_ctx_t* ctx, const struct csilk_ai_trace_s* trace);

/** @brief Register (or clear with NULL) the OTLP AI trace attach hook. */
CSILK_INTERNAL void _csilk_obs_register_ai_trace_attach(csilk_ai_trace_attach_fn fn);

/** @brief Attach an AI trace to @p ctx if an observability hook is registered (no-op otherwise). */
CSILK_INTERNAL int _csilk_obs_attach_ai_trace(csilk_ctx_t*                   ctx,
                                              const struct csilk_ai_trace_s* trace);

/**
 * @brief Optional WASM plugin runtime operations registered by csilk_wasm.
 *
 * Allows T2 csilk_workflow to delegate WASM node loading/execution at runtime
 * without compile-time #include "csilk/wasm/wasm.h" or linking T3 csilk_wasm.
 */
typedef struct {
    void* (*load_file)(const char* filepath, const void* config);
    void (*free_plugin)(void* plugin);
    char* (*exec)(
        void* plugin, const char* func_name, const char* json_input, char* err_buf, size_t err_len);
} csilk_wasm_runtime_ops_t;

/** @brief Register (or clear with NULL) the optional WASM runtime operations table. */
CSILK_INTERNAL void _csilk_register_wasm_runtime_ops(const csilk_wasm_runtime_ops_t* ops);

/** @brief Retrieve the currently registered WASM runtime operations table (or NULL). */
CSILK_INTERNAL const csilk_wasm_runtime_ops_t* _csilk_get_wasm_runtime_ops(void);

#endif /* CSILK_OBS_REGISTRY_H */
