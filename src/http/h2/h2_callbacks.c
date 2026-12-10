/**
 * @file h2_callbacks.c
 * @brief nghttp2 callback implementations for HTTP/2 session handling.
 *
 * Split from h2.c. Contains all static nghttp2 callback functions and
 * a registration helper that wires them into an nghttp2_session_callbacks.
 *
 * @copyright MIT License
 */

#include "csilk/core/platform.h"
#include <nghttp2/nghttp2.h>
#include "csilk/core/http/h2.h"
#include "csilk/csilk.h"
#include "internal/srv_impl.h"
#include "base/header_map.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Called by nghttp2 when a HEADERS frame is received and parsing begins. */
int
on_begin_headers_callback(nghttp2_session* session, const nghttp2_frame* frame, void* user_data)
{
    (void)session;
    (void)frame;
    (void)user_data;
    return 0;
}

static inline char*
h2_static_method(const uint8_t* val, size_t len)
{
    switch (len) {
    case 3:
        if (memcmp(val, "GET", 3) == 0) {
            return "GET";
        }
        if (memcmp(val, "PUT", 3) == 0) {
            return "PUT";
        }
        break;
    case 4:
        if (memcmp(val, "POST", 4) == 0) {
            return "POST";
        }
        if (memcmp(val, "HEAD", 4) == 0) {
            return "HEAD";
        }
        break;
    case 5:
        if (memcmp(val, "PATCH", 5) == 0) {
            return "PATCH";
        }
        break;
    case 6:
        if (memcmp(val, "DELETE", 6) == 0) {
            return "DELETE";
        }
        break;
    case 7:
        if (memcmp(val, "OPTIONS", 7) == 0) {
            return "OPTIONS";
        }
        break;
    default:
        break;
    }
    return NULL;
}

