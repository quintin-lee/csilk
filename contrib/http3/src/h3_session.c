/**
 * @file h3_session.c
 * @brief HTTP/3 per-connection session: stream management, flow control, and
 *        nghttp3 QPACK header compression integration.
 *
 * A csilk_h3_session_t wraps a single QUIC connection and its nghttp3_conn,
 * managing up to 128 concurrent HTTP/3 streams. Each stream maps to a
 * csilk_ctx_t for the router/middleware pipeline, just like HTTP/1.1 and
 * HTTP/2 connections.
 *
 * The nghttp3 callback model is header-by-header: begin_headers →
 * recv_header (×N) → end_headers, then recv_data for body chunks.
 *
 * @copyright MIT License
 */

#include "csilk/core/h3_spi.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/csilk.h"
#include "csilk/protocols/h3.h"
#include "http3_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "h3_compat.h"

static const csilk_h3_transport_spi_t*
_h3_session_spi(void)
{
    return (const csilk_h3_transport_spi_t*)csilk_plugin_get_capability(CSILK_CAP_H3_TRANSPORT_SPI);
}

#ifdef CSILK_HAS_NGTCP2

struct csilk_h3_stream_s*
_h3_get_stream(struct csilk_h3_conn_s* c, int64_t stream_id)
{
    if (!c) {
        return NULL;
    }
    for (int i = 0; i < c->stream_count; i++) {
        if (c->streams[i].state != 0 && c->streams[i].stream_id == (uint64_t)stream_id) {
            return &c->streams[i];
        }
    }
    return NULL;
}

struct csilk_h3_stream_s*
_h3_get_or_create_stream(struct csilk_h3_conn_s* c, int64_t stream_id)
{
    if (!c) {
        return NULL;
    }
    struct csilk_h3_stream_s* s = _h3_get_stream(c, stream_id);
    if (s) {
        return s;
    }
    for (int i = 0; i < CSILK_H3_MAX_STREAMS; i++) {
        if (c->streams[i].state == 0) {
            c->streams[i].stream_id = (uint64_t)stream_id;
            c->streams[i].state = 1;
            c->streams[i].ctx = NULL;
            if (i >= c->stream_count) {
                c->stream_count = i + 1;
            }
            return &c->streams[i];
        }
    }
    return NULL;
}

void
_h3_remove_stream(struct csilk_h3_conn_s* c, int64_t stream_id)
{
    if (!c) {
        return;
    }
    for (int i = 0; i < c->stream_count; i++) {
        if (c->streams[i].state != 0 && c->streams[i].stream_id == (uint64_t)stream_id) {
            c->streams[i].state = 0;
            c->streams[i].ctx = NULL;
            break;
        }
    }
}

static int
_h3_stream_close_cb(nghttp3_conn* conn,
                    int64_t       stream_id,
                    uint64_t      app_error_code,
                    void*         conn_user_data,
                    void*         stream_user_data)
{
    (void)conn;
    (void)app_error_code;
    struct csilk_h3_conn_s* h3c = (struct csilk_h3_conn_s*)conn_user_data;
    if (h3c) {
        _h3_remove_stream(h3c, stream_id);
    }
    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
    if (sd) {
        csilk_h3_stream_data_free(sd);
        nghttp3_conn_set_stream_user_data(conn, stream_id, NULL);
    }
    return 0;
}

static int
_h3_recv_data_cb(nghttp3_conn*  conn,
                 int64_t        stream_id,
                 const uint8_t* data,
                 size_t         datalen,
                 void*          conn_user_data,
                 void*          stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)conn_user_data;

    if (data && datalen > 0) {
        csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
        if (sd) {
            /* Bound memory usage per stream to max 10MB */
            enum { CSILK_H3_MAX_BODY_BYTES = 10 * 1024 * 1024 };
            if (datalen <= CSILK_H3_MAX_BODY_BYTES &&
                (size_t)sd->body_len <= CSILK_H3_MAX_BODY_BYTES - datalen) {
                char* new_buf = realloc(sd->body_buf, (size_t)sd->body_len + datalen + 1);
                if (new_buf) {
                    sd->body_buf = new_buf;
                    memcpy(sd->body_buf + sd->body_len, data, datalen);
                    sd->body_len += (uint32_t)datalen;
                    sd->body_buf[sd->body_len] = '\0';
                }
            }
        }
    }
    return 0;
}

