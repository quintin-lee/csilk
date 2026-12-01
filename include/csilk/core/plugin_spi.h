#pragma once
/**
 * @file plugin_spi.h
 * @brief Public Service Provider Interface (SPI) for out-of-tree csilk plugins
 *        and decoupled optional domain modules.
 *
 * Exposes opaque per-server extension slots, observability/route registration
 * hooks, and a string-keyed capability vtable registry so optional modules and
 * external plugin repositories can integrate cleanly using only installed
 * public headers without depending on internal framework structs.
 *
 * @copyright MIT License
 */

#include <stddef.h>

#include "csilk/core/json/json.h"
#include "csilk/core/server/server.h"
#include "csilk/core/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Standard capability key published by csilk_mq (csilk_mq_runtime_ops_t). */
#define CSILK_CAP_MQ_RUNTIME_OPS "csilk.mq.runtime_ops"

/** @brief Standard capability key published by csilk_wasm (csilk_wasm_runtime_ops_t). */
#define CSILK_CAP_WASM_RUNTIME_OPS "csilk.wasm.runtime_ops"

/** @brief Standard capability key published by csilk_observability for AI trace binding. */
#define CSILK_CAP_AI_TRACE_ATTACH "csilk.obs.ai_trace_attach"

#ifndef CSILK_SERVER_TEARDOWN_FN_DEFINED
#define CSILK_SERVER_TEARDOWN_FN_DEFINED
/** @brief Server shutdown teardown callback invoked LIFO during csilk_server_free(). */
typedef void (*csilk_server_teardown_fn)(csilk_server_t* server);
#endif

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

/**
 * @brief Retrieve a named extension pointer stored on @p server.
 *
 * @param server Server instance.
 * @param key    Non-empty extension key.
 * @return Stored extension pointer, or NULL if unset or arguments invalid.
 */
void* csilk_server_get_ext(csilk_server_t* server, const char* key);

/**
 * @brief Store a named extension pointer on @p server with optional teardown hook.
 *
 * If @p value is non-NULL and @p teardown is non-NULL, @p teardown is registered
 * to execute (LIFO) during csilk_server_free() after worker threads join.
 *
 * @param server   Server instance.
 * @param key      Static non-empty extension key string.
 * @param value    Extension pointer (or NULL to clear the slot).
 * @param teardown Optional teardown callback invoked on server destruction.
 * @return 0 on success, -1 on invalid arguments or slot capacity exhaustion.
 */
int csilk_server_set_ext(csilk_server_t*          server,
                         const char*              key,
                         void*                    value,
                         csilk_server_teardown_fn teardown);

/**
 * @brief Register (idempotently by @p name) a Prometheus metrics collector.
 *
 * @param name Static subsystem identifier (e.g. "ai", "mq", "db").
 * @param fn   Collector callback invoked by /metrics.
 * @return 0 on success, -1 on invalid arguments or slot exhaustion.
 */
int csilk_obs_register_metrics(const char* name, csilk_metrics_collect_fn fn);

/**
 * @brief Register (idempotently by @p name) an admin /stats JSON provider.
 *
 * @param name Static subsystem identifier.
 * @param fn   Snapshot callback returning a heap csilk_json_t* object.
 * @return 0 on success, -1 on invalid arguments or slot exhaustion.
 */
int csilk_obs_register_admin_stats(const char* name, csilk_admin_stats_fn fn);

/**
 * @brief Register (idempotently by @p name) an admin WebSocket monitor hook.
 *
 * @param name     Static subsystem identifier.
 * @param on_open  Optional callback invoked when an admin WS connection opens.
 * @param on_close Optional callback invoked when an admin WS connection closes.
 * @return 0 on success, -1 on invalid arguments or slot exhaustion.
 */
int csilk_obs_register_admin_monitor(const char*            name,
                                     csilk_admin_monitor_fn on_open,
                                     csilk_admin_monitor_fn on_close);

/**
 * @brief Register (idempotently by @p name) a named subsystem HTTP route handler.
 *
 * Allows optional subsystems or external plugins to expose built-in routes
 * without linking directly against app builder symbols.
 *
 * @param name         Static route identifier (e.g. "workflow_ui").
 * @param method       HTTP method string (e.g. "GET").
 * @param default_path Default mount path (e.g. "/workflow/ui").
 * @param handler      Request handler callback.
 * @return 0 on success, -1 on invalid arguments or slot exhaustion.
 */
int csilk_obs_register_route(const char*     name,
                             const char*     method,
                             const char*     default_path,
                             csilk_handler_t handler);

/**
 * @brief Publish (or clear) a global named runtime capability ops table.
 *
 * Thread-safe registration intended for cross-module runtime discovery (e.g.
 * CSILK_CAP_MQ_RUNTIME_OPS). Passing @p ops == NULL unregisters @p name.
 *
 * @param name Non-empty capability identifier.
 * @param ops  Pointer to static/long-lived capability vtable, or NULL to clear.
 * @return 0 on success, -1 on invalid arguments or allocation failure.
 */
int csilk_plugin_register_capability(const char* name, const void* ops);

/**
 * @brief Look up a previously published global capability ops table by @p name.
 *
 * @param name Capability identifier.
 * @return Registered ops pointer, or NULL if unregistered or invalid.
 */
const void* csilk_plugin_get_capability(const char* name);

#ifdef __cplusplus
}
#endif
