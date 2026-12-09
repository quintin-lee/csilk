#pragma once
/**
 * @file server.h
 * @brief Server lifecycle: creation, configuration, execution, and shutdown.
 *
 * @version 2.0.2
 * @copyright MIT License
 */

#include <stdatomic.h>

#include "csilk/core/router.h"
#include "csilk/core/middleware.h"
#include "csilk/core/config/hooks.h"
#include "csilk/crypto/crypto.h"
#include "csilk/core/log.h"
#include "csilk/core/primitives/arena.h"

/**
 * @brief Create a new server instance.
 *
 * Allocates and initialises a server bound to the given router.  The server
 * takes ownership of the router and frees it in csilk_server_free.
 *
 * @param router The router to use for request dispatch.  Must not be NULL.
 * @return A new server instance, or NULL on allocation failure.
 */
csilk_server_t* csilk_server_new(csilk_router_t* router);

/**
 * @brief Register global middleware.
 *
 * Middleware is executed for every request in the order it was added.  The
 * handler array has a fixed maximum size (32).
 *
 * Thread-safe registration is guarded by the server's internal config mutex.
 *
 * @warning **Pre-start only**: Must be called before csilk_server_run().
 *          Mutating compiled middleware chains on a running server can race
 *          with concurrent worker dispatch; for runtime updates, build a new
 *          router and swap it atomically via csilk_server_set_router*() or
 *          csilk_hot_update().
 *
 * @param server  Server instance.
 * @param handler Middleware function.
 * @return 0 on success, -1 if arguments are NULL or the handler array is full.
 */
int csilk_server_use(csilk_server_t* server, csilk_handler_t handler);

/**
 * @brief Set a custom handler for 404 (route-not-found) responses.
 *
 * Replaces the default 404 behaviour.  The handler is invoked with the
 * request context (status 404 is NOT pre-set — the handler may set its own).
 * Pass NULL to restore the default 404 handler.
 *
 * @param server  Server instance.
 * @param handler Handler function, or NULL for default.
 */
void csilk_server_set_not_found_handler(csilk_server_t* server, csilk_handler_t handler);

/**
 * @brief Enable single-page application (SPA) fallback mode.
 *
 * Unmatched GET requests serve index.html from @p doc_root instead of
 * returning 404.  Overrides any custom 404 handler.  Useful for serving
 * React/Vue/Angular SPAs where the router handles URLs client-side.
 *
 * Rejects paths containing traversal sequences (`..`) or control characters.
 * Pre-reads `doc_root/index.html` (up to 4 MiB) into an in-memory cache so
 * request dispatch never performs synchronous disk I/O on the event-loop
 * thread; if the file is absent at setup time or exceeds the cache limit,
 * cache-miss requests offload opening/reading to the async I/O worker pool
 * (and use zero-copy `sendfile` for plaintext HTTP/1.1).
 *
 * @param server   Server instance.
 * @param doc_root Directory containing index.html.  The path is copied
 *                 internally.
 */
void csilk_server_set_spa_fallback(csilk_server_t* server, const char* doc_root);

/**
 * @brief Destroy the server and release all resources.
 *
 * Stops the server if running, closes all connections, and frees the
 * router, hooks, and internal structures.
 *
 * **Thread-safety contract**: All worker threads MUST be joined before
 * calling this function.  The RCU/EBR reader-slot destructors run on each
 * thread exit via csilk_key_t; if a thread is still alive when this function
 * writes to the reload manager, it may access freed memory.
 *
 * Furthermore, **no thread (worker or external caller) may hold an active
 * csilk_rcu_token_t acquired via csilk_server_router_acquire() across
 * csilk_server_free(), nor call csilk_server_router_release() after
 * csilk_server_free() begins**: static reader slots are embedded directly
 * inside `server->reload_mgr` and are freed together with `server`.  Normal
 * shutdown joins all workers beforehand, so only external-thread misuse
 * holding a token across teardown can trigger a use-after-free.
 *
 * @param server Server instance to free.
 */
void csilk_server_free(csilk_server_t* server);

/**
 * @brief Request a graceful server shutdown.
 *
 * Signals the event loop to stop after all active requests complete.
 * New connections are refused.
 *
 * @param server Server instance.
 */
void csilk_server_stop(csilk_server_t* server);
/** @brief Get the current connection pool statistics.
 *  @param server      Server instance.
 *  @param[out] active_conn  Pointer to receive active connection count (may be NULL).
 *  @param[out] pooled_conn  Pointer to receive pooled connection count (may be NULL). */
void csilk_server_get_stats(csilk_server_t* server, int* active_conn, int* pooled_conn);

/** @brief Check whether system adaptive backpressure limit is currently exceeded.
 *  @param server Server instance.
 *  @return 1 if backpressure limit (queue depth / latency) is active, 0 otherwise. */
int csilk_server_check_backpressure(csilk_server_t* server);

/**
 * @brief Apply server configuration options.
 *
 * Copies values from @p config into the server's internal state.  Should
 * be called before csilk_server_run.  The config struct may be stack-allocated.
 *
 * @param server Server instance.
 * @param config Pointer to the configuration to apply.
 */