static int
_h3_begin_headers_cb(nghttp3_conn* conn,
                     int64_t       stream_id,
                     void*         conn_user_data,
                     void*         stream_user_data)
{
    struct csilk_h3_conn_s* h3c = (struct csilk_h3_conn_s*)conn_user_data;
    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
    if (!sd) {
        sd = csilk_h3_stream_data_new((uint64_t)stream_id);
        if (!sd) {
            return NGHTTP3_ERR_CALLBACK_FAILURE;
        }
        sd->h3_conn = h3c;
        if (h3c) {
            struct csilk_h3_stream_s*       s = _h3_get_or_create_stream(h3c, stream_id);
            const csilk_h3_transport_spi_t* spi = _h3_session_spi();
            if (h3c->client && spi && spi->stream_ctx_new) {
                csilk_ctx_t* ctx = spi->stream_ctx_new(h3c->client, (int32_t)stream_id);
                if (ctx) {
                    sd->stream_ctx = ctx;
                    sd->stream_ctx_owned = 1;
                    if (s) {
                        s->ctx = ctx;
                    }
                }
            }
        }
        nghttp3_conn_set_stream_user_data(conn, stream_id, sd);
    } else {
        sd->num_headers = 0;
        sd->headers_complete = 0;
        sd->dispatched = 0;
        if (h3c) {
            sd->h3_conn = h3c;
        }
    }
    return 0;
}

static int
_h3_recv_header_cb(nghttp3_conn*  conn,
                   int64_t        stream_id,
                   int32_t        token,
                   nghttp3_rcbuf* name,
                   nghttp3_rcbuf* value,
                   uint8_t        flags,
                   void*          conn_user_data,
                   void*          stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)flags;
    (void)conn_user_data;

    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
    if (!sd || !name || !value) {
        return 0;
    }

    const uint8_t* nbase = nghttp3_rcbuf_get_buf(name).base;
    const uint8_t* vbase = nghttp3_rcbuf_get_buf(value).base;
    size_t         nlen = nghttp3_rcbuf_get_buf(name).len;
    size_t         vlen = nghttp3_rcbuf_get_buf(value).len;

    /* Handle pseudo-headers */
    if (nlen == 7 && memcmp(nbase, ":method", 7) == 0) {
        if (vlen >= sizeof(sd->method)) {
            vlen = sizeof(sd->method) - 1;
        }
        memcpy(sd->method, vbase, vlen);
        sd->method[vlen] = '\0';
    } else if (nlen == 5 && memcmp(nbase, ":path", 5) == 0) {
        if (vlen >= sizeof(sd->path)) {
            vlen = sizeof(sd->path) - 1;
        }
        memcpy(sd->path, vbase, vlen);
        sd->path[vlen] = '\0';
    }

    /* Store in header arrays (bounded allocation) */
    if (sd->num_headers < 64) {
        if (!sd->header_names) {
            char** names = calloc(64, sizeof(char*));
            char** values = calloc(64, sizeof(char*));
            if (!names || !values) {
                free(names);
                free(values);
                return 0;
            }
            sd->header_names = names;
            sd->header_values = values;
        }
        char* hname = malloc(nlen + 1);
        char* hval = malloc(vlen + 1);
        if (hname && hval) {
            memcpy(hname, nbase, nlen);
            hname[nlen] = '\0';
            memcpy(hval, vbase, vlen);
            hval[vlen] = '\0';
            sd->header_names[sd->num_headers] = hname;
            sd->header_values[sd->num_headers] = hval;
            sd->num_headers++;
        } else {
            free(hname);
            free(hval);
        }
    }
    (void)token;
    return 0;
}

static int
_h3_end_headers_cb(
    nghttp3_conn* conn, int64_t stream_id, int fin, void* conn_user_data, void* stream_user_data)
{
    (void)conn;
    (void)stream_id;

    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
    if (sd) {
        sd->headers_complete = 1;
    }

    if (fin && conn_user_data && sd && !sd->dispatched) {
        struct csilk_h3_conn_s* c = (struct csilk_h3_conn_s*)conn_user_data;
        if (c->client) {
            sd->dispatched = 1;
            csilk_h3_dispatch_stream(c->client, sd);
        }
    }
    return 0;
}

static int
_h3_end_stream_cb(nghttp3_conn* conn,
                  int64_t       stream_id,
                  void*         conn_user_data,
                  void*         stream_user_data)
{
    (void)conn;
    (void)stream_id;

    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
    if (conn_user_data && sd && sd->headers_complete && !sd->dispatched) {
        struct csilk_h3_conn_s* c = (struct csilk_h3_conn_s*)conn_user_data;
        if (c->client) {
            sd->dispatched = 1;
            csilk_h3_dispatch_stream(c->client, sd);
        }
    }
    return 0;
}

static int
_h3_stop_sending_cb(nghttp3_conn* conn,
                    int64_t       stream_id,
                    uint64_t      app_error_code,
                    void*         conn_user_data,
                    void*         stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)app_error_code;
    (void)conn_user_data;
    (void)stream_user_data;
    return 0;
}

