/**
 * @file ctx_json.c
 * @brief JSON binding and cookie parsing helpers for csilk context.
 *
 * @copyright MIT License
 */

#include <string.h>

#include "csilk/core/platform.h"
#include "csilk/core/json/json.h"
#include "internal/ctx_internal.h"
#include "internal/internal.h"

/** @brief Parse the request body as JSON using cJSON.
 *
 * @param c The request context.
 * @return A cJSON object parsed from the request body, or NULL if the body
 *         is NULL or the JSON is invalid.
 * @note The caller owns the returned cJSON object and must free it with
 *       csilk_json_free(). For error details use csilk_bind_json_err(). */
csilk_json_t*
csilk_bind_json(csilk_ctx_t* c)
{
    if (!c || !c->request.body) {
        return NULL;
    }
    return csilk_json_parse_len(c->request.body, c->request.body_len);
}

/** @brief Parse the request body as JSON with detailed error feedback.
 *
 * Like csilk_bind_json() but sets @p error to a descriptive string on
 * failure (e.g., "Null context", "No request body", or the cJSON parse
 * error position).
 *
 * @param c     The request context.
 * @param error [out] Optional pointer to receive a static error string.
 * @return A cJSON object parsed from the request body, or NULL on failure.
 * @note The caller owns the returned cJSON object and must free it.
 *       The @p error string is a static pointer (do not free). */
csilk_json_t*
csilk_bind_json_err(csilk_ctx_t* c, const char** error)
{
    if (error) {
        *error = NULL;
    }
    if (!c) {
        if (error) {
            *error = "Null context";
        }
        return NULL;
    }
    if (!c->request.body) {
        if (error) {
            *error = "No request body";
        }
        return NULL;
    }
    csilk_json_t* json = csilk_json_parse_len(c->request.body, c->request.body_len);
    if (!json) {
        if (error) {
            *error = NULL;
        }
        if (error && !*error) {
            *error = "Invalid JSON";
        }
        return NULL;
    }
    return json;
}

/** @brief Get a cookie value by its name from the Cookie header.
 *
 * Parses the "Cookie" request header by splitting on "; " and then on "=".
 * Returns the value for the first cookie matching @p name.
 *
 * @param c    The request context.
 * @param name Cookie name to look up.
 * @return The cookie value string (arena-allocated), or NULL if the cookie
 *         is not found, the header is absent, or the context/arena is NULL.
 * @note The returned value is URL-decoded only as much as the raw header
 *       contains. Cookie attributes (path, domain, etc.) are not supported. */
const char*
csilk_ctx_get_cookie(csilk_ctx_t* c, const char* name)
{
    if (!c || !name || !c->arena) {
        return NULL;
    }
    const char* cookie_header = csilk_ctx_get_header(c, "Cookie");
    if (!cookie_header) {
        return NULL;
    }

    char* cookies = csilk_arena_strdup(c->arena, cookie_header);
    if (!cookies) {
        return NULL;
    }

    char* saveptr;
    char* cookie = csilk_strtok_r(cookies, "; ", &saveptr);

    while (cookie) {
        char* eq = strchr(cookie, '=');
        if (eq) {
            *eq = '\0';
            if (strcmp(cookie, name) == 0) {
                return csilk_arena_strdup(c->arena, eq + 1);
            }
        }
        cookie = csilk_strtok_r(NULL, "; ", &saveptr);
    }

    return NULL;
}
