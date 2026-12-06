#pragma once
/**
 * @file response.h
 * @brief HTTP response functions for the csilk framework.
 *
 * Provides functions to write status codes, body content, headers,
 * cookies, JSON, redirects, file responses, and streaming responses.
 *
 * @version 1.6.0
 * @copyright MIT License
 */

#include "csilk/core/types.h"

/**
 * @brief Set the HTTP response status code.
 *
 * @param c      The request context.
 * @param status The HTTP status code (e.g., 200, 404, 500).
 */
void csilk_status(csilk_ctx_t* c, int status);

/**
 * @brief Set a plain-text response body and status code.
 *
 * The @p msg string is copied into the request arena so the caller's
 * buffer can be reused immediately.  Equivalent to calling csilk_status
 * then setting the response body.
 *
 * @param c      The request context.
 * @param status The HTTP status code.
 * @param msg    The plain-text body string (NUL-terminated).
 */
void csilk_string(csilk_ctx_t* c, int status, const char* msg);

/**
 * @brief Set (or overwrite) a response header.
 *
 * If the header already exists its value is replaced.  Key and value are
 * copied into the request arena.
 *
 * @param c     The request context.
 * @param key   The header field name.
 * @param value The header field value.
 */
void csilk_set_header(csilk_ctx_t* c, const char* key, const char* value);

/**
 * @brief Append a response header, preserving any existing value(s).
 *
 * Unlike csilk_set_header, this adds another entry rather than replacing
 * the existing one.  Useful for headers like Set-Cookie that may appear
 * multiple times.
 *
 * @param c     The request context.
 * @param key   The header field name.
 * @param value The header field value to append.
 */
void csilk_add_header(csilk_ctx_t* c, const char* key, const char* value);

/**
 * @brief Set a cookie in the Set-Cookie response header.
 *
 * Appends a Set-Cookie header (using csilk_add_header so multiple cookies
 * are preserved).
 *
 * @param c         The request context.
 * @param name      Cookie name (not URL-encoded — the caller must encode if
 * needed).
 * @param value     Cookie value (not URL-encoded).
 * @param max_age   Lifetime in seconds: >0 = max age, 0 = session cookie, -1 =
 * immediate expiry (delete).
 * @param path      Cookie path scope, or NULL for "/".
 * @param domain    Cookie domain scope, or NULL for current host.
 * @param secure    Non-zero adds the Secure flag (HTTPS only).
 * @param http_only Non-zero adds the HttpOnly flag (not accessible to JS).
 */
void csilk_set_cookie(csilk_ctx_t* c,
                      const char*  name,
                      const char*  value,
                      int          max_age,
                      const char*  path,
                      const char*  domain,
                      int          secure,
                      int          http_only);

/**
 * @brief Set a cookie with full attribute control including SameSite.
 *
 * @param c         The request context.
 * @param name      Cookie name.
 * @param value     Cookie value.
 * @param max_age   Lifetime in seconds (0 = session, -1 = delete).
 * @param path      Cookie path scope, or NULL for "/".
 * @param domain    Cookie domain scope, or NULL for omit.
 * @param secure    Non-zero adds the Secure flag.
 * @param http_only Non-zero adds the HttpOnly flag.
 * @param same_site SameSite policy ("Strict", "Lax", "None", or NULL to omit).
 */
void csilk_set_cookie_ex(csilk_ctx_t* c,
                         const char*  name,
                         const char*  value,
                         int          max_age,
                         const char*  path,
                         const char*  domain,
                         int          secure,
                         int          http_only,
                         const char*  same_site);

/**
 * @brief Send a JSON response (takes ownership of the cJSON object).
 *
 * Serializes @p json to a string, sets the Content-Type header to
 * application/json, and sends the response.  The cJSON object is freed
 * by this function — the caller must not use it afterward.
 *
 * @param c      The request context.
 * @param status HTTP status code.
 * @param json   cJSON object to serialise and send.  Ownership is transferred
 *               to the framework (cJSON_Delete is called internally).
 */
void csilk_json(csilk_ctx_t* c, int status, csilk_json_t* json);

/**
 * @brief Send a raw JSON string response without AST building or heap allocation.
 *
 * @param c        The request context.
 * @param status   HTTP status code.
 * @param json_str Static or unmanaged JSON string.
 */