void csilk_server_set_config(csilk_server_t* server, const csilk_server_config_t* config);

/**
 * @brief Retrieve current server configuration options.
 *
 * @param server Server instance.
 * @param out Output buffer to copy configuration into.
 * @return 0 on success, -1 on NULL server or output pointer.
 */
int csilk_server_get_config(const csilk_server_t* server, csilk_server_config_t* out);

/**
 * @brief Set the maximum number of concurrent connections and return the
 * previous limit.
 *
 * @param server Server instance.
 * @param max    New limit (0 = unlimited).
 * @return The previous maximum connections value.
 */
int csilk_server_set_max_connections(csilk_server_t* server, int max);

/**
 * @brief Opt in to trusting reverse-proxy forwarded headers for client IPs.
 *
 * When disabled (the default), csilk_ctx_get_client_ip() ignores the
 * X-Forwarded-For and X-Real-IP request headers because any direct client can
 * forge them; the peer address from the TCP socket is used instead. Enable this
 * only when the server sits behind a trusted reverse proxy that overwrites these
 * headers.
 *
 * @param server  Server instance.
 * @param enabled Non-zero to trust forwarded headers.
 * @return The previous setting (0 or 1), or -1 if @p server is NULL.
 */
int csilk_server_set_trust_proxy_headers(csilk_server_t* server, int enabled);

/**
 * @brief Set the global crypto driver for the server.
 *
 * Replaces the default software crypto routines with a user-provided
 * implementation.  Pass NULL to restore the built-in defaults.
 *
 * @param server The server instance.
 * @param driver Pointer to a csilk_crypto_driver_t, or NULL for defaults.
 *               The driver struct must remain valid for the server's lifetime.
 * @deprecated SOVERSION 5 — zero external driver consumers; slated for removal
 *             with csilk_crypto_driver_t (see docs/dev/sv5-consolidation.md).
 */
void csilk_server_set_crypto_driver(csilk_server_t* server, csilk_crypto_driver_t* driver);

/**
 * @brief Set the cipher driver for symmetric/asymmetric encryption.
 *
 * Replaces the default OpenSSL-based AES-256-GCM / RSA-OAEP / RSA-PSS
 * implementations with a user-provided driver.  Pass NULL to restore the
 * built-in defaults.
 *
 * @param server The server instance.
 * @param driver Pointer to a csilk_cipher_driver_t, or NULL for defaults.
 *               The driver struct must remain valid for the server's lifetime.
 * @deprecated SOVERSION 5 — zero external driver consumers; slated for removal
 *             under C4 Option B (see docs/dev/sv5-consolidation.md).
 */
void csilk_server_set_cipher_driver(csilk_server_t* server, csilk_cipher_driver_t* driver);

/**
 * @brief Replace the context key-value storage driver.
 *
 * @param server Server instance.
 * @param driver Pointer to the new driver, or NULL to restore the default
 *               in-memory arena-backed driver.  The driver struct must remain
 *               valid for the server's lifetime.
 */
void csilk_server_set_storage_driver(csilk_server_t* server, csilk_storage_driver_t* driver);

/**
 * @brief Start the server and enter the I/O event loop (libuv; supports UV_USE_IO_URING=1 on Linux).
 *
 * This call blocks until the server is stopped (csilk_server_stop) or a
 * fatal error occurs.
 *
 * @param server Server instance.
 * @param port   TCP port to listen on.
 * @return 0 on normal shutdown, -1 on initialisation failure.
 */
int csilk_server_run(csilk_server_t* server, int port);

/** @brief RCU / EBR read-side lease token for safe router and code lifecycle.
 *
 *  @warning A token must NOT outlive the owning `csilk_server_t` instance
 *           (`csilk_server_free()`). Always release it via
 *           csilk_server_router_release() before destroying the server. */
typedef struct csilk_rcu_token_s {
    void*    slot;   /**< Opaque reader slot pointer. */
    uint64_t epoch;  /**< Sampled epoch at acquisition. */
    uint8_t  active; /**< 1 if currently in a read-side critical section. */
} csilk_rcu_token_t;

/** @brief Get the router instance attached to a server.
 *  @param server The server instance.
 *  @return Pointer to csilk_router_t. */
csilk_router_t* csilk_server_get_router(csilk_server_t* server);

/**
 * @brief Acquire the active router in an RCU / EBR read-side critical section.
 *
 * Atomically samples the active router and enters a read-side epoch slot,
 * ensuring the router and any dynamic library (.so) code remain valid for the
 * entire duration of request execution.
 *
 * @warning Every acquisition MUST be paired with csilk_server_router_release()
 *          **before** calling csilk_server_free(). Holding a router token
 *          across server destruction is undefined behaviour (use-after-free on
 *          static reader slots embedded in `server->reload_mgr`).
 *
 * @param server Pointer to server instance.
 * @param token  Pointer to token populated with lease tracking state.
 * @return Active router pointer, or NULL if server is NULL.
 */
