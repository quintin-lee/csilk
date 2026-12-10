/**
 * @file h2_response.c
 * @brief HTTP/2 response sending and server push.
 */

#include "csilk/core/platform.h"
#include <nghttp2/nghttp2.h>
#include <stdlib.h>
#include <string.h>
#include "csilk/core/http/h2.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"

typedef struct csilk_h2_chunk_s {
    uint8_t*                 data;
    size_t                   len;
    size_t                   off;
    struct csilk_h2_chunk_s* next;
} csilk_h2_chunk_t;

typedef struct {
    csilk_h2_chunk_t* head;
    csilk_h2_chunk_t* tail;
    char**            trailer_keys;
    char**            trailer_vals;
    size_t            trailer_count;
    size_t            trailer_cap;
    int               streaming;
    int               eof;
    int               trailers_submitted;
} csilk_h2_stream_ext_t;

static csilk_once_t g_h2_spi_once = CSILK_ONCE_INIT;

static csilk_h2_stream_ext_t* h2_ensure_ext(csilk_ctx_t* c);
static void                   h2_flush_client(csilk_client_t* client);
static int                    h2_submit_headers_with_provider(csilk_ctx_t*           c,
                                                              csilk_client_t*        client,
                                                              nghttp2_data_provider* p_prd);
static void
h2_submit_pending_trailers(nghttp2_session* session, int32_t stream_id, csilk_h2_stream_ext_t* ext);
static int  h2_spi_is_h2(csilk_ctx_t* c);
static int  h2_spi_submit_trailers(csilk_ctx_t*       c,
                                   const char* const* keys,
                                   const char* const* vals,
                                   size_t             count);
static int  h2_spi_stream_begin(csilk_ctx_t* c, int status);
static int  h2_spi_stream_write(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last);
static void h2_spi_register_once_cb(void);
static void h2_ensure_spi_registered(void);

static const csilk_h2_stream_ops_t g_h2_stream_ops = {
    .is_h2 = h2_spi_is_h2,
    .submit_trailers = h2_spi_submit_trailers,
    .stream_begin = h2_spi_stream_begin,
    .stream_write = h2_spi_stream_write,
};

static csilk_h2_stream_ext_t*
h2_ensure_ext(csilk_ctx_t* c)
{
    if (!c) {
        return NULL;
    }
    if (!c->h2_stream_ext) {
        c->h2_stream_ext = calloc(1, sizeof(csilk_h2_stream_ext_t));
    }
    return (csilk_h2_stream_ext_t*)c->h2_stream_ext;
}

static void
h2_flush_client(csilk_client_t* client)
{
    if (!client || !client->h2_session || client->h2_in_recv) {
        return;
    }
    client->tls_defer_flush = 1;
    nghttp2_session_send(client->h2_session);
    client->tls_defer_flush = 0;
    if (client->ssl) {
        flush_tls_write(client);
    }
}

static int
h2_submit_headers_with_provider(csilk_ctx_t*           c,
                                csilk_client_t*        client,
                                nghttp2_data_provider* p_prd)
{
    int header_count = 1; /* :status */
    if (c->response.headers.used && c->response.headers.count > 0) {
        header_count += (int)c->response.headers.count;
    }

    nghttp2_nv  stack_hdrs[32];
    nghttp2_nv* nva = stack_hdrs;
    if (header_count > 32) {
        nva = malloc(sizeof(nghttp2_nv) * (size_t)header_count);
        if (!nva) {
            return -1;
        }
    }

    char status_str[16];
    snprintf(status_str, sizeof(status_str), "%d", c->response.status ? c->response.status : 200);

    nva[0].name = (uint8_t*)":status";
    nva[0].namelen = 7;
    nva[0].value = (uint8_t*)status_str;
    nva[0].valuelen = strlen(status_str);
    nva[0].flags = NGHTTP2_NV_FLAG_NONE;

    if (header_count > 1) {
        int idx = 1;
        for (int i = 0; i < CSILK_HEADER_BUCKETS && idx < header_count; i++) {
            for (csilk_header_t* h = c->response.headers.buckets[i]; h; h = h->next) {
                nva[idx].name = (uint8_t*)h->key;
                nva[idx].namelen = h->key_len;
                nva[idx].value = (uint8_t*)h->value;
                nva[idx].valuelen = h->value_len;
                nva[idx].flags = NGHTTP2_NV_FLAG_NONE;
                idx++;
            }
        }
    }

    int rv =
        nghttp2_submit_response(client->h2_session, c->stream_id, nva, (size_t)header_count, p_prd);
    if (nva != stack_hdrs) {
        free(nva);
    }
    return rv;
}