static int
_h3_reset_stream_cb(nghttp3_conn* conn,
                    int64_t       stream_id,
                    uint64_t      app_error_code,
                    void*         conn_user_data,
                    void*         stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)app_error_code;
    (void)conn_user_data;
    (void)stream_user_data;
    return 0;
}

static int
_h3_acked_stream_data_cb(nghttp3_conn* conn,
                         int64_t       stream_id,
                         uint64_t      datalen,
                         void*         conn_user_data,
                         void*         stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)conn_user_data;
    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
    if (!sd) {
        return 0;
    }

    if (datalen > 0) {
        if (sd->write_queue_size >= (size_t)datalen) {
            sd->write_queue_size -= (size_t)datalen;
        } else {
            sd->write_queue_size = 0;
        }

        if (sd->resp_body_offset >= sd->stream_write_len && sd->write_queue_size == 0) {
            sd->resp_body_offset = 0;
            sd->stream_write_len = 0;
        }
    }

    csilk_ctx_t*                    ctx = sd->stream_ctx;
    const csilk_h3_transport_spi_t* spi = _h3_session_spi();
    if (ctx && spi && spi->ctx_maybe_drain) {
        spi->ctx_maybe_drain(ctx, sd->write_queue_size);
    }
    return 0;
}

static int
_h3_deferred_consume_cb(nghttp3_conn* conn,
                        int64_t       stream_id,
                        size_t        consumed,
                        void*         conn_user_data,
                        void*         stream_user_data)
{
    (void)conn;
    (void)stream_user_data;
    struct csilk_h3_conn_s* c = (struct csilk_h3_conn_s*)conn_user_data;
    if (c && c->ngtcp2_conn && consumed > 0) {
        ngtcp2_conn_extend_max_stream_offset(c->ngtcp2_conn, stream_id, (uint64_t)consumed);
        ngtcp2_conn_extend_max_offset(c->ngtcp2_conn, (uint64_t)consumed);
    }
    return 0;
}

static nghttp3_ssize
_h3_read_data_cb(nghttp3_conn* conn,
                 int64_t       stream_id,
                 nghttp3_vec*  vec,
                 size_t        veccnt,
                 uint32_t*     pflags,
                 void*         conn_user_data,
                 void*         stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)conn_user_data;
    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)stream_user_data;
    if (!sd) {
        *pflags |= NGHTTP3_DATA_FLAG_EOF;
        return 0;
    }

    if (sd->stream_write_buf && sd->stream_write_len > sd->resp_body_offset) {
        if (veccnt == 0) {
            return 0;
        }
        size_t rem = sd->stream_write_len - sd->resp_body_offset;
        vec[0].base = sd->stream_write_buf + sd->resp_body_offset;
        vec[0].len = rem;
        sd->resp_body_offset += rem;
        if (sd->resp_ended && sd->resp_body_offset >= sd->stream_write_len) {
            *pflags |= NGHTTP3_DATA_FLAG_EOF;
        }
        return 1;
    }

    if (sd->resp_body && sd->resp_body_offset < sd->resp_body_len) {
        if (veccnt == 0) {
            return 0;
        }
        size_t rem = sd->resp_body_len - sd->resp_body_offset;
        vec[0].base = (uint8_t*)(sd->resp_body + sd->resp_body_offset);
        vec[0].len = rem;
        sd->resp_body_offset += rem;
        if (sd->resp_ended && sd->resp_body_offset >= sd->resp_body_len) {
            *pflags |= NGHTTP3_DATA_FLAG_EOF;
        }
        return 1;
    }

    if (sd->resp_ended) {
        *pflags |= NGHTTP3_DATA_FLAG_EOF;
        return 0;
    }

    return NGHTTP3_ERR_WOULDBLOCK;
}

#endif /* CSILK_HAS_NGTCP2 */

/* ===================================================================
 * Public session API
 * =================================================================== */

#ifdef CSILK_HAS_NGTCP2

/**
 * @brief Create an HTTP/3 session for a new QUIC connection.
 *
 * @param stream_id   First stream ID (typically 0 for server).
 * @param user_data   Per-connection user data. Passed to nghttp3 as the
 *                    session's user_data, so nghttp3_conn_get_user_data() on
 *                    the returned session returns @p user_data. In production
 *                    this is a csilk_h3_conn_s*.
 * @return Newly allocated nghttp3_conn* session, or NULL on failure.
 */
