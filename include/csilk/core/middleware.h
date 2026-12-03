#pragma once
/**
 * @file middleware.h
 * @brief Built-in middleware and utility handlers for the csilk framework.
 *
 * Provides the always-built Web Core middleware: logging, CORS, JWT
 * validation, gzip compression, static file serving, SSE, metrics, request
 * IDs, panic recovery, and health checks.  Session, rate limiting, WAF,
 * CSRF, token auth and circuit breaker live in the
 * optional csilk_middleware module (csilk/middleware/middleware.h).
 *
 * @version 1.5.0
 * @copyright MIT License
 */

#include <time.h>

#include "csilk/core/types.h"
#include "csilk/core/ctx/context.h"
#include "csilk/core/ctx/response.h"
#include "csilk/crypto/crypto.h"

/**
 * @brief Pass control to the next handler in the middleware/handler chain.
 *
 * Implements the "onion" model: handlers before csilk_next run on the way in,
 * handlers after csilk_next run on the way out (after downstream handlers).
 * Call csilk_is_aborted after returning to check whether a downstream handler
 * called csilk_abort.
 *
 * @param c  The request context.
 */
void csilk_next(csilk_ctx_t* c);

/**
 * @brief Immediately abort the handler chain.
 *
 * No further handlers or middleware run (except code after csilk_next in the
 * current handler that checks csilk_is_aborted).  The response accumulated
 * so far is sent to the client.
 *
 * @param c  The request context.
 */
void csilk_abort(csilk_ctx_t* c);

/** @brief Panic-recovery middleware.
 *
 *  Wraps the handler chain and catches panics or critical errors during request
 *  execution (if `c->panicked` is set). If an error is detected, this middleware
 *  sends a 500 response and logs the error instead of cascading failures.
 *
 *  Should be registered as the outermost middleware.
 *
 *  @param c  The request context. */
void csilk_recovery_handler(csilk_ctx_t* c);

/** @brief Trigger a panic (caught by recovery middleware).
 *
 *  Marks the context as panicked and aborted, stops the handler chain execution,
 *  and triggers the recovery cleanup path.
 *
 *  @param c  The request context. */
void csilk_panic(csilk_ctx_t* c);

/** @brief Logging middleware handler.
 * Logs request method, path, and processing time.
 * @param c The request context. */
void csilk_logger_handler(csilk_ctx_t* c);

/** @brief Request ID middleware.
 * Generates a unique ID for each request and sets X-Request-Id header.
 * @param c The request context. */
void csilk_request_id_middleware(csilk_ctx_t* c);

/** @brief Built-in Health Check handler.
 * Returns a simple JSON response {"status": "up"}.
 * @param c The request context. */
void csilk_health_check_handler(csilk_ctx_t* c);

/** @brief Built-in Readiness Check handler.
 * Performs deep health check (MQ, connections) and returns 200 or 503.
 * @param c The request context. */
void csilk_ready_check_handler(csilk_ctx_t* c);

/**
 * @brief CORS middleware — handles preflight and adds CORS headers.
 *
 * Must be called as a route or group middleware.  For preflight OPTIONS
 * requests the middleware sends the appropriate headers and aborts the chain
 * (status 204).  For other requests the CORS headers are added and the chain
 * continues.
 *
 * @param c      The request context.
 * @param config CORS settings.  Must remain valid for the call duration.
 */
void csilk_cors_middleware(csilk_ctx_t* c, const csilk_cors_config_t* config);

/**
 * @brief Gzip response compression middleware.
 *
 * If the client advertises gzip/deflate support (Accept-Encoding header),
 * this middleware compresses the response body transparently.  Must be
 * registered as a group-level or server-level middleware that wraps the
 * handler chain.
 *
 * @param c  The request context.
 */
void csilk_gzip_middleware(csilk_ctx_t* c);

/**
 * @brief JWT authentication middleware.
 *
 * Extracts the Bearer token from the Authorization header, verifies it,
 * and stores the decoded payload in the context under the key "jwt_payload".
 * If the token is missing or invalid, responds with 401 Unauthorized and
 * aborts the chain.
 *
 * @param c      The request context.
 * @param secret Secret key for token verification.
 */
void csilk_jwt_middleware(csilk_ctx_t* c, const char* secret);