static void
h2_submit_pending_trailers(nghttp2_session* session, int32_t stream_id, csilk_h2_stream_ext_t* ext)
{
    if (!session || !ext || ext->trailers_submitted || ext->trailer_count == 0) {
        return;
    }
    nghttp2_nv  stack_nva[16];
    nghttp2_nv* nva = stack_nva;
    if (ext->trailer_count > 16) {
        nva = malloc(sizeof(nghttp2_nv) * ext->trailer_count);
        if (!nva) {
            return;
        }
    }
    for (size_t i = 0; i < ext->trailer_count; i++) {
        nva[i].name = (uint8_t*)ext->trailer_keys[i];
        nva[i].namelen = strlen(ext->trailer_keys[i]);
        nva[i].value = (uint8_t*)ext->trailer_vals[i];
        nva[i].valuelen = strlen(ext->trailer_vals[i]);
        nva[i].flags = NGHTTP2_NV_FLAG_NONE;
    }
    (void)nghttp2_submit_trailer(session, stream_id, nva, ext->trailer_count);
    ext->trailers_submitted = 1;
    if (nva != stack_nva) {
        free(nva);
    }
}

static int
h2_spi_is_h2(csilk_ctx_t* c)
{
    if (!c || !c->_internal_client) {
        return 0;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    return (client->protocol == CSILK_PROTO_HTTP2 && client->h2_session != NULL) ? 1 : 0;
}

static int
h2_spi_submit_trailers(csilk_ctx_t*       c,
                       const char* const* keys,
                       const char* const* vals,
                       size_t             count)
{
    if (!c || (!keys && count > 0) || (!vals && count > 0)) {
        return -1;
    }
    if (count == 0) {
        return 0;
    }
    for (size_t i = 0; i < count; i++) {
        if (!keys[i] || keys[i][0] == '\0' || keys[i][0] == ':' || !vals[i]) {
            return -1;
        }
    }

    csilk_h2_stream_ext_t* ext = h2_ensure_ext(c);
    if (!ext || ext->trailers_submitted) {
        return -1;
    }

    size_t needed = ext->trailer_count + count;
    if (needed > ext->trailer_cap) {
        size_t new_cap = ext->trailer_cap ? ext->trailer_cap : 8;
        while (new_cap < needed) {
            new_cap *= 2;
        }
        char** nk = realloc(ext->trailer_keys, new_cap * sizeof(char*));
        if (!nk) {
            return -1;
        }
        ext->trailer_keys = nk;
        char** nv = realloc(ext->trailer_vals, new_cap * sizeof(char*));
        if (!nv) {
            return -1;
        }
        ext->trailer_vals = nv;
        ext->trailer_cap = new_cap;
    }

    for (size_t i = 0; i < count; i++) {
        size_t klen = strlen(keys[i]);
        char*  kdup = malloc(klen + 1);
        char*  vdup = strdup(vals[i]);
        if (!kdup || !vdup) {
            free(kdup);
            free(vdup);
            return -1;
        }
        for (size_t j = 0; j < klen; j++) {
            char ch = keys[i][j];
            kdup[j] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + ('a' - 'A')) : ch;
        }
        kdup[klen] = '\0';
        ext->trailer_keys[ext->trailer_count] = kdup;
        ext->trailer_vals[ext->trailer_count] = vdup;
        ext->trailer_count++;
    }

    if (ext->streaming) {
        ext->eof = 1;
        if (h2_spi_is_h2(c)) {
            csilk_client_t* client = (csilk_client_t*)c->_internal_client;
            (void)nghttp2_session_resume_data(client->h2_session, c->stream_id);
            h2_flush_client(client);
        }
    }
    return 0;
}

static int
h2_spi_stream_begin(csilk_ctx_t* c, int status)
{
    if (!h2_spi_is_h2(c)) {
        return -1;
    }
    csilk_h2_stream_ext_t* ext = h2_ensure_ext(c);
    if (!ext || ext->streaming) {
        return -1;
    }

    extern ssize_t body_read_callback(
        nghttp2_session*, int32_t, uint8_t*, size_t, uint32_t*, nghttp2_data_source*, void*);

    c->response.status = status > 0 ? status : 200;
    c->response_started = 1;
    ext->streaming = 1;

    csilk_client_t*       client = (csilk_client_t*)c->_internal_client;
    nghttp2_data_provider prd;
    prd.source.ptr = c;
    prd.read_callback = body_read_callback;

    if (h2_submit_headers_with_provider(c, client, &prd) != 0) {
        ext->streaming = 0;
        return -1;
    }
    h2_flush_client(client);
    return 0;
}