nghttp3_conn*
csilk_h3_session_new(int64_t stream_id, void* user_data)
{
    (void)stream_id;

    nghttp3_callbacks callbacks = {
        .acked_stream_data = _h3_acked_stream_data_cb,
        .stream_close = _h3_stream_close_cb,
        .recv_data = _h3_recv_data_cb,
        .deferred_consume = _h3_deferred_consume_cb,
        .begin_headers = _h3_begin_headers_cb,
        .recv_header = _h3_recv_header_cb,
        .end_headers = _h3_end_headers_cb,
        .stop_sending = _h3_stop_sending_cb,
        .end_stream = _h3_end_stream_cb,
        .reset_stream = _h3_reset_stream_cb,
    };

    nghttp3_settings settings = {
        .qpack_max_dtable_capacity = 4096,
        .qpack_blocked_streams = 16,
    };

    nghttp3_conn* ng3 = NULL;
    int           rc = nghttp3_conn_server_new(&ng3, &callbacks, &settings, NULL, user_data);
    if (rc != 0) {
        CSILK_LOG_E("H3: nghttp3_conn_server_new failed: %s", nghttp3_strerror(rc));
        return NULL;
    }

    /* The nghttp3 user_data is retrieved via nghttp3_conn_get_stream_user_data
     * (per-stream). The connection-level user_data is set at session creation
     * and accessible via the nghttp3_conn internals. */

    int64_t ctrl_stream_id = 3;
    int64_t qpack_enc_stream_id = 7;
    int64_t qpack_dec_stream_id = 11;

    struct csilk_h3_conn_s* c = (struct csilk_h3_conn_s*)user_data;
    if (c && c->ngtcp2_conn) {
        if (ngtcp2_conn_open_uni_stream(c->ngtcp2_conn, &ctrl_stream_id, NULL) == 0 &&
            ngtcp2_conn_open_uni_stream(c->ngtcp2_conn, &qpack_enc_stream_id, NULL) == 0 &&
            ngtcp2_conn_open_uni_stream(c->ngtcp2_conn, &qpack_dec_stream_id, NULL) == 0) {
            nghttp3_conn_bind_control_stream(ng3, ctrl_stream_id);
            nghttp3_conn_bind_qpack_streams(ng3, qpack_enc_stream_id, qpack_dec_stream_id);
            c->ctrl_streams_bound = 1;
        }
    } else {
        nghttp3_conn_bind_control_stream(ng3, ctrl_stream_id);
        nghttp3_conn_bind_qpack_streams(ng3, qpack_enc_stream_id, qpack_dec_stream_id);
        if (c) {
            c->ctrl_streams_bound = 1;
        }
    }

    return ng3;
}

/**
 * @brief Destroy an HTTP/3 session.
 *
 * @param session  nghttp3_conn* to free.
 */
void
csilk_h3_session_destroy(nghttp3_conn* session)
{
    if (session) {
        nghttp3_conn_del(session);
    }
}

/**
 * @brief Submit an HTTP/3 response on a stream.
 *
 * @param session    HTTP/3 session.
 * @param stream_id  Stream ID.
 * @param status     HTTP status code.
 * @param headers    Response headers (nghttp3_nv array).
 * @param nheaders   Number of headers.
 * @param body       Response body (may be NULL).
 * @param body_len   Body length.
 * @return 0 on success, -1 on error.
 */
int
csilk_h3_session_send_response(nghttp3_conn*     session,
                               int64_t           stream_id,
                               int               status,
                               const nghttp3_nv* headers,
                               int               nheaders,
                               const uint8_t*    body,
                               size_t            body_len)
{
    if (!session) {
        return -1;
    }

    /* Per-connection scratch buffer (thread-safe: one array per H3 connection).
     * The nghttp3 session was created with user_data = csilk_h3_conn_s*.
     * Since nghttp3 has no public getter for the connection-level user_data,
     * we use a stack-allocated buffer. This is thread-safe because each H3
     * connection is serviced by a single worker thread. */
    nghttp3_nv  stack_nv[64] = {0};
    int         resp_nv_cap = (headers && nheaders > 0 && nheaders < 65536) ? (nheaders + 1) : 64;
    nghttp3_nv* resp_nv = stack_nv;
    if (resp_nv_cap > 64) {
        resp_nv = calloc((size_t)resp_nv_cap, sizeof(nghttp3_nv));
        if (!resp_nv) {
            resp_nv = stack_nv;
            resp_nv_cap = 64;
        }
    }

    /* Build response headers: :status pseudo-header */
    int resp_nvlen = 0;

    char status_buf[16];
    int  status_len = snprintf(status_buf, sizeof(status_buf), "%d", status);
    resp_nv[resp_nvlen].name = (const uint8_t*)":status";
    resp_nv[resp_nvlen].namelen = 7;
    resp_nv[resp_nvlen].value = (const uint8_t*)status_buf;
    resp_nv[resp_nvlen].valuelen = (size_t)status_len;
    resp_nv[resp_nvlen].flags = NGHTTP3_NV_FLAG_NONE;
    resp_nvlen++;

    /* User-provided headers */
    if (headers && nheaders > 0) {
        int max_copy = (nheaders < resp_nv_cap - 1) ? nheaders : (resp_nv_cap - 1);
        for (int i = 0; i < max_copy; i++) {
            resp_nv[resp_nvlen] = headers[i];
            resp_nvlen++;
        }
    }

    csilk_h3_stream_data_t* sd =
        (csilk_h3_stream_data_t*)nghttp3_conn_get_stream_user_data(session, stream_id);
    if (!sd) {
        sd = csilk_h3_stream_data_new((uint64_t)stream_id);
        if (sd) {
            nghttp3_conn_set_stream_user_data(session, stream_id, sd);
        }
    }
    if (sd) {
        sd->resp_body = body;
        sd->resp_body_len = body_len;
        sd->resp_body_offset = 0;
        sd->resp_ended = (body && body_len > 0) ? 1 : 0;
    }

    nghttp3_data_reader dr = {.read_data = _h3_read_data_cb};
    int                 rc = nghttp3_conn_submit_response(
        session, stream_id, resp_nv, (size_t)resp_nvlen, (body && body_len > 0) ? &dr : NULL);
    if (resp_nv != stack_nv) {
        free(resp_nv);
    }
    if (rc != 0) {
        CSILK_LOG_E("H3: nghttp3_conn_submit_response failed: %s", nghttp3_strerror(rc));
        return -1;
    }

    return 0;
}