/**
 * @brief Serve static files from a local directory.
 *
 * Maps the current request path to a file under @p root_dir.  If the file
 * exists and is readable its contents are sent with the appropriate
 * Content-Type.  If not found the handler chain continues (so a 404 handler
 * can pick it up).
 *
 * @note The URL prefix must be stripped from c->request.path before calling
 *       this function (the low-level API uses the raw path).  Use
 *       csilk_app_static() for automatic prefix handling.
 *
 * @param c        The request context.
 * @param root_dir Absolute or relative path to the directory to serve.
 */
void csilk_static(csilk_ctx_t* c, const char* root_dir);

/**
 * @brief Prometheus metrics middleware.
 *
 * Tracks request-level metrics: QPS, latency distribution histogram, and
 * HTTP status code counters.  Should be added early in the middleware chain.
 *
 * @param c   The request context.
 * @param arg Optional config string (currently unused, pass NULL).
 */
void csilk_metrics_middleware(csilk_ctx_t* c, const char* arg);

/**
 * @brief Prometheus /metrics endpoint handler.
 *
 * Exposes collected metrics in the standard Prometheus text exposition format
 * (content-type: text/plain; version=0.0.4).
 *
 * @param c  The request context.
 */
void csilk_metrics_handler(csilk_ctx_t* c);
/** @brief Get the total number of requests processed.
 *  @return Total request count since the server started. */
uint64_t csilk_metrics_get_total_requests(void);
/** @brief Get the cumulative request processing duration.
 *  @return Total duration in microseconds since the server started. */
uint64_t csilk_metrics_get_total_duration(void);

/**
 * @brief Parse a multipart/form-data request body.
 *
 * Iterates over all parts in the request body (using the Content-Type
 * boundary) and calls @p handler for each.  Files and form fields are
 * treated uniformly — check the filename field to distinguish them.
 *
 * @param c       The request context.
 * @param handler Callback invoked once per part.
 */
void csilk_multipart_parse(csilk_ctx_t* c, csilk_multipart_handler_t handler);

/**
 * @brief Validate request parameters against a set of rules.
 *
 * Iterates through the rule array and checks each field for presence,
 * type, and range constraints.  Returns the name of the first field that
 * fails validation.
 *
 * @param c     The request context.
 * @param rules NULL-terminated array of csilk_valid_rule_t.  The array must
 *              end with an entry whose field field is NULL.
 * @return NULL if all rules pass, or a pointer to the failing @p field name
 *         (the returned pointer points into the rule array, not into the
 * context).
 */
const char* csilk_validate(csilk_ctx_t* c, const csilk_valid_rule_t* rules);

/** @brief Get security-related request statistics.
 *  @param[out] stats Pointer to receive the current security stats. */
void csilk_security_get_stats(csilk_security_stats_t* stats);
/** @brief Get process-level statistics (memory, CPU).
 *  @param[out] stats Pointer to receive the current process stats. */
void csilk_process_get_stats(csilk_process_stats_t* stats);

/* --- JWT Generation and Verification --- */

/**
 * @brief Generate a signed JWT token (HS256).
 *
 * Creates a three-part JWT (header.payload.signature) using HMAC-SHA256.
 * The @p payload is used as-is for the claims.
 *
 * @param c       Request context (for crypto-driver access).
 * @param payload cJSON object containing JWT claims (e.g., {"sub":"123"}).
 *                Not modified; ownership stays with caller.
 * @param secret  Secret key string for HMAC signing.
 * @return A heap-allocated JWT string (caller must free), or NULL on failure.
 */
char* csilk_jwt_generate(csilk_ctx_t* c, csilk_json_t* payload, const char* secret);

/**
 * @brief Verify a JWT token and extract its payload.
 *
 * Validates the signature (HMAC-SHA256), checks the "exp" claim if present,
 * and returns the parsed payload.
 *
 * @param c      Request context (for crypto-driver access).
 * @param token  The JWT string to verify.
 * @param secret Secret key for HMAC verification.
 * @return A heap-allocated cJSON object with the payload claims, or NULL if
 *         the token is invalid or expired.  Caller must free with cJSON_Delete.
 */
csilk_json_t* csilk_jwt_verify(csilk_ctx_t* c, const char* token, const char* secret);

