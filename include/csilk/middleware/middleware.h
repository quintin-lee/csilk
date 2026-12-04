#pragma once
/**
 * @file middleware.h
 * @brief Optional middleware suite (T2 module `csilk_middleware`).
 *
 * Session management, rate limiting (fixed / keyed / sliding window), WAF,
 * CSRF, token auth and circuit breaker.  Built when CSILK_ENABLE_MIDDLEWARE=ON (default with
 * CSILK_BUILD_STABLE=ON); guarded by CSILK_HAS_MIDDLEWARE in the umbrella
 * header csilk/csilk.h.  Link against csilk::middleware.
 *
 * The always-built Web Core middlewares (recovery, logger, request-id, CORS,
 * gzip, static, metrics, JWT, SSE, multipart, validation, security headers)
 * remain declared in
 * csilk/core/middleware.h.
 *
 * @copyright MIT License
 */

#include <stddef.h>
#include <stdint.h>

#include "csilk/core/types.h"
#include "csilk/core/ctx/context.h"
#include "csilk/core/ctx/response.h"
#include "csilk/middleware/session_store.h"

/** @brief WAF (Web Application Firewall) middleware.
 *
 *  Inspects request path, query parameters, and headers for common attack
 *  patterns (SQL Injection, XSS, Path Traversal). If a violation is detected,
 *  responds with 403 Forbidden and aborts the chain.
 *
 *  @param c  The request context. */
void csilk_waf_middleware(csilk_ctx_t* c);

/* --- Userspace IP/CIDR & Payload WAF Filter --- */

/** @brief Opaque handle for stateful IP/CIDR and payload pattern WAF filter. */
typedef struct csilk_waf_filter_s csilk_waf_filter_t;

/** @brief Action returned by csilk_waf_filter_inspect(). */
typedef enum {
    CSILK_WAF_ACTION_PASS = 0,
    CSILK_WAF_ACTION_DROP = 1,
} csilk_waf_action_t;

/** @brief Create a thread-safe userspace IP/CIDR + payload pattern WAF filter. */
csilk_waf_filter_t* csilk_waf_filter_new(void);

/** @brief Add an IPv4 CIDR filtering rule (e.g., "192.168.1.0/24" or "10.0.0.1"). */
int csilk_waf_filter_add_ip_rule(csilk_waf_filter_t* filter, const char* ip_cidr, uint8_t action);

/** @brief Convenience wrapper to block an IPv4 address or CIDR. */
int csilk_waf_filter_block_ip(csilk_waf_filter_t* filter, const char* ip_str);

/** @brief Add a payload substring pattern rule to drop matching requests. */
int csilk_waf_filter_block_pattern(csilk_waf_filter_t* filter, const char* pattern);

/** @brief Inspect a host-order IPv4 source address and optional payload against filter rules. */
csilk_waf_action_t csilk_waf_filter_inspect(csilk_waf_filter_t* filter,
                                            uint32_t            src_ip,
                                            const uint8_t*      payload,
                                            size_t              len);

/** @brief Free a WAF filter instance. */
void csilk_waf_filter_free(csilk_waf_filter_t* filter);

/**
 * @brief Simple per-IP rate-limiting middleware.
 *
 * Uses a fixed-window counter per client IP.  If the limit is exceeded a
 * 429 Too Many Requests response is sent and the handler chain is aborted.
 *
 * @param c     The request context.
 * @param limit Maximum number of requests allowed per minute for a single IP.
 */
void csilk_rate_limit_middleware(csilk_ctx_t* c, int limit);

/**
 * @brief Rate-limit by an explicit caller-supplied key instead of the
 *        client IP (csilk#9a).
 *
 * Use this when the throttle dimension is not the source IP but a
 * business key such as a user_id, tenant_id, API-key, or session id.
 * The key must be a NUL-terminated string that remains valid for the
 * duration of the call.  Saturation behaviour follows the active policy
 * configured via csilk_rate_limit_set_saturation_policy() (default:
 * CSILK_RATE_SATURATION_EVICT_LRU).
 *
 * @param c     The request context.
 * @param limit Maximum number of requests allowed per key within the
 *              60-second sliding window.
 * @param key   The throttle key (e.g. a user id).  Must not be NULL.
 */
