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

#include "csilk/core/config/config.h"
#include "csilk/core/json/json.h"
#include "csilk/core/server/server.h"
#include "csilk/core/sys_io.h"
#include "csilk/core/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Standard capability key published by csilk_mq (csilk_mq_runtime_ops_t). */
#define CSILK_CAP_MQ_RUNTIME_OPS "csilk.mq.runtime_ops"

/** @brief Standard capability key published by csilk_wasm (csilk_wasm_runtime_ops_t). */
#define CSILK_CAP_WASM_RUNTIME_OPS "csilk.wasm.runtime_ops"

/** @brief Standard capability key published by csilk_openapi (csilk_openapi_ops_t). */
#define CSILK_CAP_OPENAPI_OPS "csilk.openapi.ops"

/** @brief Standard capability key published by csilk_http (csilk_h2_stream_ops_t). */
#define CSILK_CAP_H2_STREAM_OPS "csilk.h2.stream_ops"

/** @brief Standard capability key published by csilk_http (csilk_body_stream_ops_t). */
#define CSILK_CAP_BODY_STREAM_OPS "csilk.http.body_stream_ops"

/** @brief Standard capability key published by csilk_http (csilk_http_client_ops_t). */
#define CSILK_CAP_HTTP_CLIENT_OPS "csilk.http.client_ops"

/** @brief Standard capability key published by csilk_middleware (csilk_jwt_jwks_ops_t). */
#define CSILK_CAP_JWT_JWKS_OPS "csilk.jwt.jwks_ops"

/** @brief Standard capability key published by csilk_runtime (csilk_config_reload_ops_t). */
#define CSILK_CAP_CONFIG_RELOAD_OPS "csilk.config.reload_ops"

#ifndef CSILK_SERVER_TEARDOWN_FN_DEFINED
#define CSILK_SERVER_TEARDOWN_FN_DEFINED
/** @brief Server shutdown teardown callback invoked LIFO during csilk_server_free(). */
typedef void (*csilk_server_teardown_fn)(csilk_server_t* server);
#endif

#ifndef CSILK_SERVER_EXT_TYPES_DEFINED
#define CSILK_SERVER_EXT_TYPES_DEFINED
/** @brief Lazy allocator callback for csilk_server_ensure_ext(). */
typedef void* (*csilk_server_ext_create_fn)(void* arg);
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

#ifndef CSILK_OBS_EXTRA_TYPES_DEFINED
#define CSILK_OBS_EXTRA_TYPES_DEFINED
/** @brief Visitor callback for iterating registered admin stats providers. */
typedef void (*csilk_admin_stats_visit_fn)(const char*          name,
                                           csilk_admin_stats_fn fn,
                                           void*                user_data);

/** @brief Readiness check callback; return 0 if healthy, -1 if unhealthy (setting *reason_out). */
typedef int (*csilk_ready_check_fn)(csilk_ctx_t* c, const char** reason_out);
#endif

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
 * @brief Optional MQ runtime operations table registered via CSILK_CAP_MQ_RUNTIME_OPS.
 */
typedef struct {
    int (*ws_subscribe)(csilk_ctx_t* c, const char* topic, csilk_ws_room_deliver_fn deliver);
    int (*ws_publish)(csilk_ctx_t* c, const char* topic, const uint8_t* payload, size_t len);
    int (*publish_raw)(void* mq, const char* topic, const char* payload, size_t len);
    void* (*ctx_get_mq)(const void* mq_ctx);
    void (*pump_nowait)(void* mq);
} csilk_mq_runtime_ops_t;
#endif

#ifndef CSILK_OPENAPI_OPS_DEFINED
#define CSILK_OPENAPI_OPS_DEFINED
typedef struct csilk_router_s csilk_router_t;
/**
 * @brief Optional OpenAPI / Swagger UI operations table registered via CSILK_CAP_OPENAPI_OPS.
 */
typedef struct {
    void (*serve_openapi)(csilk_ctx_t*    c,
                          csilk_router_t* r,
                          const char*     title,
                          const char*     version,
                          const char*     description);
    void (*serve_swagger_ui)(csilk_ctx_t* c);
    void (*invalidate_cache)(const csilk_router_t* r);
} csilk_openapi_ops_t;
#endif

#ifndef CSILK_H2_STREAM_OPS_DEFINED
#define CSILK_H2_STREAM_OPS_DEFINED
/**
 * @brief HTTP/2 streaming response and trailing-header operations table
 *        registered via CSILK_CAP_H2_STREAM_OPS.
 */
typedef struct {
    int (*is_h2)(csilk_ctx_t* c);
    int (*submit_trailers)(csilk_ctx_t*       c,
                           const char* const* keys,
                           const char* const* vals,
                           size_t             count);
    int (*stream_begin)(csilk_ctx_t* c, int status);
    int (*stream_write)(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last);
} csilk_h2_stream_ops_t;
#endif