/** @brief Called by nghttp2 for each header name/value pair in a HEADERS frame. */
int
on_header_callback(nghttp2_session*     session,
                   const nghttp2_frame* frame,
                   const uint8_t*       name,
                   size_t               namelen,
                   const uint8_t*       value,
                   size_t               valuelen,
                   uint8_t              flags,
                   void*                user_data)
{
    (void)session;
    (void)flags;
    csilk_client_t* client = (csilk_client_t*)user_data;
    if (frame->hd.type != NGHTTP2_HEADERS) {
        return 0;
    }

    csilk_ctx_t* c = csilk_h2_get_or_create_stream(client, frame->hd.stream_id);
    if (!c) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }

    /* Enforce the same header limits as HTTP/1.1: cumulative size and count.
     * Returning CALLBACK_FAILURE makes nghttp2 close the misbehaving session. */
    if (frame->headers.cat == NGHTTP2_HCAT_REQUEST || frame->headers.cat == NGHTTP2_HCAT_HEADERS) {
        size_t max_header = _csilk_server_get_max_header_size(client->server);
        size_t max_count = _csilk_server_get_max_headers_count(client->server);
        if (c->h2_header_bytes > max_header || namelen > max_header - c->h2_header_bytes ||
            valuelen > max_header - c->h2_header_bytes - namelen) {
            CSILK_LOG_W("HTTP/2 header size limit exceeded on stream %d", (int)frame->hd.stream_id);
            c->request_cancelled = 1;
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        c->h2_header_bytes += namelen + valuelen;
        c->h2_header_count++;
        if (max_count > 0 && (size_t)c->h2_header_count > max_count) {
            CSILK_LOG_W("HTTP/2 header count limit exceeded on stream %d",
                        (int)frame->hd.stream_id);
            c->request_cancelled = 1;
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
    }

    /* Distinguish initial request headers from trailing headers (trailers) */
    if (frame->headers.cat == NGHTTP2_HCAT_REQUEST) {
        c->headers_received = 1;
        if (namelen > 0 && name[0] == ':') {
            if (namelen == 7 && memcmp(name, ":method", 7) == 0) {
                char* static_m = h2_static_method(value, valuelen);
                c->request.method =
                    static_m ? static_m
                             : csilk_arena_strndup(c->arena, (const char*)value, valuelen);
            } else if (namelen == 5 && memcmp(name, ":path", 5) == 0) {
                if (c->request.path &&
                    (!c->arena || !csilk_arena_contains(c->arena, c->request.path))) {
                    free(c->request.path);
                    c->request.path = NULL;
                }
                const char* raw_path = (const char*)value;
                const char* qmark = valuelen > 0 ? memchr(raw_path, '?', valuelen) : NULL;
                if (__builtin_expect(!qmark, 1)) {
                    char* path = csilk_arena_alloc(c->arena, valuelen * 3 + 1);
                    if (path) {
                        if (valuelen > 0) {
                            memcpy(path, raw_path, valuelen);
                        }
                        path[valuelen] = '\0';
                        csilk_url_decode(path, valuelen * 3 + 1);
                        c->request.path = path;
                    }
                } else {
                    size_t path_len = (size_t)(qmark - raw_path);
                    char*  path = csilk_arena_alloc(c->arena, path_len * 3 + 1);
                    if (path) {
                        if (path_len > 0) {
                            memcpy(path, raw_path, path_len);
                        }
                        path[path_len] = '\0';
                        csilk_url_decode(path, path_len * 3 + 1);
                        c->request.path = path;
                    }
                    size_t query_len = valuelen - path_len - 1;
                    char*  query = csilk_arena_alloc(c->arena, query_len * 3 + 1);
                    if (query) {
                        if (query_len > 0) {
                            memcpy(query, qmark + 1, query_len);
                        }
                        query[query_len] = '\0';
                        csilk_parse_query(c, query);
                    }
                }
            } else if (namelen == 10 && memcmp(name, ":authority", 10) == 0) {
                csilk_str_view_t host_k = {.data = "Host", .len = 4};
                csilk_str_view_t host_v = {.data = (const char*)value, .len = valuelen};
                map_set_view(c->arena, &c->request.headers, &host_k, &host_v);
            } else if (namelen == 7 && memcmp(name, ":scheme", 7) == 0) {
                /* Scheme recognized */
            }
        } else {
            csilk_str_view_t h_k = {.data = (const char*)name, .len = namelen};
            csilk_str_view_t h_v = {.data = (const char*)value, .len = valuelen};
            map_set_view(c->arena, &c->request.headers, &h_k, &h_v);
        }
    } else if (frame->headers.cat == NGHTTP2_HCAT_HEADERS) {
        /* Trailing headers (trailers) — pseudo-headers are forbidden in trailers */
        if (namelen > 0 && name[0] != ':') {
            csilk_str_view_t h_k = {.data = (const char*)name, .len = namelen};
            csilk_str_view_t h_v = {.data = (const char*)value, .len = valuelen};
            map_set_view(c->arena, &c->request.headers, &h_k, &h_v);
        }
    }

    return 0;
}

/** @brief Called by nghttp2 after a complete frame has been received. */
int
on_frame_recv_callback(nghttp2_session* session, const nghttp2_frame* frame, void* user_data)
{
    (void)session;
    csilk_client_t* client = (csilk_client_t*)user_data;
    if (!client) {
        return 0;
    }

    /* Attach streaming body route on initial HEADERS frame completion. */
    if (frame->hd.type == NGHTTP2_HEADERS && frame->headers.cat == NGHTTP2_HCAT_REQUEST &&
        _csilk_body_stream_has_routes(client->server)) {
        csilk_ctx_t* c_hdr = csilk_h2_get_stream(client, frame->hd.stream_id);
        if (c_hdr && !c_hdr->request_cancelled && !c_hdr->stream_closed) {
            _csilk_body_stream_try_attach(client->server, c_hdr);
        }
    }

    /* Check if frame has END_STREAM flag */
    if ((frame->hd.type == NGHTTP2_HEADERS || frame->hd.type == NGHTTP2_DATA) &&
        (frame->hd.flags & NGHTTP2_FLAG_END_STREAM)) {
        csilk_ctx_t* c = csilk_h2_get_stream(client, frame->hd.stream_id);
        if (c) {
            c->end_stream_received = 1;
            if (c->body_stream_active && !c->body_stream_finalized && !c->request_cancelled &&
                !c->stream_closed) {
                if (_csilk_body_stream_feed(c, (const uint8_t*)"", 0, 1) != 0) {
                    c->request_cancelled = 1;
                    return NGHTTP2_ERR_CALLBACK_FAILURE;
                }
            }
            /* Exactly-once application dispatch guard */
            if (!c->request_dispatched && !c->request_cancelled && !c->stream_closed) {
                c->request_dispatched = 1;
                if (!c->request.method) {
                    c->request.method = csilk_arena_strdup(c->arena, "GET");
                }
                if (!c->request.path) {
                    c->request.path = csilk_arena_strdup(c->arena, "/");
                }
                _csilk_dispatch_request(c);
            }
        }
    }

    return 0;
}

/** @brief Called by nghttp2 for each chunk of DATA frame payload. */
int
on_data_chunk_recv_callback(nghttp2_session* session,
                            uint8_t          flags,
                            int32_t          stream_id,
                            const uint8_t*   data,
                            size_t           len,
                            void*            user_data)
{
    (void)session;
    (void)flags;
    csilk_client_t* client = (csilk_client_t*)user_data;
    csilk_ctx_t*    c = csilk_h2_get_stream(client, stream_id);
    if (!c || c->stream_closed || c->request_cancelled) {
        return 0;
    }

    if (c->body_stream_active) {
        if (_csilk_body_stream_feed(c, data, len, 0) != 0) {
            c->request_cancelled = 1;
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        return 0;
    }

    if (c->request.body_len + len > _csilk_server_get_max_body_size(client->server)) {
        /* Body exceeds max_body_size: cancel this stream so nghttp2 closes it
         * (on_stream_close cleans up the partially-copied body) instead of
         * the session dying silently. submit_reset is gated off because the
         * nghttp2 version pinned in CI may predate it. */
        c->request_cancelled = 1;
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }

    /* req_size cannot overflow: L147 already rejects frames whose cumulative
     * body_len exceeds max_body_size (a configured, far-smaller-than-SIZE_MAX
     * bound), so body_len + len + 1 stays well below SIZE_MAX. */
    size_t req_size = c->request.body_len + len + 1;
    if (c->request.body && c->request.body_capacity >= req_size) {
        memcpy(c->request.body + c->request.body_len, data, len);
        c->request.body_len += len;
        c->request.body[c->request.body_len] = '\0';
    } else {
        size_t cap = 0;
        char*  new_body = (char*)csilk_body_realloc(
            c->request.body, c->request.body_len, c->request.body_capacity, req_size, &cap);
        if (!new_body) {
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        memcpy(new_body + c->request.body_len, data, len);
        c->request.body_len += len;
        new_body[c->request.body_len] = '\0';
        c->request.body = new_body;
        c->request.body_capacity = cap;
        c->request.body_ownership = CSILK_OWN_POOL;
    }

    return 0;
}

/** @brief Called by nghttp2 when a stream is closed. */
int
on_stream_close_callback(nghttp2_session* session,
                         int32_t          stream_id,
                         uint32_t         error_code,
                         void*            user_data)
{
    (void)session;
    (void)error_code;
    csilk_client_t* client = (csilk_client_t*)user_data;
    if (client) {
        csilk_ctx_t* c = csilk_h2_get_stream(client, stream_id);
        if (c) {
            c->request_cancelled = 1;
            c->stream_closed = 1;
        }
        csilk_h2_remove_stream(client, stream_id);
    }
    return 0;
}

/** @brief Response body streaming callback for HTTP/2. */
ssize_t
body_read_callback(nghttp2_session*     session,
                   int32_t              stream_id,
                   uint8_t*             buf,
                   size_t               length,
                   uint32_t*            data_flags,
                   nghttp2_data_source* source,
                   void*                user_data)
{
    (void)user_data;
    csilk_ctx_t* c = (csilk_ctx_t*)source->ptr;

    ssize_t ext_ret = 0;
    if (_csilk_h2_body_read_ext(session, stream_id, c, buf, length, data_flags, &ext_ret)) {
        return ext_ret;
    }

    size_t      body_len = c->response.body_len;
    const char* body = (const char*)c->response.body;

    if (!body) {
        *data_flags |= NGHTTP2_DATA_FLAG_EOF;
        return 0;
    }

    size_t offset = c->h2_body_offset;
    size_t remaining = body_len - offset;
    size_t to_copy = remaining < length ? remaining : length;

    memcpy(buf, body + offset, to_copy);
    offset += to_copy;
    c->h2_body_offset = offset;

    if (offset >= body_len) {
        *data_flags |= NGHTTP2_DATA_FLAG_EOF;
    }

    return (ssize_t)to_copy;
}

/** @brief nghttp2 send callback for writing serialized frames to the client. */
ssize_t
send_callback(
    nghttp2_session* session, const uint8_t* data, size_t length, int flags, void* user_data)
{
    (void)session;
    (void)flags;
    csilk_client_t* client = (csilk_client_t*)user_data;
    _csilk_client_write(client, data, length);
    return (ssize_t)length;
}

/**
 * @brief Register csilk's internal nghttp2 callbacks on a callbacks object.
 * @param[in] callbacks nghttp2 callbacks struct to populate (created by caller).
 * @note Installs send, frame-recv, data-chunk-recv, stream-close, header, and
 *       begin-headers callbacks used by the HTTP/2 server session.
 */
CSILK_INTERNAL void
_csilk_h2_register_callbacks(nghttp2_session_callbacks* callbacks)
{
    nghttp2_session_callbacks_set_send_callback(callbacks, send_callback);
    nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, on_frame_recv_callback);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks,
                                                              on_data_chunk_recv_callback);
    nghttp2_session_callbacks_set_on_stream_close_callback(callbacks, on_stream_close_callback);
    nghttp2_session_callbacks_set_on_header_callback(callbacks, on_header_callback);
    nghttp2_session_callbacks_set_on_begin_headers_callback(callbacks, on_begin_headers_callback);
}