static int
h2_spi_stream_write(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last)
{
    if (!h2_spi_is_h2(c)) {
        return -1;
    }
    csilk_h2_stream_ext_t* ext = (csilk_h2_stream_ext_t*)c->h2_stream_ext;
    if (!ext || !ext->streaming || ext->eof) {
        return -1;
    }
    if (len > 0) {
        if (!data) {
            return -1;
        }
        csilk_h2_chunk_t* chunk = calloc(1, sizeof(csilk_h2_chunk_t));
        if (!chunk) {
            return -1;
        }
        chunk->data = malloc(len);
        if (!chunk->data) {
            free(chunk);
            return -1;
        }
        memcpy(chunk->data, data, len);
        chunk->len = len;
        if (ext->tail) {
            ext->tail->next = chunk;
        } else {
            ext->head = chunk;
        }
        ext->tail = chunk;
    }
    if (is_last) {
        ext->eof = 1;
    }

    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    (void)nghttp2_session_resume_data(client->h2_session, c->stream_id);
    h2_flush_client(client);
    return 0;
}

static void
h2_spi_register_once_cb(void)
{
    (void)csilk_plugin_register_capability(CSILK_CAP_H2_STREAM_OPS, &g_h2_stream_ops);
}

static void
h2_ensure_spi_registered(void)
{
    csilk_once(&g_h2_spi_once, h2_spi_register_once_cb);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor(150))) static void
_csilk_h2_stream_spi_ctor(void)
{
    h2_ensure_spi_registered();
}
#endif

CSILK_INTERNAL void
_csilk_h2_stream_ext_free(csilk_ctx_t* c)
{
    if (!c || !c->h2_stream_ext) {
        return;
    }
    csilk_h2_stream_ext_t* ext = (csilk_h2_stream_ext_t*)c->h2_stream_ext;
    csilk_h2_chunk_t*      curr = ext->head;
    while (curr) {
        csilk_h2_chunk_t* next = curr->next;
        free(curr->data);
        free(curr);
        curr = next;
    }
    for (size_t i = 0; i < ext->trailer_count; i++) {
        free(ext->trailer_keys[i]);
        free(ext->trailer_vals[i]);
    }
    free(ext->trailer_keys);
    free(ext->trailer_vals);
    free(ext);
    c->h2_stream_ext = NULL;
}

CSILK_INTERNAL int
_csilk_h2_body_read_ext(void*        session,
                        int32_t      stream_id,
                        csilk_ctx_t* c,
                        uint8_t*     buf,
                        size_t       length,
                        uint32_t*    data_flags,
                        ssize_t*     out_ret)
{
    csilk_h2_stream_ext_t* ext = c ? (csilk_h2_stream_ext_t*)c->h2_stream_ext : NULL;
    if (!ext) {
        return 0;
    }

    nghttp2_session* h2_sess = (nghttp2_session*)session;
    if (ext->streaming) {
        size_t copied = 0;
        while (ext->head && copied < length) {
            csilk_h2_chunk_t* chunk = ext->head;
            size_t            avail = chunk->len - chunk->off;
            size_t            space = length - copied;
            size_t            take = avail < space ? avail : space;
            memcpy(buf + copied, chunk->data + chunk->off, take);
            chunk->off += take;
            copied += take;
            if (chunk->off >= chunk->len) {
                ext->head = chunk->next;
                if (!ext->head) {
                    ext->tail = NULL;
                }
                free(chunk->data);
                free(chunk);
            }
        }

        if (copied == 0 && !ext->eof) {
            *out_ret = NGHTTP2_ERR_DEFERRED;
            return 1;
        }

        if (!ext->head && ext->eof) {
            *data_flags |= NGHTTP2_DATA_FLAG_EOF;
            if (ext->trailer_count > 0 && !ext->trailers_submitted) {
                *data_flags |= NGHTTP2_DATA_FLAG_NO_END_STREAM;
                h2_submit_pending_trailers(h2_sess, stream_id, ext);
            }
        }
        *out_ret = (ssize_t)copied;
        return 1;
    }

    /* Buffered response with pending trailers */
    if (ext->trailer_count > 0 && !ext->trailers_submitted) {
        size_t      body_len = c->response.body_len;
        const char* body = (const char*)c->response.body;
        size_t      to_copy = 0;
        if (body && body_len > c->h2_body_offset) {
            size_t rem = body_len - c->h2_body_offset;
            to_copy = rem < length ? rem : length;
            memcpy(buf, body + c->h2_body_offset, to_copy);
            c->h2_body_offset += to_copy;
        }
        if (c->h2_body_offset >= body_len) {
            *data_flags |= NGHTTP2_DATA_FLAG_EOF | NGHTTP2_DATA_FLAG_NO_END_STREAM;
            h2_submit_pending_trailers(h2_sess, stream_id, ext);
        }
        *out_ret = (ssize_t)to_copy;
        return 1;
    }
    return 0;
}

/* --- Send response --- */