/* --- Extended JWT API (RS256, ES256 support) --- */

/** @brief Generate a signed JWT with an explicit algorithm.
 *  @param c         Request context (for crypto-driver access).
 *  @param payload   cJSON claims object (not modified; caller retains ownership).
 *  @param key       Signing key (HMAC secret or PEM private key).
 *  @param key_len   Length of @p key in bytes.
 *  @param algorithm JWT algorithm (CSILK_JWT_HS256, CSILK_JWT_RS256, etc.).
 *  @return Heap-allocated JWT string (caller must free), or NULL on failure. */
char* csilk_jwt_generate_ex(csilk_ctx_t*    c,
                            csilk_json_t*   payload,
                            const char*     key,
                            size_t          key_len,
                            csilk_jwt_alg_t algorithm);
/** @brief Verify a JWT with an explicit algorithm.
 *  @param c         Request context.
 *  @param token     The JWT string to verify.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param algorithm Expected JWT algorithm.
 *  @return Heap-allocated cJSON payload (caller must cJSON_Delete), or NULL if invalid/expired. */
csilk_json_t* csilk_jwt_verify_ex(
    csilk_ctx_t* c, const char* token, const char* key, size_t key_len, csilk_jwt_alg_t algorithm);

/** @brief Verify a JWT with configurable validation options (algorithm, require_exp policy, leeway).
 *  @param c         Request context.
 *  @param token     The JWT string to verify.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Validation options struct (may be NULL for defaults).
 *  @return Heap-allocated cJSON payload (caller frees), or NULL on verification failure. */
csilk_json_t* csilk_jwt_verify_options(csilk_ctx_t*               c,
                                       const char*                token,
                                       const char*                key,
                                       size_t                     key_len,
                                       const csilk_jwt_options_t* options);

/** @brief JWT middleware with explicit algorithm support (RS256, ES256).
 *  @param c         Request context.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param algorithm Expected JWT algorithm. */
void
csilk_jwt_middleware_ex(csilk_ctx_t* c, const char* key, size_t key_len, csilk_jwt_alg_t algorithm);

/** @brief JWT middleware with configurable validation policy (e.g., CSILK_JWT_REQUIRE_EXP).
 *  @param c         Request context.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Validation options struct (may be NULL for defaults). */
void csilk_jwt_middleware_options(csilk_ctx_t*               c,
                                  const char*                key,
                                  size_t                     key_len,
                                  const csilk_jwt_options_t* options);

/** @brief Verify a JWT with issuer/audience validation (see csilk_jwt_options_ext_t).
 *  @param c         Request context.
 *  @param token     The JWT string to verify.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Extended validation options (must not be NULL).
 *  @return Heap-allocated cJSON payload (caller frees), or NULL on failure. */
csilk_json_t* csilk_jwt_verify_options_ext(csilk_ctx_t*                   c,
                                           const char*                    token,
                                           const char*                    key,
                                           size_t                         key_len,
                                           const csilk_jwt_options_ext_t* options);

/** @brief JWT middleware with issuer/audience validation.
 *  @param c         Request context.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Extended validation options (must not be NULL). */
void csilk_jwt_middleware_options_ext(csilk_ctx_t*                   c,
                                      const char*                    key,
                                      size_t                         key_len,
                                      const csilk_jwt_options_ext_t* options);

/* --- JWT Payload Accessors --- */
/** @brief Get the JWT payload as a raw JSON string.
 *  @param c  Request context (after successful JWT verification).
 *  @return Heap-allocated JSON string of the payload (caller must free), or NULL. */
char* csilk_ctx_get_jwt_payload_json(csilk_ctx_t* c);
/** @brief Free the cached JWT payload string.
 *  @param c  Request context. */
void csilk_ctx_cleanup_jwt_payload(csilk_ctx_t* c);
/** @brief Generate a JWT from a raw JSON payload string.
 *  @param c             Request context.
 *  @param payload_json  NUL-terminated JSON string for the claims.
 *  @param secret        HMAC signing secret.
 *  @return Heap-allocated JWT string (caller must free), or NULL on failure. */
char* csilk_jwt_generate_json(csilk_ctx_t* c, const char* payload_json, const char* secret);