/**
 * @brief Push body data on an existing HTTP/3 stream.
 *
 * Intended for streaming responses: after calling csilk_h3_session_send_response
 * with body=NULL, repeatedly call this to emit body chunks. The caller is
 * responsible for sending the resulting QUIC packets (see _h3_send_quic_packets).
 *
 * @param session    HTTP/3 session (nghttp3_conn*).
 * @param stream_id  Target stream ID.
 * @param body       Body chunk to send.
 * @param body_len   Length of the chunk.
 * @return 0 on success, -1 on error.
 */
int
csilk_h3_session_send_body(nghttp3_conn*  session,
                           int64_t        stream_id,
                           const uint8_t* body,
                           size_t         body_len)
{
    if (!session || !body || body_len == 0) {
        return -1;
    }

    csilk_h3_stream_data_t* sd =
        (csilk_h3_stream_data_t*)nghttp3_conn_get_stream_user_data(session, stream_id);
    if (!sd) {
        return -1;
    }

    if (sd->stream_write_len + body_len > sd->stream_write_cap) {
        size_t new_cap = (sd->stream_write_cap == 0) ? 4096 : (sd->stream_write_cap * 2);
        while (new_cap < sd->stream_write_len + body_len) {
            new_cap *= 2;
        }
        uint8_t* new_buf = realloc(sd->stream_write_buf, new_cap);
        if (!new_buf) {
            return -1;
        }
        sd->stream_write_buf = new_buf;
        sd->stream_write_cap = new_cap;
    }
    memcpy(sd->stream_write_buf + sd->stream_write_len, body, body_len);
    sd->stream_write_len += body_len;
    sd->write_queue_size += body_len;

    sd->resp_body = sd->stream_write_buf;
    sd->resp_body_len = sd->stream_write_len;

    int rc = nghttp3_conn_resume_stream(session, stream_id);
    if (rc != 0) {
        CSILK_LOG_E("H3: nghttp3_conn_resume_stream failed: %s", nghttp3_strerror(rc));
        return -1;
    }
    return 0;
}

typedef struct {
    nghttp3_nv* nva;
    int         cap;
    int         idx;
} _h3_hdr_fill_ctx_t;

static void
_h3_count_hdr_cb(const char* key,
                 size_t      key_len,
                 const char* value,
                 size_t      value_len,
                 void*       user_data)
{
    (void)key;
    (void)key_len;
    (void)value;
    (void)value_len;
    int* count = (int*)user_data;
    (*count)++;
}

static void
_h3_fill_nv_cb(const char* key,
               size_t      key_len,
               const char* value,
               size_t      value_len,
               void*       user_data)
{
    _h3_hdr_fill_ctx_t* fc = (_h3_hdr_fill_ctx_t*)user_data;
    if (fc->idx >= fc->cap) {
        return;
    }
    fc->nva[fc->idx].name = (const uint8_t*)key;
    fc->nva[fc->idx].namelen = key_len;
    fc->nva[fc->idx].value = (const uint8_t*)value;
    fc->nva[fc->idx].valuelen = value_len;
    fc->nva[fc->idx].flags = NGHTTP3_NV_FLAG_NONE;
    fc->idx++;
}