#ifndef CSILK_BODY_STREAM_OPS_DEFINED
#define CSILK_BODY_STREAM_OPS_DEFINED
/**
 * @brief Streaming request body chunk callback invoked incrementally as body bytes arrive.
 * @return 0 to continue receiving, negative value to abort the stream/connection.
 */
typedef int (*csilk_body_chunk_cb)(
    csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last, void* user_data);

/**
 * @brief Streaming request body consumption and backpressure operations table
 *        registered via CSILK_CAP_BODY_STREAM_OPS.
 */
typedef struct {
    int (*set_handler)(csilk_ctx_t* c, csilk_body_chunk_cb on_chunk, void* user_data);
    int (*register_route_prefix)(csilk_server_t*     server,
                                 const char*         method,
                                 const char*         prefix,
                                 csilk_body_chunk_cb on_chunk,
                                 void*               user_data);
    int (*unregister_route_prefix)(csilk_server_t* server, const char* method, const char* prefix);
    int (*pause)(csilk_ctx_t* c);
    int (*resume)(csilk_ctx_t* c);
    int (*is_streaming)(const csilk_ctx_t* c);
} csilk_body_stream_ops_t;
#endif

#ifndef CSILK_HTTP_CLIENT_OPS_DEFINED
#define CSILK_HTTP_CLIENT_OPS_DEFINED
/** @brief Opaque pooled outbound HTTP/1.1 client handle. */
typedef struct csilk_http_client_s csilk_http_client_t;

/** @brief Header key/value pair used by outbound client requests and responses. */
typedef struct {
    const char* key;
    const char* value;
} csilk_http_client_header_t;

/** @brief Outbound HTTP/1.1 request descriptor. */
typedef struct {
    const char*                       method;
    const char*                       url;
    const csilk_http_client_header_t* headers;
    size_t                            header_count;
    const void*                       body;
    size_t                            body_len;
    unsigned int                      timeout_ms;
    int                               allow_private_ips;
    int                               tls_verify_peer;
    const char*                       tls_ca_file;
} csilk_http_client_req_t;

/** @brief Outbound HTTP/1.1 response container (free with response_free()). */
typedef struct {
    int                         status;
    csilk_http_client_header_t* headers;
    size_t                      header_count;
    char*                       body;
    size_t                      body_len;
} csilk_http_client_resp_t;

/**
 * @brief Pooled SSRF-safe HTTP/1.1 client and reverse proxy operations table
 *        registered via CSILK_CAP_HTTP_CLIENT_OPS.
 */
typedef struct {
    csilk_http_client_t* (*create)(size_t max_idle_conns, unsigned int idle_timeout_ms);
    void (*destroy)(csilk_http_client_t* client);
    int (*request)(csilk_http_client_t*           client,
                   const csilk_http_client_req_t* req,
                   csilk_http_client_resp_t*      resp_out);
    void (*response_free)(csilk_http_client_resp_t* resp);
    int (*reverse_proxy)(csilk_http_client_t* client,
                         csilk_ctx_t*         c,
                         const char*          upstream_base_url,
                         unsigned int         timeout_ms,
                         int                  allow_private_ips);
} csilk_http_client_ops_t;
#endif

#ifndef CSILK_JWT_JWKS_OPS_DEFINED
#define CSILK_JWT_JWKS_OPS_DEFINED
/** @brief Opaque JWKS key-rotation verifier store handle. */
typedef struct csilk_jwks_store_s csilk_jwks_store_t;

/**
 * @brief JWKS key-rotation verification operations table registered via
 *        CSILK_CAP_JWT_JWKS_OPS by csilk_middleware.
 */
typedef struct {
    csilk_jwks_store_t* (*create)(const char*  jwks_url,
                                  unsigned int refresh_ttl_sec,
                                  int          allow_private_ips);
    void (*destroy)(csilk_jwks_store_t* store);
    int (*load_json)(csilk_jwks_store_t* store, const char* json_str, size_t len);
    int (*refresh_url)(csilk_jwks_store_t* store, unsigned int timeout_ms);
    csilk_json_t* (*verify_token)(csilk_jwks_store_t* store, csilk_ctx_t* c, const char* token);
    size_t (*key_count)(const csilk_jwks_store_t* store);
} csilk_jwt_jwks_ops_t;
#endif

#ifndef CSILK_CONFIG_RELOAD_OPS_DEFINED
#define CSILK_CONFIG_RELOAD_OPS_DEFINED
/** @brief Listener invoked after a validated runtime config reload commits. */
typedef void (*csilk_config_reload_cb)(csilk_server_t*       server,
                                       const csilk_config_t* cfg,
                                       void*                 user_data);