void csilk_json_string(csilk_ctx_t* c, int status, const char* json_str);

/**
 * @brief Send a JSON-formatted error response.
 *
 * Produces {"error": "<message>"} with the given status code.
 * The message is copied into the request arena.
 *
 * @param c       The request context.
 * @param status  HTTP status code (e.g., 400, 500).
 * @param message Human-readable error description.
 */
void csilk_json_error(csilk_ctx_t* c, int status, const char* message);

/**
 * @brief Serialise a reflected struct as a JSON response.
 *
 * Marshals the struct via csilk_json_marshal and sends the result as a JSON
 * response.  The struct must have been registered with the reflection system.
 *
 * @param c         The request context.
 * @param status    HTTP status code.
 * @param type_name Registered type name string.
 * @param ptr       Pointer to the struct instance to serialise.
 * @deprecated SOVERSION 5 — reflection is slated to move out of T1 Web Core
 *             into T2 alongside csilk_openapi (see docs/dev/gates.md).
 */
void csilk_json_reflect(csilk_ctx_t* c, int status, const char* type_name, const void* ptr);

/** @brief Convenience macro for sending a reflected struct as JSON response.
 *  Wraps csilk_json_reflect, automatically stringifying the type name.
 *  @param c The request context.
 *  @param status HTTP status code.
 *  @param type The struct type (used with #type to get the name).
 *  @param ptr Pointer to the struct instance. */
#define csilk_json_t(c, status, type, ptr) csilk_json_reflect(c, status, #type, ptr)

/**
 * @brief Send an HTTP redirect response with a custom status code.
 *
 * Sets the Location header and the response body to a minimal HTML
 * redirect page.  The handler chain is aborted after this call.
 *
 * @param c        The request context.
 * @param status   HTTP redirect status (e.g., 301 Moved Permanently,
 *                 302 Found, 307 Temporary Redirect).
 * @param location The destination URL.  Must not be NULL.
 */
void csilk_redirect(csilk_ctx_t* c, int status, const char* location);

/**
 * @brief Send a simple 302 Found redirect.
 *
 * Convenience wrapper around csilk_redirect with status 302.
 *
 * @param c   The request context.
 * @param url The destination URL.
 */
void csilk_redirect_simple(csilk_ctx_t* c, const char* url);

/**
 * @brief Serve a specific file from the local filesystem.
 *
 * Like csilk_static, this function offloads file I/O to a worker thread and
 * uses zero-copy transmission (sendfile).
 *
 * @param c          The request context.
 * @param file_path  Absolute or relative path to the file.
 */
void csilk_file(csilk_ctx_t* c, const char* file_path);

/* --- Streaming Response (Chunked Transfer Encoding & Backpressure) --- */

#define CSILK_WRITE_HWM_DEFAULT (64 * 1024)
#define CSILK_WRITE_LWM_DEFAULT (16 * 1024)
#define CSILK_WRITE_MAX_BUFFER_DEFAULT (4 * 1024 * 1024)

/**
 * @brief Write a chunk to the response stream (chunked transfer encoding) with backpressure.
 *
 * The first call sends the HTTP response headers with
 * Transfer-Encoding: chunked.  Subsequent calls append chunked frames.
 * The handler MUST set async mode (csilk_ctx_set_async(c, 1)) before calling
 * this and MUST NOT use csilk_string, csilk_json, etc.
 *
 * @param c    The request context.
 * @param data Raw data for the chunk.
 * @param len  Byte length of @p data.
 * @return 1 if written and write queue is healthy (writable),
 *         0 if backpressure was triggered (queue >= high water mark; caller should pause),
 *        -1 on error or if max write buffer exceeded.
 */
int csilk_response_write(csilk_ctx_t* c, const uint8_t* data, size_t len);

/**
 * @brief Finalise a chunked streaming response.
 *
 * Sends the terminal (zero-length) chunk and any trailers.  The connection
 * is then kept alive or closed according to the HTTP keep-alive header.
 *
 * @param c  The request context.
 */
void csilk_response_end(csilk_ctx_t* c);