void csilk_rate_limit_keyed(csilk_ctx_t* c, int limit, const char* key);

/** @brief Key source for the keyed rate limiter. */
typedef enum {
    CSILK_RATE_KEY_IP,      /**< Use client IP. */
    CSILK_RATE_KEY_IP_PATH, /**< Use IP + request path. */
    CSILK_RATE_KEY_CUSTOM,  /**< Use a custom key extracted by key_fn. */
} csilk_rate_limiter_key_t;

/** @brief Policy applied when an in-memory rate-limiter table is saturated with active keys. */
typedef enum {
    CSILK_RATE_SATURATION_EVICT_LRU =
        0, /**< Reclaim expired slots first, then evict the least-recently-seen slot (default). */
    CSILK_RATE_SATURATION_FAIL_OPEN =
        1, /**< Reclaim expired slots first; if still full, allow the request. */
    CSILK_RATE_SATURATION_FAIL_CLOSED =
        2  /**< Reclaim expired slots first; if still full, reject with 429 Too Many Requests. */
} csilk_rate_saturation_policy_t;

/** @brief Configuration for the keyed rate limiter middleware (csilk#9a). */
typedef struct {
    csilk_rate_limiter_key_t key_type;  /**< How to derive the throttle key. */
    int                      limit;     /**< Max requests per key per window. */
    uint64_t                 window_ms; /**< Window size in milliseconds. */
    /* For CSILK_RATE_KEY_IP_PATH: */
    const char** match_paths;      /**< NULL-terminated paths to rate-limit (NULL = all). */
    const char** exclude_prefixes; /**< NULL-terminated prefixes to skip (NULL = none). */
    /* For CSILK_RATE_KEY_CUSTOM: */
    const char* (*key_fn)(
        csilk_ctx_t*
            c); /**< Extract custom key (returns NUL-terminated string, valid for call duration). */
    csilk_rate_saturation_policy_t
        saturation_policy; /**< Saturation behaviour when key_table has no free/expired slots. */
} csilk_rate_limiter_config_t;

/**
 * @brief Configure the saturation policy for the global per-IP rate-limit table.
 *
 * Defaults to CSILK_RATE_SATURATION_EVICT_LRU.
 * @param policy Saturation policy to apply when all probed slots hold active entries.
 */
void csilk_rate_limit_set_saturation_policy(csilk_rate_saturation_policy_t policy);

/**
 * @brief Query the active saturation policy for the global per-IP rate-limit table.
 */
csilk_rate_saturation_policy_t csilk_rate_limit_get_saturation_policy(void);

/**
 * @brief Keyed rate limiter middleware with configurable throttle key (csilk#9a).
 *
 * Auto-derives the throttle key from the request according to
 * @ref csilk_rate_limiter_config_t::key_type:
 *   - CSILK_RATE_KEY_IP      : per-client-IP (same as csilk_rate_limit_middleware).
 *   - CSILK_RATE_KEY_IP_PATH : composite key of IP + request path, optionally
 *     filtered by match_paths / exclude_prefixes.
 *   - CSILK_RATE_KEY_CUSTOM  : key supplied by the config key_fn callback
 *     (e.g. user_id / tenant_id / API key).
 *
 * Uses the configured @ref csilk_rate_limiter_config_t::window_ms instead of
 * the hardcoded 60-second window of csilk_rate_limit_middleware. Composite and
 * custom keys are tracked in a separate lockless keyed table; saturation
 * behaviour follows @ref csilk_rate_limiter_config_t::saturation_policy
 * (default: CSILK_RATE_SATURATION_EVICT_LRU).
 * The existing per-IP csilk_rate_limit_middleware is unaffected and remains
 * available.
 *
 * @param c       The request context.
 * @param config  Limiter configuration (must remain valid for the call).
 */
void csilk_rate_limiter_middleware(csilk_ctx_t* c, const csilk_rate_limiter_config_t* config);

/**
 * @brief Configuration options for CSRF protection middleware.
 */
typedef struct {
    const char*  cookie_name;        /**< Custom cookie name (default "csrf_token" if NULL). */
    const char*  header_name;        /**< Custom header name (default "X-CSRF-Token" if NULL). */
    const char** exclude_paths;      /**< NULL-terminated array of exact paths to bypass. */
    const char** exclude_prefixes;   /**< NULL-terminated array of path prefixes to bypass. */
    bool (*skip_fn)(csilk_ctx_t* c); /**< Custom predicate callback to bypass verification. */
} csilk_csrf_config_t;