static int
_h3_collect_response_headers(const csilk_h3_transport_spi_t* spi,
                             csilk_ctx_t*                    c,
                             nghttp3_nv*                     stack_nva,
                             int                             stack_cap,
                             nghttp3_nv**                    out_nva,
                             int*                            out_count)
{
    int header_count = 0;
    spi->ctx_foreach_response_header(c, _h3_count_hdr_cb, &header_count);

    nghttp3_nv* nva = stack_nva;
    if (header_count > stack_cap) {
        nva = malloc(sizeof(nghttp3_nv) * (size_t)header_count);
        if (!nva) {
            return -1;
        }
    }

    _h3_hdr_fill_ctx_t fc = {.nva = nva, .cap = header_count, .idx = 0};
    spi->ctx_foreach_response_header(c, _h3_fill_nv_cb, &fc);
    *out_nva = nva;
    *out_count = fc.idx;
    return 0;
}

#endif /* CSILK_HAS_NGTCP2 */

/**
 * @brief Bridge: dispatch a completed HTTP/3 stream into the shared
 *        router/middleware pipeline (same as HTTP/1.1 and HTTP/2).
 *
 * Populates client->ctx.request.{method, path, headers, body} from
 * the collected csilk_h3_stream_data_t, then invokes the framework's
 * request dispatch handler via CSILK_CAP_H3_TRANSPORT_SPI.
 *
 * @param client  The opaque client handle owning this stream.
 * @param sd      The completed stream data (headers_complete == 1).
 * @return 0 on success, -1 if the stream data is incomplete.
 */
int
csilk_h3_dispatch_stream(void* client, csilk_h3_stream_data_t* sd)
{
    if (!client || !sd || !sd->headers_complete) {
        return -1;
    }

    const csilk_h3_transport_spi_t* spi = _h3_session_spi();
    if (!spi || !spi->ctx_dispatch_stream) {
        return -1;
    }

    spi->ctx_dispatch_stream(client,
                             sd->stream_ctx,
                             (int32_t)sd->stream_id,
                             sd->method,
                             sd->path,
                             (const char* const*)sd->header_names,
                             (const char* const*)sd->header_values,
                             sd->num_headers,
                             sd->body_buf,
                             sd->body_len);
    return 0;
}

/**
 * @brief Submit an HTTP/3 response for a completed request context.
 *
 * @param c The request context.
 */
void
csilk_h3_send_response_for_ctx(csilk_ctx_t* c)
{
    const csilk_h3_transport_spi_t* spi = _h3_session_spi();
    if (!c || !spi || !spi->ctx_get_response_started || spi->ctx_get_response_started(c)) {
        return;
    }
    void* client = spi->ctx_get_client(c);
    if (!client) {
        return;
    }

#ifdef CSILK_HAS_NGTCP2
    struct csilk_h3_conn_s* h3c = (struct csilk_h3_conn_s*)spi->client_get_h3_conn(client);
    if (!h3c || !h3c->nghttp3_conn) {
        return;
    }

    int raw_status = spi->ctx_get_response_status(c);
    int status = raw_status ? raw_status : 200;

    nghttp3_nv  stack_nva[64];
    nghttp3_nv* nva = stack_nva;
    int         idx = 0;
    if (_h3_collect_response_headers(spi, c, stack_nva, 64, &nva, &idx) != 0) {
        return;
    }

    size_t      body_len = 0;
    const char* body = spi->ctx_get_response_body(c, &body_len);
    int         rc = csilk_h3_session_send_response(h3c->nghttp3_conn,
                                            spi->ctx_get_stream_id(c),
                                            status,
                                            nva,
                                            idx,
                                            (const uint8_t*)body,
                                            body_len);
    if (rc == 0) {
        spi->ctx_set_response_started(c, 1, 0);
    }

    if (nva != stack_nva) {
        free(nva);
    }

    if (rc == 0 && h3c->transport) {
        _h3_flush_http3_to_quic(h3c);
        _h3_send_quic_packets(h3c->transport, h3c);
    }

    spi->ctx_trigger_request_end(c);
    spi->client_set_reading_if_writing(client);
#else
    (void)c;
#endif
}

