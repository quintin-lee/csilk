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
 * @version 1.6.0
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