/**
 * @brief Stateless CSRF protection middleware with custom configuration.
 *
 * @param c      The request context.
 * @param config Configuration options (cookie/header names, whitelists, skip predicate).
 */
void csilk_csrf_middleware_ext(csilk_ctx_t* c, const csilk_csrf_config_t* config);

/**
 * @brief Stateless CSRF protection middleware.
 *
 * Checks for a valid CSRF token in the request (via header or form field)
 * on state-changing methods (POST, PUT, DELETE, PATCH).  If the token is
 * missing or invalid the chain is aborted with 403 Forbidden.
 *
 * @param c  The request context.
 */
void csilk_csrf_middleware(csilk_ctx_t* c);

/**
 * @brief Simple token-based authentication middleware.
 *
 * Extracts the Bearer token from the Authorization header, passes it to
 * @p validator, and aborts the chain with 401 if validation fails.
 *
 * @param c         The request context.
 * @param validator Callback that inspects the token and returns 1 for valid,
 *                  0 for invalid.  Called synchronously on the event-loop
 * thread.
 */
void csilk_auth_middleware(csilk_ctx_t* c, csilk_auth_validator_t validator);

/**
 * @brief Session creation options.
 *
 * Passed to csilk_session_new() to configure session behaviour without a
 * proliferating set of setter functions.  All fields have sensible defaults;
 * pass NULL to csilk_session_new() to use them.
 */
typedef struct {
    int     bind_client; /* Non-zero: bind session to client IP+User-Agent
                               fingerprint.  Mismatched clients get a new
                               session. */
    size_t  max_entries; /* Maximum active sessions before LRU eviction
                               (0 = unlimited). */
    int32_t ttl_sec;     /* Session TTL in seconds (0 = use default
                               CSILK_SESSION_TTL_DEFAULT). */
} csilk_session_opts_t;

/**
 * @brief Opaque session handle.
 *
 * Created by csilk_session_new() and released by csilk_session_free().
 * The handle owns its key/value data and is reference-counted internally.
 */
typedef struct csilk_session_s csilk_session_t;

/**
 * @brief Start or resume a session for the current request.
 *
 * If the client sent a session cookie, the existing session is loaded and its
 * expiry extended.  Otherwise a new session is created with a fresh UUID and
 * a Set-Cookie header is added.  The session handle is stored in the context
 * and can be retrieved with csilk_session_get_id() / used with
 * csilk_session_set() / csilk_session_get().
 *
 * @param c    The request context.
 * @param opts Session options (NULL → defaults).
 * @return Opaque session handle, or NULL on failure/OOM.
 */
csilk_session_t* csilk_session_new(csilk_ctx_t* c, const csilk_session_opts_t* opts);

/**
 * @brief Release a session handle and clear the session cookie.
 *
 * Removes all stored session data, drops the store reference, sets a
 * Set-Cookie header with an expired session ID to instruct the client to
 * delete it, and clears the "_session" context entry.
 *
 * @param c    The request context (used to clear the context entry and
 *             clear the cookie).  May be NULL if only resource cleanup is
 *             needed.
 * @param s    Session handle returned by csilk_session_new().  NULL is safe.
 */
void csilk_session_free(csilk_ctx_t* c, csilk_session_t* s);

/**
 * @brief Store a value in the session.
 *
 * If the key already exists in the current session, its value is replaced
 * (running the old value's cleanup callback if one was registered).
 * Otherwise a new key-value pair is prepended to the session's data list.
 *
 * @param c     The request context (used to look up the session).
 * @param key   Null-terminated key string.  Must not be NULL.
 * @param value Opaque pointer to the value to store.  May be NULL.
 *
 * @note The key is duplicated via strdup().  The value pointer is stored
 *       as-is — the caller is responsible for managing its lifetime unless
 *       the value was stored with a cleanup callback.
 */
void csilk_session_set(csilk_ctx_t* c, const char* key, void* value);

