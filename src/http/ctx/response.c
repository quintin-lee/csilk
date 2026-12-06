/**
 * @file response.c
 * @brief HTTP response writing — status, headers, JSON, redirect, chunked streaming.
 *
 * Implements all response output functions: status/string/json/redirect,
 * header management (Set-Cookie), and chunked transfer-encoding streaming
 * (csilk_response_write / csilk_response_end).
 * @copyright MIT License
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "csilk/core/platform.h"
#include "csilk/core/json/json.h"
#include "csilk/reflection/reflect.h"
#include "internal/ctx_internal.h"
#include "internal/srv_impl.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"
#include "base/header_map.h"
#include "csilk/core/http/h2.h"

/* --- Status & string --- */

/** @brief Set the HTTP status code for the response.
 *
 * @param c      The request context.
 * @param status HTTP status code (e.g., 200, 404, 500).
 * @note Also accessible via CSILK_STATUS_OK, CSILK_STATUS_NOT_FOUND, etc. */
void
csilk_status(csilk_ctx_t* c, int status)
{
    if (!c) {
        return;
    }
    c->response.status = status;
}

/** @brief Send a plain text response with the given status code.
 *
 * Copies the message string to the request arena (when available) or the
 * heap, sets the Content-Type header to text/plain, and marks the response
 * ready for sending.
 *
 * @param c      The request context.
 * @param status HTTP status code.
 * @param msg    Plain text body (may be NULL).
 * @note Ownership: when arena is unavailable, the strdup'd copy is freed
 *       automatically during csilk_ctx_cleanup(). Safe to pass NULL for msg. */
void
csilk_string(csilk_ctx_t* c, int status, const char* msg)
{
    if (!c) {
        CSILK_LOG_E("Response: csilk_string called with null context");
        return;
    }
    c->response.status = status;
    csilk_response_body_release(c);

    size_t msg_len = msg ? strlen(msg) : 0;
    if (c->arena) {
        c->response.body = msg ? csilk_arena_strdup(c->arena, msg) : NULL;
        c->response.body_len = msg_len;
        c->response.body_ownership = msg ? CSILK_OWN_ARENA : CSILK_OWN_NONE;
    } else {
        char* body = msg ? strdup(msg) : NULL;
        c->response.body = body;
        c->response.body_len = body ? msg_len : 0;
        c->response.body_ownership = body ? CSILK_OWN_HEAP : CSILK_OWN_NONE;
    }
}

/* --- Response header setters --- */

/** @brief Set a response header (replaces any existing value).
 *
 * @param c     The request context.
 * @param key   Header name.
 * @param value Header value. */
void
csilk_set_header(csilk_ctx_t* c, const char* key, const char* value)
{
    map_set(c->arena, &c->response.headers, key, value);
}

/** @brief Add a response header (allows multiple values for the same key).
 *
 * Unlike csilk_set_header() which replaces, this appends to any existing
 * value for the key. Used for Set-Cookie and other multi-value headers.
 *
 * @param c     The request context.
 * @param key   Header name.
 * @param value Header value. */
void
csilk_add_header(csilk_ctx_t* c, const char* key, const char* value)
{
    map_add(c->arena, &c->response.headers, key, value);
}

/* --- Redirect --- */

/** @brief Send an HTTP redirect response.
 *
 * Sets the Location header and sends an immediate redirect response with
 * the specified 3xx status code. Aborts the handler chain.
 *
 * @param c        The request context.
 * @param status   HTTP status code (300-308, defaults to 302 if out of range).
 * @param location Target URL for the redirect.
 * @note After calling this function the handler chain is aborted and no
 *       further handlers execute. */