/**
 * @brief Unified runtime configuration hot-reload operations table registered
 *        via CSILK_CAP_CONFIG_RELOAD_OPS by csilk_runtime.
 */
typedef struct {
    int (*apply_config)(csilk_server_t* server, const csilk_config_t* cfg);
    int (*reload_from_memory)(csilk_server_t* server, const char* yaml, size_t len);
    int (*reload_from_file)(csilk_server_t* server, const char* path);
    int (*register_listener)(csilk_server_t* server, csilk_config_reload_cb cb, void* user_data);
    int (*unregister_listener)(csilk_server_t* server, csilk_config_reload_cb cb, void* user_data);
    uint64_t (*version)(csilk_server_t* server);
} csilk_config_reload_ops_t;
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
 * @brief Lazily get or create a named per-server extension pointer.
 *
 * Atomically checks @p key under server configuration lock; if absent, invokes
 * @p create_fn(@p create_arg) and stores the result with optional @p teardown.
 *
 * @param server     Server instance.
 * @param key        Static non-empty extension key string.
 * @param create_fn  Constructor invoked at most once if slot is unset.
 * @param create_arg Opaque argument passed to @p create_fn.
 * @param teardown   Optional teardown callback invoked LIFO on server shutdown.
 * @return Stored or newly created extension pointer, or NULL on error.
 */
void* csilk_server_ensure_ext(csilk_server_t*            server,
                              const char*                key,
                              csilk_server_ext_create_fn create_fn,
                              void*                      create_arg,
                              csilk_server_teardown_fn   teardown);

/**
 * @brief Return the primary I/O event loop bound to @p server.
 *
 * @param server Server instance.
 * @return Event loop pointer, or NULL if @p server is NULL.
 */
csilk_io_loop_t* csilk_server_get_loop(csilk_server_t* server);

/**
 * @brief Drain pending non-blocking callbacks on @p loop during shutdown.
 *
 * @param loop Event loop pointer (no-op if NULL).
 */
void csilk_server_drain_loop(csilk_io_loop_t* loop);

/**
 * @brief Return the event loop belonging to the calling worker thread, or NULL.
 */
csilk_io_loop_t* csilk_worker_get_current_loop(void);

/**
 * @brief Retrieve the active storage driver attached to request context @p c.
 *
 * @param c Request context.
 * @return Storage driver pointer, or NULL if unset or @p c is NULL.
 */
csilk_storage_driver_t* csilk_ctx_get_storage_driver(csilk_ctx_t* c);

/**
 * @brief Flush the serialized response for an asynchronously completed context @p c.
 *
 * @param c Request context.
 */
void csilk_ctx_send_response(csilk_ctx_t* c);

/**
 * @brief Register (idempotently by @p name) a readiness probe callback.
 *
 * @param name Static subsystem identifier.
 * @param fn   Readiness probe callback.
 * @return 0 on success, -1 on invalid arguments or slot exhaustion.
 */
int csilk_obs_register_ready_check(const char* name, csilk_ready_check_fn fn);

/**
 * @brief Iterate all registered admin /stats JSON providers.
 *
 * @param visitor   Callback invoked once per provider.
 * @param user_data Opaque pointer passed through to @p visitor.
 */
void csilk_obs_foreach_admin_stats(csilk_admin_stats_visit_fn visitor, void* user_data);

/**
 * @brief Notify registered subsystem monitors that an admin WebSocket opened.
 *
 * @param c Upgrade request context.
 */
void csilk_obs_notify_admin_monitor_open(csilk_ctx_t* c);

/**
 * @brief Notify registered subsystem monitors that an admin WebSocket closed.
 *
 * @param c Request context.
 */
void csilk_obs_notify_admin_monitor_close(csilk_ctx_t* c);

/**
 * @brief Register (idempotently by @p name) a Prometheus metrics collector.
 *
 * @param name Static subsystem identifier (e.g. "ai", "mq", "db").
 * @param fn   Collector callback invoked by /metrics.
 * @return 0 on success, -1 on invalid arguments or slot exhaustion.
 */
int csilk_obs_register_metrics(const char* name, csilk_metrics_collect_fn fn);

/**
 * @brief Invoke every registered Prometheus metrics collector (obs_registry).
 *
 * Public façade over the internal obs registry used by the T2 observability
 * module's /metrics middleware (SOVERSION 5, sv5 C7a: metrics moved out of
 * T1 Web Core; T2 modules must not include src/internal/ headers).
 *
 * @param c      The request context (may be NULL for collector-only stats).
 * @param emit   Printf-style line emitter (e.g. a buffered writer callback).
 * @param writer Opaque writer forwarded to @p emit.
 */
void csilk_obs_collect_metrics(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer);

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