int
csilk_h3_response_write(csilk_ctx_t* c, const uint8_t* data, size_t len)
{
    const csilk_h3_transport_spi_t* spi = _h3_session_spi();
    if (!c || !spi || csilk_ctx_is_closed(c)) {
        return -1;
    }

    void* client = spi->ctx_get_client(c);
    if (!client || spi->client_is_closing_or_closed(client)) {
        return -1;
    }

#ifdef CSILK_HAS_NGTCP2
    struct csilk_h3_conn_s* h3c = (struct csilk_h3_conn_s*)spi->client_get_h3_conn(client);
    if (!h3c || !h3c->nghttp3_conn) {
        return -1;
    }

    int32_t                 stream_id = spi->ctx_get_stream_id(c);
    csilk_h3_stream_data_t* sd =
        (csilk_h3_stream_data_t*)nghttp3_conn_get_stream_user_data(h3c->nghttp3_conn, stream_id);
    if (!sd) {
        return -1;
    }

    spi->client_set_streaming(client);

    size_t hwm = 0, lwm = 0, max_buf = 0;
    spi->ctx_get_watermarks(c, &hwm, &lwm, &max_buf);

    /* Enforce hard buffer limit */
    size_t q = sd->write_queue_size;
    if (max_buf > 0 && q + len > max_buf) {
        CSILK_LOG_E("H3 Response: max write buffer exceeded (%zu + %zu > %zu)", q, len, max_buf);
        return -1;
    }

    /* Send response headers on the first write if not started yet */
    if (!spi->ctx_get_response_started(c) || !sd->resp_headers_sent) {
        int raw_status = spi->ctx_get_response_status(c);
        int status = raw_status ? raw_status : 200;

        nghttp3_nv  stack_nva[64];
        nghttp3_nv* nva = stack_nva;
        int         idx = 0;
        if (_h3_collect_response_headers(spi, c, stack_nva, 64, &nva, &idx) != 0) {
            return -1;
        }

        nghttp3_nv  stack_resp_nv[65];
        nghttp3_nv* resp_nv = stack_resp_nv;
        if (idx + 1 > 65) {
            resp_nv = calloc((size_t)(idx + 1), sizeof(nghttp3_nv));
            if (!resp_nv) {
                if (nva != stack_nva) {
                    free(nva);
                }
                return -1;
            }
        }

        char status_buf[16];
        int  status_len = snprintf(status_buf, sizeof(status_buf), "%d", status);
        resp_nv[0].name = (const uint8_t*)":status";
        resp_nv[0].namelen = 7;
        resp_nv[0].value = (const uint8_t*)status_buf;
        resp_nv[0].valuelen = (size_t)status_len;
        resp_nv[0].flags = NGHTTP3_NV_FLAG_NONE;

        for (int i = 0; i < idx; i++) {
            resp_nv[i + 1] = nva[i];
        }

        nghttp3_data_reader dr = {.read_data = _h3_read_data_cb};
        int                 rc = nghttp3_conn_submit_response(
            h3c->nghttp3_conn, stream_id, resp_nv, (size_t)(idx + 1), &dr);

        if (resp_nv != stack_resp_nv) {
            free(resp_nv);
        }
        if (nva != stack_nva) {
            free(nva);
        }

        if (rc != 0) {
            CSILK_LOG_E("H3: nghttp3_conn_submit_response failed: %s", nghttp3_strerror(rc));
            return -1;
        }

        spi->ctx_set_response_started(c, 1, 1);
        sd->resp_headers_sent = 1;
    }

    if (len > 0 && data) {
        if (sd->stream_write_len + len > sd->stream_write_cap) {
            size_t new_cap = (sd->stream_write_cap == 0) ? 4096 : (sd->stream_write_cap * 2);
            while (new_cap < sd->stream_write_len + len) {
                new_cap *= 2;
            }
            uint8_t* new_buf = realloc(sd->stream_write_buf, new_cap);
            if (!new_buf) {
                return -1;
            }
            sd->stream_write_buf = new_buf;
            sd->stream_write_cap = new_cap;
        }
        memcpy(sd->stream_write_buf + sd->stream_write_len, data, len);
        sd->stream_write_len += len;
        sd->write_queue_size += len;

        int rc = nghttp3_conn_resume_stream(h3c->nghttp3_conn, stream_id);
        if (rc != 0) {
            CSILK_LOG_E("H3: nghttp3_conn_resume_stream failed: %s", nghttp3_strerror(rc));
            return -1;
        }
    }

    if (h3c->transport) {
        _h3_flush_http3_to_quic(h3c);
        _h3_send_quic_packets(h3c->transport, h3c);
    }

    int flow_blocked = 0;
    if (h3c->ngtcp2_conn) {
        uint64_t avail = ngtcp2_conn_get_max_stream_data_left(h3c->ngtcp2_conn, stream_id);
        if (avail == 0) {
            flow_blocked = 1;
        }
    }

    if (flow_blocked || (hwm > 0 && sd->write_queue_size >= hwm)) {
        spi->ctx_set_write_paused(c, 1);
        return 0;
    }

    return 1;
#else
    (void)data;
    (void)len;
    return -1;
#endif
}