void
csilk_redirect(csilk_ctx_t* c, int status, const char* location)
{
    if (!c || !location) {
        return;
    }

    /* Normalize status to valid redirect range (300-308) */
    if (status < 300 || status > 308) {
        status = CSILK_STATUS_FOUND; /* 302 */
    }

    /* Filter out control characters first to prevent header injection and
     * bypasses like "ht\ttp://evil.com" or "\x01//evil.com". */
    char   sanitized[1024];
    size_t i = 0;
    size_t j = 0;
    while (location[i] != '\0' && j < sizeof(sanitized) - 1) {
        unsigned char ch = (unsigned char)location[i];
        /* Allow printable ASCII except CR, LF */
        if (ch >= 0x20 && ch <= 0x7E && ch != '\r' && ch != '\n') {
            sanitized[j++] = (char)ch;
        }
        i++;
    }
    sanitized[j] = '\0';
    if (location[i] != '\0') {
        CSILK_LOG_W("Redirect blocked: URL too long");
        csilk_status(c, 400);
        csilk_string(c, 400, "Invalid redirect URL");
        return;
    }

    const char* chk = sanitized;
    while (*chk == ' ') {
        chk++;
    }

    /* Reject absolute and unsafe URLs (http://, https://, //, javascript:, etc.) to prevent open redirect (CWE-601) */
    if ((chk[0] == '/' && (chk[1] == '/' || chk[1] == '\\')) ||
        (chk[0] == '\\' && (chk[1] == '\\' || chk[1] == '/')) ||
        strncasecmp(chk, "http:", 5) == 0 || strncasecmp(chk, "https:", 6) == 0 ||
        strncasecmp(chk, "javascript:", 11) == 0 || strncasecmp(chk, "data:", 5) == 0 ||
        strncasecmp(chk, "vbscript:", 9) == 0 || strstr(chk, "://") != NULL) {
        CSILK_LOG_W("Redirect blocked: absolute or unsafe URL not allowed: %.30s...", sanitized);
        csilk_status(c, 400);
        csilk_string(c, 400, "Invalid redirect URL");
        return;
    }

    csilk_set_header(c, "Location", sanitized);
    csilk_status(c, status);
    csilk_string(c, status, "");
    csilk_abort(c);
}

/** @brief Redirect to another URL using the default status code 302 (Found).
 *
 * Convenience wrapper around csilk_redirect().
 *
 * @param c   The request context.
 * @param url The target URL for the redirect. */
void
csilk_redirect_simple(csilk_ctx_t* c, const char* url)
{
    csilk_redirect(c, CSILK_STATUS_FOUND, url);
}

/* --- Cookie --- */

/** @brief True when @p s can be embedded in a Set-Cookie header safely. */
static bool
cookie_attr_safe(const char* s, bool reject_separators)
{
    for (const unsigned char* p = (const unsigned char*)s; *p != '\0'; p++) {
        if (*p < 0x20 || *p == 0x7f || *p == ';' ||
            (reject_separators && (*p == '=' || *p == ',' || *p == ' '))) {
            return false;
        }
    }
    return true;
}

/** @brief Set a cookie in the response via Set-Cookie header.
 *
 * Constructs a properly formatted Set-Cookie header with the given name,
 * value, and attributes. The cookie is added using csilk_add_header() so
 * multiple cookies can be set on the same response.
 *
 * @param c         The request context.
 * @param name      Cookie name (cannot be NULL).
 * @param value     Cookie value (cannot be NULL).
 * @param max_age   Cookie Max-Age in seconds. Pass 0 to omit, negative for
 *                  immediate expiry (Max-Age=0), positive for a future expiry.
 * @param path      Cookie path (pass NULL for default "/").
 * @param domain    Cookie domain (pass NULL to omit).
 * @param secure    If non-zero, adds the Secure flag.
 * @param http_only If non-zero, adds the HttpOnly flag.
 * @note The cookie is arena-allocated. The name+value and attribute strings
 *       should not contain characters that break cookie formatting. */
