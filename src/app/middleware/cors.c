/**
 * @file cors.c
 * @brief CORS middleware implementation.
 * @copyright MIT License
 */

#include <stdio.h>
#include <string.h>

#include "internal/internal.h"

/**
 * @brief CORS middleware — sets cross-origin headers and handles preflight
 *        requests.
 *
 * Applies the configured Access-Control-* headers to every response. When the
 * Vary: Origin header is set for non-wildcard origins. If the incoming request
 * is an OPTIONS preflight (indicated by Access-Control-Request-Method), the
 * middleware short-circuits with a 204 No Content response instead of
 * forwarding to downstream handlers.
 *
 * @param c       The request context.
 * @param config  Pointer to a CORS configuration struct specifying allowed
 *                origins, methods, headers, credentials, and max-age. Must
 *                remain valid for the duration of the call.
 *
 * @note This middleware always calls csilk_next() for non-preflight requests
 *       after setting response headers.
 * @warning The config pointer is not deep-copied; the caller must ensure it
 *          lives long enough for the current request.
 */
void
csilk_cors_middleware(csilk_ctx_t* c, const csilk_cors_config_t* config)
{
    if (!c || !config) {
        CSILK_LOG_E("CORS: Middleware error: invalid arguments (c: %p, config: %p)",
                    (void*)c,
                    (void*)config);
        if (c) {
            csilk_next(c);
        }
        return;
    }

    const char* origin = csilk_ctx_get_header(c, "Origin");
    CSILK_LOG_T("CORS: Middleware triggered for request %p (Origin: %s, Method: %s)",
                (void*)c,
                origin ? origin : "none",
                csilk_ctx_get_method(c) ? csilk_ctx_get_method(c) : "none");

    /* Per the Fetch spec, Vary: Origin must be set for non-wildcard origins
     so caches do not serve CORS responses across different origins. */
    if (config->allow_origin_list) {
        /* (csilk#9c) Multi-origin list: check the request Origin against the
         * NULL-terminated allow_origin_list.  On a match, echo the request's
         * own Origin back (when echo_origin) or use a fixed list value.
         * On no match, no Access-Control-Allow-Origin header is set. */
        int         matched = 0;
        const char* matched_origin = NULL;
        for (int i = 0; config->allow_origin_list[i]; i++) {
            if (origin && config->allow_origin_list[i] &&
                strcmp(origin, config->allow_origin_list[i]) == 0) {
                matched = 1;
                matched_origin = config->allow_origin_list[i];
                break;
            }
        }
        if (matched) {
            const char* allow = config->echo_origin ? origin : matched_origin;
            if (config->allow_credentials && strcmp(allow, "*") == 0) {
                CSILK_LOG_W("CORS: Cannot use wildcard origin with credentials");
            } else {
                CSILK_LOG_T(
                    "CORS: Origin %s matched allow_origin_list; allowing %s", origin, allow);
                csilk_ctx_set_header(c, "Access-Control-Allow-Origin", allow);
                /* Echoed (or specific) origin is non-wildcard -> add Vary: Origin. */
                if (strcmp(allow, "*") != 0) {
                    csilk_ctx_set_header(c, "Vary", "Origin");
                }
            }
        } else {
            CSILK_LOG_D("CORS: Origin %s not in allow_origin_list; no allow-origin header",
                        origin ? origin : "(none)");
        }
    } else if (config->allow_origin) {
        /* Legacy single-origin behavior. */
        /* Reject wildcard origin with credentials (RFC 6454 §6.2) */
        int reject_wildcard = (config->allow_credentials && strcmp(config->allow_origin, "*") == 0);

        if (reject_wildcard) {
            CSILK_LOG_W("CORS: Cannot use wildcard origin with credentials");
        } else {
            CSILK_LOG_T("CORS: Setting CORS header Access-Control-Allow-Origin: %s",
                        config->allow_origin);
            csilk_ctx_set_header(c, "Access-Control-Allow-Origin", config->allow_origin);
            if (strcmp(config->allow_origin, "*") != 0) {
                csilk_ctx_set_header(c, "Vary", "Origin");
            }
        }
    }

    if (config->allow_methods) {
        csilk_ctx_set_header(c, "Access-Control-Allow-Methods", config->allow_methods);
    }

    if (config->allow_headers) {
        csilk_ctx_set_header(c, "Access-Control-Allow-Headers", config->allow_headers);
    }

    if (config->allow_credentials) {
        csilk_ctx_set_header(c, "Access-Control-Allow-Credentials", "true");
    }

    if (config->max_age > 0) {
        char buf[32];
        int  n = snprintf(buf, sizeof(buf), "%d", config->max_age);
        if (n > 0 && (size_t)n < sizeof(buf)) {
            csilk_ctx_set_header(c, "Access-Control-Max-Age", buf);
        }
    }

    /* Preflight detection: OPTIONS + Access-Control-Request-Method indicates
     a CORS preflight request (Fetch §4.6). Short-circuit with 204 instead
     of forwarding to the actual route handler. */
    const char* req_method = csilk_ctx_get_header(c, "Access-Control-Request-Method");
    if (csilk_ctx_get_method(c) && strcmp(csilk_ctx_get_method(c), "OPTIONS") == 0 && req_method) {
        CSILK_LOG_D("CORS: Handling preflight OPTIONS request for request %p, returning 204",
                    (void*)c);
        csilk_string(c, CSILK_STATUS_NO_CONTENT, "");
        csilk_abort(c);
        return;
    }
    csilk_next(c);
}