void
csilk_h2_send_response(csilk_ctx_t* c)
{
    h2_ensure_spi_registered();

    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (!client || !client->h2_session) {
        return;
    }

    csilk_h2_stream_ext_t* ext = (csilk_h2_stream_ext_t*)c->h2_stream_ext;
    if (ext && ext->streaming) {
        return;
    }

    /* Forward declaration for body_read_callback */
    extern ssize_t body_read_callback(
        nghttp2_session*, int32_t, uint8_t*, size_t, uint32_t*, nghttp2_data_source*, void*);

    nghttp2_data_provider  prd;
    nghttp2_data_provider* p_prd = NULL;

    int is_head = (c->request.method && strcmp(c->request.method, "HEAD") == 0);
    int has_trailers = (ext && ext->trailer_count > 0);
    if ((c->response.body_len > 0 || has_trailers) && !is_head) {
        prd.source.ptr = c;
        prd.read_callback = body_read_callback;
        p_prd = &prd;
    }

    _csilk_client_ref(client);
    _csilk_stream_ref(c);
    (void)h2_submit_headers_with_provider(c, client, p_prd);
    h2_flush_client(client);

    _csilk_trigger_hooks(client->server, c, CSILK_HOOK_REQUEST_END);
    _csilk_stream_unref(c);
    _csilk_client_unref(client);
}

/* --- Server push --- */

int32_t
csilk_h2_submit_push(csilk_ctx_t* c, const char* method, const char* path)
{
    if (!c || !method || !path) {
        return -1;
    }

    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (!client || !client->h2_session) {
        return -1;
    }

    csilk_server_t* server = client->server;
    if (!server) {
        return -1;
    }

    if (!_csilk_server_get_h2_push_enable(server)) {
        return -1;
    }

    /* Enforce per-request push limit */
    int   max_push = _csilk_server_get_h2_max_push(server);
    int   push_count = 0;
    void* count_ptr = csilk_get(c, "_h2_push_count");
    if (count_ptr) {
        push_count = (int)(uintptr_t)count_ptr;
    }
    if (push_count >= max_push) {
        return -1;
    }

    /* Extract :authority and :scheme from the original request, falling back */
    const char* authority = csilk_ctx_get_header(c, ":authority");
    const char* scheme = csilk_ctx_get_header(c, ":scheme");
    if (!authority) {
        authority = csilk_ctx_get_header(c, "host");
    }
    if (!authority || authority[0] == '\0') {
        authority = "localhost";
    }
    if (!scheme || scheme[0] == '\0') {
        scheme = (server->config.enable_tls) ? "https" : "http";
    }

    /* Build the request pseudo-headers for the pushed resource */
    nghttp2_nv push_headers[] = {
        {(uint8_t*)":method",    (uint8_t*)method,    7,  strlen(method),    NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":path",      (uint8_t*)path,      5,  strlen(path),      NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":authority", (uint8_t*)authority, 10, strlen(authority), NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":scheme",    (uint8_t*)scheme,    7,  strlen(scheme),    NGHTTP2_NV_FLAG_NONE},
    };

    /* Check if push is enabled by client */
    if (nghttp2_session_get_remote_settings(client->h2_session, NGHTTP2_SETTINGS_ENABLE_PUSH) ==
        0) {
        return -1;
    }

    /* Submit the PUSH_PROMISE */
    int32_t promised_id =
        nghttp2_submit_push_promise(client->h2_session,
                                    NGHTTP2_FLAG_NONE,
                                    c->stream_id,
                                    push_headers,
                                    sizeof(push_headers) / sizeof(push_headers[0]),
                                    NULL);

    if (promised_id < 0) {
        return promised_id;
    }

    /* Create a request context for the promised stream */
    extern csilk_ctx_t* csilk_h2_get_or_create_stream(csilk_client_t * client, int32_t stream_id);
    csilk_ctx_t*        pushed_c = csilk_h2_get_or_create_stream(client, promised_id);
    if (!pushed_c) {
        return -1;
    }

    /* Set up the synthesized request */
    pushed_c->request.method = csilk_arena_strdup(pushed_c->arena, method);
    char* path_heap = NULL;
    char* query_heap = NULL;
    csilk_split_url(path, &path_heap, &query_heap);
    pushed_c->request.path = path_heap;
    if (query_heap) {
        csilk_parse_query(pushed_c, query_heap);
        free(query_heap);
    }

    /* Increment push counter on the original context */
    csilk_set(c, "_h2_push_count", (void*)(uintptr_t)(push_count + 1));

    /* Dispatch the pushed request through the router */
    extern void _csilk_dispatch_request(csilk_ctx_t * c);
    _csilk_dispatch_request(pushed_c);

    /* Flush everything */
    int rv = nghttp2_session_send(client->h2_session);

    return promised_id;
}