void
csilk_set_cookie_ex(csilk_ctx_t* c,
                    const char*  name,
                    const char*  value,
                    int          max_age,
                    const char*  path,
                    const char*  domain,
                    int          secure,
                    int          http_only,
                    const char*  same_site)
{
    if (!c || !c->arena || !name || !value) {
        return;
    }
    /* Reject header-splitting / attribute-injection attempts instead of
     * emitting a malformed or attacker-extended Set-Cookie. */
    if (!cookie_attr_safe(name, true) || !cookie_attr_safe(value, true) ||
        (path && !cookie_attr_safe(path, false)) || (domain && !cookie_attr_safe(domain, false)) ||
        (same_site && !cookie_attr_safe(same_site, false))) {
        CSILK_LOG_W("Cookie: rejecting unsafe attribute value for '%s'", name);
        return;
    }
    size_t buf_size = strlen(name) + strlen(value) + 256;
    if (path) {
        buf_size += strlen(path);
    }
    if (domain) {
        buf_size += strlen(domain);
    }
    if (same_site) {
        buf_size += strlen(same_site) + 16;
    }

    char* buf = csilk_arena_alloc(c->arena, buf_size);
    if (!buf) {
        return;
    }

    int pos = snprintf(buf, buf_size, "%s=%s", name, value);

    if (max_age > 0) {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; Max-Age=%d", max_age);
    } else if (max_age < 0) {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; Max-Age=0");
    }

    if (path) {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; Path=%s", path);
    } else {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; Path=/");
    }

    if (domain) {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; Domain=%s", domain);
    }

    if (secure) {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; Secure");
    }

    if (http_only) {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; HttpOnly");
    }

    if (same_site && same_site[0] != '\0') {
        pos += snprintf(buf + pos, buf_size - (size_t)pos, "; SameSite=%s", same_site);
    }

    csilk_add_header(c, "Set-Cookie", buf);
}

void
csilk_set_cookie(csilk_ctx_t* c,
                 const char*  name,
                 const char*  value,
                 int          max_age,
                 const char*  path,
                 const char*  domain,
                 int          secure,
                 int          http_only)
{
    csilk_set_cookie_ex(c, name, value, max_age, path, domain, secure, http_only, NULL);
}

/* --- JSON --- */

/** @brief Send a JSON response. The cJSON object is freed by this call.
 *
 * Sets the Content-Type header to "application/json", serializes the cJSON
 * object to an unformatted JSON string, and sets it as the response body.
 * The cJSON object is deleted (freed) after serialization — the caller must
 * NOT free it.
 *
 * @param c      The request context.
 * @param status HTTP status code for the response.
 * @param json   cJSON object to serialize. Ownership is taken by this call.
 * @note If there is a previous body marked as managed, it is freed first.
 *       The serialized JSON string is heap-allocated and managed by the
 *       framework. */
void
csilk_json(csilk_ctx_t* c, int status, csilk_json_t* json)
{
    if (!c || !json) {
        if (!c) {
            CSILK_LOG_E("Response: csilk_json called with null context");
        }
        if (!json) {
            CSILK_LOG_E("Response: csilk_json called with null json");
        }
        return;
    }

    c->response.status = status;
    csilk_set_header(c, "Content-Type", "application/json");

    size_t out_len = 0;
    char*  body = csilk_json_serialize(json, &out_len);
    csilk_json_free(json);

    csilk_response_body_release(c);

    if (body) {
        c->response.body = body;
        c->response.body_len = out_len;
        c->response.body_ownership = CSILK_OWN_HEAP;
    }
}

/**
 * @brief Set a JSON string as the response body with an application/json type.
 *
 * Sets the response status, assigns the Content-Type header, frees any prior
 * managed body, and points the response body at @p json_str without copying or
 * taking ownership (ownership set to CSILK_OWN_BORROWED).
 *
 * @param[in] c         Request context (must not be NULL).
 * @param[in] status    HTTP status code to send.
 * @param[in] json_str  NUL-terminated JSON text (must not be NULL); must remain
 *                      valid until the response is written.
 */
void
csilk_json_string(csilk_ctx_t* c, int status, const char* json_str)
{
    if (!c || !json_str) {
        return;
    }

    c->response.status = status;
    csilk_set_header(c, "Content-Type", "application/json");

    csilk_response_body_release(c);

    c->response.body = json_str;
    c->response.body_len = strlen(json_str);
    c->response.body_ownership = CSILK_OWN_BORROWED;
}

/** @brief Send a JSON error response containing an "error" field (no-heap
 *  hot path).
 *
 * Uses a bounded stack buffer for small error messages (the common case).
 * Falls back to cJSON if the message is too large for the stack buffer.
 *
 * @param c       The request context.
 * @param status  HTTP status code (e.g., 400, 500).
 * @param message Error description string. */