/**
 * @brief Query current pending outbound bytes queued for this connection.
 *
 * @param c The request context.
 * @return Number of queued bytes waiting to be transmitted.
 */
size_t csilk_response_get_write_queue_size(csilk_ctx_t* c);

/**
 * @brief Check if the connection is currently writable (below high water mark).
 *
 * @param c The request context.
 * @return 1 if writable, 0 if paused / backpressure active.
 */
int csilk_response_is_writable(csilk_ctx_t* c);

/**
 * @brief Configure backpressure watermarks for this connection.
 *
 * @param c               The request context.
 * @param high_water_mark High water mark in bytes (0 to disable pause threshold).
 * @param low_water_mark  Low water mark in bytes (threshold to resume/trigger on_drain).
 * @param max_buffer_size Hard buffer limit in bytes (0 to disable hard limit).
 */
void csilk_response_set_watermarks(csilk_ctx_t* c,
                                   size_t       high_water_mark,
                                   size_t       low_water_mark,
                                   size_t       max_buffer_size);

/**
 * @brief Register a drain callback to be invoked when the outbound queue drains below low water mark.
 *
 * @param c         The request context.
 * @param on_drain  Drain callback function pointer.
 * @param user_data User data passed to @p on_drain.
 */
void csilk_response_on_drain(csilk_ctx_t* c,
                             void (*on_drain)(csilk_ctx_t* c, void* user_data),
                             void* user_data);

/**
 * @brief Signal the server to push a resource via HTTP/2 server push.
 *
 * Sends a PUSH_PROMISE frame to the client and dispatches the pushed
 * resource's request through the router. The pushed response is sent
 * automatically on the promised stream. Must be called from within an
 * HTTP/2 request handler; on HTTP/1.1 connections this is a no-op.
 *
 * @param c      The current request context.
 * @param method The HTTP method for the pushed resource (typically "GET").
 * @param path   The path of the pushed resource (e.g., "/style.css").
 * @return The promised stream ID on success, or < 0 on error.
 */
int32_t csilk_push_promise(csilk_ctx_t* c, const char* method, const char* path);

/* =========================================================================
 * RESTful API Response Envelopes & Pagination Helpers
 * ========================================================================= */

/**
 * @brief Send a standard success response (HTTP 200, code: 0).
 *
 * Produces {"code": 0, "message": "ok", "data": <data>}.
 * Takes ownership of the data JSON node. If data is NULL, sets "data": null.
 *
 * @param c    The request context (must not be NULL).
 * @param data The payload JSON element (ownership transferred to framework).
 */
void csilk_respond_ok(csilk_ctx_t* c, csilk_json_t* data);

/**
 * @brief Send an empty success response (HTTP 200, code: 0, data: null).
 *
 * @param c The request context.
 */
void csilk_respond_ok_null(csilk_ctx_t* c);

/**
 * @brief Send a success response with a caller-supplied business code (csilk#9c).
 *
 * Produces {"code": <biz_code>, "message": "ok", "data": <data>} with HTTP 200.
 * Takes ownership of the data JSON node; if data is NULL, sets "data": null.
 *
 * @param c        The request context (must not be NULL).
 * @param biz_code Application-defined success code.
 * @param data     The payload JSON element (ownership transferred to framework).
 */
void csilk_respond_ok_ex(csilk_ctx_t* c, int biz_code, csilk_json_t* data);

/**
 * @brief Send a structured business error response.
 *
 * Produces {"code": <biz_code>, "message": "<message>"}.
 *
 * @param c           The request context.
 * @param http_status HTTP status code (e.g., 400, 401, 404, 500).
 * @param biz_code    Application-defined error code (if 0, falls back to http_status).
 * @param message     Human-readable error description (if NULL, uses default status text).
 */
void csilk_respond_fail(csilk_ctx_t* c, int http_status, int biz_code, const char* message);

/* Semantic error helpers (uses default biz_code if biz_code == 0) */
void csilk_respond_bad_request(csilk_ctx_t* c, int biz_code, const char* msg);  /* 400 */
void csilk_respond_unauthorized(csilk_ctx_t* c, int biz_code, const char* msg); /* 401 */
void csilk_respond_forbidden(csilk_ctx_t* c, int biz_code, const char* msg);    /* 403 */
void csilk_respond_not_found(csilk_ctx_t* c, int biz_code, const char* msg);    /* 404 */
void csilk_respond_conflict(csilk_ctx_t* c, int biz_code, const char* msg);     /* 409 */