csilk_router_t* csilk_server_router_acquire(csilk_server_t* server, csilk_rcu_token_t* token);

/**
 * @brief Release an RCU / EBR read-side critical section.
 *
 * Signals that request handler execution on the acquired router has completed.
 *
 * @warning MUST be called before csilk_server_free(). Invoking this after
 *          server teardown accesses freed `server->reload_mgr` memory.
 *
 * @param server Pointer to server instance.
 * @param token  Pointer to token populated by csilk_server_router_acquire().
 */
void csilk_server_router_release(csilk_server_t* server, csilk_rcu_token_t* token);

/** @brief Swap the router instance attached to a server (for hot-reloading).
 *  Atomically publishes the new router using RCU / EBR.  The previous router
 *  is retired and reclaimed safely once all in-flight requests complete.
 *  @param server The server instance.
 *  @param router The new router instance. */
void csilk_server_set_router(csilk_server_t* server, csilk_router_t* router);

/**
 * @brief Swap the router and schedule the old dynamic library handle for deferred cleanup.
 *
 * Atomically publishes new_router and enqueues old_router + dl_handle into the
 * server's EBR retired list. dlclose() and csilk_router_free() are performed
 * only after all in-flight requests that observed the previous generation have finished.
 *
 * @param server    The server instance.
 * @param router    The new router instance.
 * @param dl_handle Dynamic library handle of the OLD library (or NULL if static).
 */
void csilk_server_set_router_ex(csilk_server_t* server, csilk_router_t* router, void* dl_handle);

/**
 * @brief Swap the router with both dynamic library handle and temp file path for deferred cleanup.
 *
 * @param server    The server instance.
 * @param router    The new router instance.
 * @param dl_handle Dynamic library handle of the OLD library (or NULL if static).
 * @param tmp_path  Temporary .so file path to unlink after grace period (or NULL).
 */
void csilk_server_set_router_full(csilk_server_t* server,
                                  csilk_router_t* router,
                                  void*           dl_handle,
                                  const char*     tmp_path);

/**
 * @brief Synchronously wait until all in-flight requests on previous router generations finish.
 *
 * Reclaims all retired routers and unloads dynamic libraries whose grace period has expired.
 *
 * @param server Pointer to server instance.
 */
void csilk_server_wait_grace_period(csilk_server_t* server);

/**
 * @brief Atomically reload the server's default TLS certificate, private key, and optional CA bundle.
 *
 * Loads and validates @p cert_file and @p key_file (plus @p ca_file when non-NULL; if NULL,
 * retains the currently configured CA bundle), rebuilds active SNI contexts against the
 * updated CA/verification policy, and atomically swaps the live OpenSSL context without
 * dropping existing connections. On any validation or load error, preserves the active
 * TLS configuration untouched and returns -1.
 *
 * Convergence: SOVERSION 5 additive TLS operational API.
 *
 * @param server    Server instance.
 * @param cert_file Path to the new PEM certificate chain file (must not be NULL).
 * @param key_file  Path to the new PEM private key file (must not be NULL).
 * @param ca_file   Optional path to a new CA bundle file, or NULL to keep current CA settings.
 * @return 0 on success, -1 on invalid arguments, load failure, or key/cert mismatch.
 */
int csilk_server_reload_tls(csilk_server_t* server,
                            const char*     cert_file,
                            const char*     key_file,
                            const char*     ca_file);

/**
 * @brief Register, update, or remove a per-hostname SNI TLS certificate.
 *
 * Supports exact hostnames and RFC 6125 single-label wildcard patterns (e.g., `*.example.com`),
 * matched ASCII case-insensitively with optional trailing dot stripped. Safe to call both
 * before csilk_server_run() and concurrently at runtime. Passing both @p cert_file and
 * @p key_file as NULL removes the SNI entry for @p hostname.
 *
 * Convergence: SOVERSION 5 additive TLS operational API.
 *
 * @param server    Server instance.
 * @param hostname  Exact hostname or `*.domain` wildcard pattern (must not be NULL or empty).
 * @param cert_file Path to PEM certificate chain file, or NULL (with @p key_file NULL) to remove.
 * @param key_file  Path to PEM private key file, or NULL (with @p cert_file NULL) to remove.
 * @return 0 on success, -1 on invalid hostname/arguments, load failure, or key/cert mismatch.
 */
int csilk_server_set_sni_cert(csilk_server_t* server,
                              const char*     hostname,
                              const char*     cert_file,
                              const char*     key_file);

/**
 * @brief Get the client's IP address.
 *
 * Checks the X-Forwarded-For / X-Real-IP headers first (if present), then
 * falls back to the socket peer address.
 *
 * @param c  The request context.
 * @return A NUL-terminated IP string, or NULL if the address cannot be
 *         determined.  Valid until csilk_ctx_cleanup.
 */
const char* csilk_ctx_get_client_ip(csilk_ctx_t* c);

/* Arena API moved to csilk/core/primitives/arena.h (included above). */