void
csilk_json_error(csilk_ctx_t* c, int status, const char* message)
{
    if (!c) {
        return;
    }

    c->response.status = status;
    csilk_set_header(c, "Content-Type", "application/json");

    csilk_response_body_release(c);

    char   stack_buf[256];
    size_t needed = strlen(message ? message : "") + 32;

    bool has_special = false;
    if (message) {
        for (const char* p = message; *p; p++) {
            if (*p == '"' || *p == '\\' || (unsigned char)*p < 0x20) {
                has_special = true;
                break;
            }
        }
    }

    if (!has_special && needed < sizeof(stack_buf)) {
        int n = snprintf(stack_buf,
                         sizeof(stack_buf),
                         "{\"error\":\"%s\"}",
                         message ? message : "Unknown error");
        if (n > 0 && (size_t)n < sizeof(stack_buf)) {
            if (c->arena) {
                c->response.body = csilk_arena_strndup(c->arena, stack_buf, (size_t)n);
                c->response.body_len = (size_t)n;
                c->response.body_ownership = CSILK_OWN_ARENA;
                return;
            }
        }
    }

    csilk_json_t* json = csilk_json_object();
    csilk_json_add_string(json, "error", message ? message : "Unknown error");
    char* body = csilk_json_serialize(json, NULL);
    csilk_json_free(json);

    if (body) {
        c->response.body = body;
        c->response.body_len = strlen(body);
        c->response.body_ownership = CSILK_OWN_HEAP;
    }
}

/**
 * @brief Serialize a struct into the response body via reflection metadata.
 *
 * Automatically infers the output type from the matched handler if type_name
 * is omitted. Returns HTTP 500 if reflection serialization fails.
 *
 * @param[in] c         Request context (must not be NULL).
 * @param[in] status    HTTP status code to set.
 * @param[in] type_name Registered struct name, or NULL to infer from handler.
 * @param[in] ptr       Pointer to the struct instance (must not be NULL).
 */
static void
csilk_json_marshal_response(csilk_ctx_t* c, int status, const char* type_name, const void* ptr)
{
    if (!c || !ptr) {
        return;
    }
    if (!type_name && c->current_handler) {
        type_name = c->current_handler->output_type;
    }
    if (!type_name) {
        return;
    }
    size_t body_len = 0;
    char*  json_str = csilk_json_marshal_arena(c->arena, type_name, ptr, &body_len);
    if (json_str) {
        c->response.status = status;
        csilk_set_header(c, "Content-Type", "application/json");
        csilk_response_body_release(c);
        c->response.body = json_str;
        c->response.body_len = body_len;
        c->response.body_ownership = (json_str && c->arena) ? CSILK_OWN_ARENA : CSILK_OWN_HEAP;
    }
}

/** @brief Send a JSON response from a registered struct via reflection. */
void
csilk_json_reflect(csilk_ctx_t* c, int status, const char* type_name, const void* ptr)
{
    csilk_json_marshal_response(c, status, type_name, ptr);
}

/* =========================================================================
 * RESTful API Response Envelopes & Pagination Implementation
 * ========================================================================= */

static int64_t
_csilk_parse_query_int_strict(const char* s, int64_t dflt)
{
    if (!s || *s == '\0') {
        return dflt;
    }
    errno = 0;
    char*     end = NULL;
    long long v = strtoll(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return dflt;
    }
    return (int64_t)v;
}

void
csilk_respond_ok(csilk_ctx_t* c, csilk_json_t* data)
{
    if (!c) {
        if (data) {
            csilk_json_free(data);
        }
        return;
    }

    csilk_json_t* root = csilk_json_object();
    csilk_json_add_int(root, "code", 0);
    csilk_json_add_string(root, "message", "ok");
    csilk_json_add_object(root, "data", data ? data : csilk_json_null());
    csilk_json(c, CSILK_STATUS_OK, root);
}

void
csilk_respond_ok_null(csilk_ctx_t* c)
{
    csilk_respond_ok(c, NULL);
}

/** @brief Send a success response with a caller-supplied business code (csilk#9c).
 *
 * Produces {"code": <biz_code>, "message": "ok", "data": <data>} with HTTP 200,
 * like csilk_respond_ok() but with a non-zero application code. Takes ownership
 * of the data JSON node (NULL -> "data": null).
 *
 * @param c        The request context.
 * @param biz_code Application-defined success code (e.g. 20000).
 * @param data     The payload JSON element (ownership transferred; may be NULL).
 */