/* ---------------------------------------------------------------------------
 * JSON-RPC 2.0 response frames (csilk#9d)
 * ---------------------------------------------------------------------------
 * The RESTful helpers above produce {code, message, data}.  JSON-RPC 2.0
 * requires a different shape: {result, id} on success and
 * {error: {code, message, data}, id} on failure.  These two helpers let
 * a JSON-RPC endpoint emit a well-formed frame without hand-rolling the
 * JSON.
 *
 * Both take ownership of the @p result / @p error_data / @p id JSON values
 * and free them after serialization (or on the null-context path).  Passing
 * NULL for @p id emits the JSON-RPC "id omitted" form. */

/** @brief Send a JSON-RPC 2.0 success frame: {"result": <result>, "id": <id>}.
 * @deprecated SOVERSION 5 — JSON-RPC is a protocol-domain concern, not generic
 * HTTP. Prefer the `csilk_mcp_jsonrpc_*` helpers in contrib/mcp (or build the
 * frame with `csilk_json_*` + `csilk_respond_ok`). Removed at the next major
 * release; see the SOVERSION 5 removal list in docs/dev/gates.md. */
void csilk_respond_jsonrpc_result(csilk_ctx_t* c, csilk_json_t* result, csilk_json_t* id);

/** @brief Send a JSON-RPC 2.0 error frame: {"error": {"code", "message", "data"?}, "id"?}.
 *
 * @param c           The request context.
 * @param error_code  JSON-RPC error code (e.g. -32601 for Method not found).
 * @param error_message Human-readable error description.
 * @param error_data  Optional JSON data associated with the error (may be NULL).
 * @param id          The request id to echo back (may be NULL for notifications).
 * @param http_status HTTP status to send (0 → default 500).
 * @deprecated SOVERSION 5 — see csilk_respond_jsonrpc_result for the
 * replacement path. */
void csilk_respond_jsonrpc_error(csilk_ctx_t*  c,
                                 int           error_code,
                                 const char*   error_message,
                                 csilk_json_t* error_data,
                                 csilk_json_t* id,
                                 int           http_status);

/**
 * @brief Strictly parse pagination parameters from query string (page, page_size).
 *
 * Safely parses with strtoll. Clamps page >= 1 (default 1).
 * Clamps page_size in [1, max_size] (default default_size).
 *
 * @param c             The request context.
 * @param out_page      Pointer to output page number.
 * @param out_page_size Pointer to output page size.
 * @param default_size  Default page size if absent/invalid (<=0 defaults to 20).
 * @param max_size      Maximum allowed page size (<=0 defaults to 500).
 */
void csilk_parse_pagination(csilk_ctx_t* c,
                            int64_t*     out_page,
                            int64_t*     out_page_size,
                            int64_t      default_size,
                            int64_t      max_size);

/**
 * @brief Send a standard paginated response with "items" as the array key.
 *
 * Produces {"code": 0, "message": "ok", "data": {"items": [...], "total": N, "page": P, "page_size": S}}.
 * Takes ownership of items JSON array.
 *
 * @param c         The request context.
 * @param items     JSON array of records (ownership transferred; if NULL, uses []).
 * @param total     Total count of matching records.
 * @param page      Current page index (1-based).
 * @param page_size Page size.
 */
void csilk_respond_page(
    csilk_ctx_t* c, csilk_json_t* items, int64_t total, int64_t page, int64_t page_size);

/**
 * @brief Send a paginated response with a custom array key (e.g. "list").
 *
 * @param c         The request context.
 * @param array_key The JSON key for the items array (defaults to "items" if NULL/empty).
 * @param items     JSON array of records (ownership transferred).
 * @param total     Total record count.
 * @param page      Current page.
 * @param page_size Page size.
 */
void csilk_respond_page_ex(csilk_ctx_t*  c,
                           const char*   array_key,
                           csilk_json_t* items,
                           int64_t       total,
                           int64_t       page,
                           int64_t       page_size);