/**
 * @brief Retrieve a value from the session.
 *
 * @param c   The request context (used to look up the session).
 * @param key Null-terminated key string.  Must not be NULL.
 * @return The value previously stored with csilk_session_set(), or NULL if
 *         not found or no session is active.
 */
void* csilk_session_get(csilk_ctx_t* c, const char* key);

/**
 * @brief Get the session ID string for the current request.
 *
 * @param c  The request context.  Must not be NULL.
 * @return The null-terminated session ID string, or NULL if no session is
 *         active for this request.
 */
const char* csilk_session_get_id(csilk_ctx_t* c);

/**
 * @brief Generate a cryptographically random CSRF token.
 *
 * Produces a hex-encoded 32-byte (256-bit) random token.
 *
 * @param[out]  buf       Output buffer.  Must be at least 33 bytes for the
 *                        64-character hex string plus NUL terminator.
 * @param       buf_size  Size of @p buf in bytes.
 * @return 0 on success, -1 if @p buf_size is too small or the RNG fails.
 */
int csilk_csrf_generate_token(char* buf, size_t buf_size);

/* --- Circuit Breaker Middleware --- */

/** @brief Opaque Circuit Breaker instance handle. */
typedef struct csilk_circuit_breaker_s csilk_circuit_breaker_t;

/** @brief Circuit Breaker configuration settings. */
typedef struct {
    int failure_threshold;   /**< Consecutive failures before opening (default 5). */
    int recovery_timeout_ms; /**< Time in ms before attempting HALF_OPEN probe (default 5000ms). */
    int half_open_success_threshold; /**< Consecutive HALF_OPEN successes needed to close (default 1). */
} csilk_circuit_breaker_config_t;

/** @brief Create a new Circuit Breaker.
 * @param config Configuration options.
 * @return Circuit breaker handle. */
csilk_circuit_breaker_t* csilk_circuit_breaker_new(const csilk_circuit_breaker_config_t* config);

/** @brief Circuit Breaker middleware handler.
 * If breaker is OPEN, aborts chain with 503 Service Unavailable.
 * @param c Request context.
 * @param cb Circuit Breaker handle. */
void csilk_circuit_breaker_middleware(csilk_ctx_t* c, csilk_circuit_breaker_t* cb);

/** @brief Record a successful downstream operation on the Circuit Breaker.
 * @param cb Circuit Breaker handle. */
void csilk_circuit_breaker_record_success(csilk_circuit_breaker_t* cb);

/** @brief Record a failed downstream operation on the Circuit Breaker.
 * @param cb Circuit Breaker handle. */
void csilk_circuit_breaker_record_failure(csilk_circuit_breaker_t* cb);

/** @brief Get current state of the Circuit Breaker.
 * @param cb Circuit Breaker handle.
 * @return 0 = CLOSED, 1 = OPEN, 2 = HALF_OPEN. */
int csilk_circuit_breaker_get_state(const csilk_circuit_breaker_t* cb);

/** @brief Free a Circuit Breaker handle.
 * @param cb Circuit Breaker handle. */
void csilk_circuit_breaker_free(csilk_circuit_breaker_t* cb);

/* --- Sliding Window Rate Limiter Middleware --- */

/** @brief Opaque Sliding Window Rate Limiter handle. */
typedef struct csilk_sliding_limiter_s csilk_sliding_limiter_t;

/** @brief Create a new Sliding Window Rate Limiter instance.
 * @param limit_per_window Maximum requests allowed per window.
 * @param window_ms Window duration in milliseconds (e.g., 60000ms for 1 min).
 * @return Sliding window rate limiter handle. */
csilk_sliding_limiter_t* csilk_sliding_limiter_new(int limit_per_window, uint64_t window_ms);

/** @brief Sliding Window Rate Limiting middleware.
 * Prevents window-boundary burst traffic using weighted sliding window counts.
 * If exceeded, responds with 429 Too Many Requests and sets Retry-After header.
 * @param c Request context.
 * @param limiter Limiter handle. */
void csilk_sliding_rate_limit_middleware(csilk_ctx_t* c, csilk_sliding_limiter_t* limiter);

/** @brief Free a Sliding Window Rate Limiter handle.
 * @param limiter Limiter handle. */
void csilk_sliding_limiter_free(csilk_sliding_limiter_t* limiter);