void
csilk_respond_ok_ex(csilk_ctx_t* c, int biz_code, csilk_json_t* data)
{
    if (!c) {
        if (data) {
            csilk_json_free(data);
        }
        return;
    }

    csilk_json_t* root = csilk_json_object();
    csilk_json_add_int(root, "code", biz_code);
    csilk_json_add_string(root, "message", "ok");
    csilk_json_add_object(root, "data", data ? data : csilk_json_null());
    csilk_json(c, CSILK_STATUS_OK, root);
}

static const char*
_csilk_default_status_text(int status)
{
    switch (status) {
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 409:
        return "Conflict";
    case 422:
        return "Unprocessable Entity";
    case 429:
        return "Too Many Requests";
    case 500:
        return "Internal Server Error";
    case 502:
        return "Bad Gateway";
    case 503:
        return "Service Unavailable";
    case 504:
        return "Gateway Timeout";
    default:
        return "Error";
    }
}

static bool
_csilk_is_safe_json_string(const char* s)
{
    if (!s) {
        return true;
    }
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p < 0x20 || *p == '"' || *p == '\\') {
            return false;
        }
    }
    return true;
}

void
csilk_respond_fail(csilk_ctx_t* c, int http_status, int biz_code, const char* message)
{
    if (!c) {
        return;
    }

    int         code = (biz_code != 0) ? biz_code : http_status;
    const char* msg = (message && message[0]) ? message : _csilk_default_status_text(http_status);

    c->response.status = http_status;
    csilk_set_header(c, "Content-Type", "application/json");
    csilk_response_body_release(c);

    /* Fast path: small, safe ASCII/UTF-8 strings formatted directly onto stack */
    char   stack_buf[512];
    size_t msg_len = strlen(msg);
    if (msg_len < 384 && _csilk_is_safe_json_string(msg)) {
        int n =
            snprintf(stack_buf, sizeof(stack_buf), "{\"code\":%d,\"message\":\"%s\"}", code, msg);
        if (n > 0 && (size_t)n < sizeof(stack_buf)) {
            if (c->arena) {
                c->response.body = csilk_arena_strndup(c->arena, stack_buf, (size_t)n);
                c->response.body_len = (size_t)n;
                c->response.body_ownership = CSILK_OWN_ARENA;
                return;
            }
        }
    }

    /* Fallback: construct full JSON AST for escaping compliance */
    csilk_json_t* root = csilk_json_object();
    csilk_json_add_int(root, "code", code);
    csilk_json_add_string(root, "message", msg);
    char* body = csilk_json_serialize(root, NULL);
    csilk_json_free(root);

    if (body) {
        c->response.body = body;
        c->response.body_len = strlen(body);
        c->response.body_ownership = CSILK_OWN_HEAP;
    }
}

void
csilk_respond_bad_request(csilk_ctx_t* c, int biz_code, const char* msg)
{
    csilk_respond_fail(c, CSILK_STATUS_BAD_REQUEST, biz_code, msg);
}

void
csilk_respond_unauthorized(csilk_ctx_t* c, int biz_code, const char* msg)
{
    csilk_respond_fail(c, CSILK_STATUS_UNAUTHORIZED, biz_code, msg);
}

void
csilk_respond_forbidden(csilk_ctx_t* c, int biz_code, const char* msg)
{
    csilk_respond_fail(c, CSILK_STATUS_FORBIDDEN, biz_code, msg);
}

void
csilk_respond_not_found(csilk_ctx_t* c, int biz_code, const char* msg)
{
    csilk_respond_fail(c, CSILK_STATUS_NOT_FOUND, biz_code, msg);
}

void
csilk_respond_conflict(csilk_ctx_t* c, int biz_code, const char* msg)
{
    csilk_respond_fail(c, CSILK_STATUS_CONFLICT, biz_code, msg);
}