void
csilk_h3_response_end(csilk_ctx_t* c)
{
    const csilk_h3_transport_spi_t* spi = _h3_session_spi();
    if (!c || !spi || csilk_ctx_is_closed(c)) {
        return;
    }

    void* client = spi->ctx_get_client(c);
    if (!client || spi->client_is_closing_or_closed(client)) {
        return;
    }

#ifdef CSILK_HAS_NGTCP2
    struct csilk_h3_conn_s* h3c = (struct csilk_h3_conn_s*)spi->client_get_h3_conn(client);
    if (!h3c || !h3c->nghttp3_conn) {
        return;
    }

    int32_t                 stream_id = spi->ctx_get_stream_id(c);
    csilk_h3_stream_data_t* sd =
        (csilk_h3_stream_data_t*)nghttp3_conn_get_stream_user_data(h3c->nghttp3_conn, stream_id);
    if (!sd) {
        return;
    }

    if (!spi->ctx_get_response_started(c) || !sd->resp_headers_sent) {
        csilk_h3_response_write(c, NULL, 0);
    }

    sd->resp_ended = 1;
    nghttp3_conn_resume_stream(h3c->nghttp3_conn, stream_id);

    if (h3c->transport) {
        _h3_flush_http3_to_quic(h3c);
        _h3_send_quic_packets(h3c->transport, h3c);
    }
#endif
}

size_t
csilk_h3_response_get_write_queue_size(csilk_ctx_t* c)
{
    const csilk_h3_transport_spi_t* spi = _h3_session_spi();
    if (!c || !spi) {
        return 0;
    }
    void* client = spi->ctx_get_client(c);
    if (!client) {
        return 0;
    }
#ifdef CSILK_HAS_NGTCP2
    struct csilk_h3_conn_s* h3c = (struct csilk_h3_conn_s*)spi->client_get_h3_conn(client);
    if (!h3c || !h3c->nghttp3_conn) {
        return 0;
    }
    csilk_h3_stream_data_t* sd = (csilk_h3_stream_data_t*)nghttp3_conn_get_stream_user_data(
        h3c->nghttp3_conn, spi->ctx_get_stream_id(c));
    if (!sd) {
        return 0;
    }
    return sd->write_queue_size;
#else
    return 0;
#endif
}

int
csilk_h3_response_is_writable(csilk_ctx_t* c)
{
    const csilk_h3_transport_spi_t* spi = _h3_session_spi();
    if (!c || !spi || csilk_ctx_is_closed(c) || !spi->ctx_get_client(c)) {
        return 0;
    }
    if (spi->ctx_is_write_paused(c)) {
        return 0;
    }
    size_t hwm = 0;
    spi->ctx_get_watermarks(c, &hwm, NULL, NULL);
    size_t q = csilk_h3_response_get_write_queue_size(c);
    return (hwm == 0 || q < hwm);
}

/* --- HTTP/3 Stream data (always available) --- */

/**
 * @brief Allocate per-stream user data for an HTTP/3 stream.
 *
 * @param stream_id  Stream ID.
 * @return Heap-allocated csilk_h3_stream_data_t, or NULL on OOM.
 */
csilk_h3_stream_data_t*
csilk_h3_stream_data_new(uint64_t stream_id)
{
    csilk_h3_stream_data_t* sd = calloc(1, sizeof(csilk_h3_stream_data_t));
    if (!sd) {
        return NULL;
    }
    sd->stream_id = stream_id;
    return sd;
}

/**
 * @brief Free per-stream user data.
 */
void
csilk_h3_stream_data_free(csilk_h3_stream_data_t* sd)
{
    if (!sd) {
        return;
    }
    for (uint32_t i = 0; i < sd->num_headers; i++) {
        free(sd->header_names[i]);
        free(sd->header_values[i]);
    }
    free(sd->header_names);
    free(sd->header_values);
    free(sd->body_buf);
    free(sd->stream_write_buf);
    if (sd->stream_ctx_owned && sd->stream_ctx) {
        const csilk_h3_transport_spi_t* spi = _h3_session_spi();
        if (spi && spi->stream_ctx_free) {
            spi->stream_ctx_free(sd->stream_ctx);
        }
        sd->stream_ctx = NULL;
    }
    free(sd);
}

#ifndef CSILK_HAS_NGTCP2
struct csilk_h3_stream_s*
_h3_get_stream(struct csilk_h3_conn_s* c, int64_t stream_id)
{
    (void)c;
    (void)stream_id;
    return NULL;
}

struct csilk_h3_stream_s*
_h3_get_or_create_stream(struct csilk_h3_conn_s* c, int64_t stream_id)
{
    (void)c;
    (void)stream_id;
    return NULL;
}

void
_h3_remove_stream(struct csilk_h3_conn_s* c, int64_t stream_id)
{
    (void)c;
    (void)stream_id;
}
#endif /* !CSILK_HAS_NGTCP2 */