/* =========================================================================
 * JSON-RPC 2.0 Response Frames
 * =========================================================================
 * The RESTful envelope helpers above produce {code, message, data}.
 * JSON-RPC 2.0 (rpc.json) requires a different shape: {result, id} on
 * success and {error: {code, message, data}, id} on failure.  These two
 * helpers let a JSON-RPC endpoint emit a well-formed frame without the
 * caller hand-rolling the JSON (csilk#9d).
 *
 * Both helpers take ownership of the @p result / @p error_data / @p id
 * JSON values and free them after serialization (or on the OOM path).
 * Passing NULL for @p id emits the JSON-RPC "id omitted" form (the
 * "id" key is omitted entirely). */

void
csilk_respond_jsonrpc_result(csilk_ctx_t* c, csilk_json_t* result, csilk_json_t* id)
{
    if (!c) {
        if (result) {
            csilk_json_free(result);
        }
        if (id) {
            csilk_json_free(id);
        }
        return;
    }

    csilk_json_t* frame = csilk_json_object();
    csilk_json_add_object(frame, "result", result ? result : csilk_json_null());
    if (id) {
        csilk_json_add_object(frame, "id", id);
    }
    /* Note: result / id ownership is transferred to frame; frame frees them
     * when csilk_json(c, ...) serializes and frees frame. */
    csilk_json(c, CSILK_STATUS_OK, frame);
}

void
csilk_respond_jsonrpc_error(csilk_ctx_t*  c,
                            int           error_code,
                            const char*   error_message,
                            csilk_json_t* error_data,
                            csilk_json_t* id,
                            int           http_status)
{
    if (!c) {
        if (error_data) {
            csilk_json_free(error_data);
        }
        if (id) {
            csilk_json_free(id);
        }
        return;
    }

    /* Build the error object: {code, message, data?}.  data is optional
     * (the JSON-RPC 2.0 "error data" field) and omitted when NULL. */
    csilk_json_t* err_obj = csilk_json_object();
    csilk_json_add_int(err_obj, "code", error_code);
    csilk_json_add_string(err_obj, "message", error_message ? error_message : "internal error");
    if (error_data) {
        csilk_json_add_object(err_obj, "data", error_data);
    }

    csilk_json_t* frame = csilk_json_object();
    csilk_json_add_object(frame, "error", err_obj);
    if (id) {
        csilk_json_add_object(frame, "id", id);
    }

    csilk_json(c, http_status > 0 ? http_status : CSILK_STATUS_INTERNAL_SERVER_ERROR, frame);
}

void
csilk_parse_pagination(csilk_ctx_t* c,
                       int64_t*     out_page,
                       int64_t*     out_page_size,
                       int64_t      default_size,
                       int64_t      max_size)
{
    int64_t dflt_sz = (default_size > 0) ? default_size : 20;
    int64_t max_sz = (max_size > 0) ? max_size : 500;

    const char* q_page = c ? csilk_get_query(c, "page") : NULL;
    const char* q_size = c ? csilk_get_query(c, "page_size") : NULL;

    int64_t p = _csilk_parse_query_int_strict(q_page, 1);
    int64_t s = _csilk_parse_query_int_strict(q_size, dflt_sz);

    if (p < 1) {
        p = 1;
    }
    if (s < 1) {
        s = dflt_sz;
    }
    if (s > max_sz) {
        s = max_sz;
    }

    if (out_page) {
        *out_page = p;
    }
    if (out_page_size) {
        *out_page_size = s;
    }
}

void
csilk_respond_page_ex(csilk_ctx_t*  c,
                      const char*   array_key,
                      csilk_json_t* items,
                      int64_t       total,
                      int64_t       page,
                      int64_t       page_size)
{
    if (!c) {
        if (items) {
            csilk_json_free(items);
        }
        return;
    }

    const char*   key = (array_key && array_key[0]) ? array_key : "items";
    csilk_json_t* data = csilk_json_object();
    csilk_json_add_object(data, key, items ? items : csilk_json_array());
    csilk_json_add_int(data, "total", total);
    csilk_json_add_int(data, "page", page);
    csilk_json_add_int(data, "page_size", page_size);
    csilk_respond_ok(c, data);
}

void
csilk_respond_page(
    csilk_ctx_t* c, csilk_json_t* items, int64_t total, int64_t page, int64_t page_size)
{
    csilk_respond_page_ex(c, "items", items, total, page, page_size);
}
