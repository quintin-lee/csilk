/**
 * @file test_h2_dispatch_lifecycle.c
 * @brief Unit tests for HTTP/2 request lifecycle, pseudo-header parsing, trailing headers, and exactly-once dispatch.
 * @copyright MIT License
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/core/http/h2.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/test/test.h"
#include "internal/ctx_internal.h"
#include "internal/srv_internal.h"
#include <nghttp2/nghttp2.h>

/* Declaration of internal nghttp2 callbacks */
int on_header_callback(nghttp2_session*     session,
                       const nghttp2_frame* frame,
                       const uint8_t*       name,
                       size_t               namelen,
                       const uint8_t*       value,
                       size_t               valuelen,
                       uint8_t              flags,
                       void*                user_data);

int on_frame_recv_callback(nghttp2_session* session, const nghttp2_frame* frame, void* user_data);

int on_data_chunk_recv_callback(nghttp2_session* session,
                                uint8_t          flags,
                                int32_t          stream_id,
                                const uint8_t*   data,
                                size_t           len,
                                void*            user_data);

int on_stream_close_callback(nghttp2_session* session,
                             int32_t          stream_id,
                             uint32_t         error_code,
                             void*            user_data);

void _csilk_h2_register_callbacks(nghttp2_session_callbacks* callbacks);

static int g_dispatched_count = 0;

static void
_test_handler(csilk_ctx_t* c)
{
    g_dispatched_count++;
    csilk_string(c, 200, "OK");
}

/* -------------------------------------------------------------------------- */
/* Test 1: HEADERS + END_STREAM (No Body)                                     */
/* -------------------------------------------------------------------------- */
static void
test_h2_headers_end_stream(void)
{
    printf("Testing HEADERS + END_STREAM request...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {_test_handler};
    csilk_router_add(router, "POST", "/api/v1/resource", handlers, 1);

    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;

    nghttp2_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.hd.type = NGHTTP2_HEADERS;
    frame.hd.stream_id = 1;
    frame.headers.cat = NGHTTP2_HCAT_REQUEST;

    /* Feed headers */
    const char* m_name = ":method";
    const char* m_val = "POST";
    on_header_callback(NULL,
                       &frame,
                       (const uint8_t*)m_name,
                       strlen(m_name),
                       (const uint8_t*)m_val,
                       strlen(m_val),
                       0,
                       &client);

    const char* p_name = ":path";
    const char* p_val = "/api/v1/resource?query=1";
    on_header_callback(NULL,
                       &frame,
                       (const uint8_t*)p_name,
                       strlen(p_name),
                       (const uint8_t*)p_val,
                       strlen(p_val),
                       0,
                       &client);

    const char* a_name = ":authority";
    const char* a_val = "example.com:8443";
    on_header_callback(NULL,
                       &frame,
                       (const uint8_t*)a_name,
                       strlen(a_name),
                       (const uint8_t*)a_val,
                       strlen(a_val),
                       0,
                       &client);

    const char* c_name = "x-custom-test";
    const char* c_val = "custom_value_42";
    on_header_callback(NULL,
                       &frame,
                       (const uint8_t*)c_name,
                       strlen(c_name),
                       (const uint8_t*)c_val,
                       strlen(c_val),
                       0,
                       &client);

    csilk_ctx_t* c = csilk_h2_get_or_create_stream(&client, 1);
    assert(c != NULL);
    assert(c->headers_received == 1);
    assert(c->request_dispatched == 0);
    assert(strcmp(c->request.method, "POST") == 0);
    assert(strcmp(c->request.path, "/api/v1/resource") == 0);
    assert(strcmp(csilk_ctx_get_query(c, "query"), "1") == 0);
    assert(strcmp(csilk_ctx_get_header(c, "Host"), "example.com:8443") == 0);
    assert(strcmp(csilk_ctx_get_header(c, "x-custom-test"), "custom_value_42") == 0);

    /* End stream */
    g_dispatched_count = 0;
    frame.hd.flags |= NGHTTP2_FLAG_END_STREAM;
    on_frame_recv_callback(NULL, &frame, &client);

    assert(c->end_stream_received == 1);
    assert(c->request_dispatched == 1);
    assert(g_dispatched_count == 1);

    /* Duplicate END_STREAM frame must NOT dispatch again */
    on_frame_recv_callback(NULL, &frame, &client);
    assert(g_dispatched_count == 1);

    csilk_h2_free_streams(&client);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_headers_end_stream: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 2: HEADERS + DATA chunks + END_STREAM                                 */
/* -------------------------------------------------------------------------- */
static void
test_h2_headers_data_end_stream(void)
{
    printf("Testing HEADERS + DATA + END_STREAM request...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {_test_handler};
    csilk_router_add(router, "POST", "/upload", handlers, 1);

    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;

    nghttp2_frame h_frame;
    memset(&h_frame, 0, sizeof(h_frame));
    h_frame.hd.type = NGHTTP2_HEADERS;
    h_frame.hd.stream_id = 3;
    h_frame.headers.cat = NGHTTP2_HCAT_REQUEST;

    const char* m_name = ":method";
    const char* m_val = "POST";
    on_header_callback(NULL,
                       &h_frame,
                       (const uint8_t*)m_name,
                       strlen(m_name),
                       (const uint8_t*)m_val,
                       strlen(m_val),
                       0,
                       &client);

    const char* p_name = ":path";
    const char* p_val = "/upload";
    on_header_callback(NULL,
                       &h_frame,
                       (const uint8_t*)p_name,
                       strlen(p_name),
                       (const uint8_t*)p_val,
                       strlen(p_val),
                       0,
                       &client);

    /* Chunk 1 */
    const char* d1 = "chunk1_";
    on_data_chunk_recv_callback(NULL, 0, 3, (const uint8_t*)d1, strlen(d1), &client);

    nghttp2_frame d1_frame;
    memset(&d1_frame, 0, sizeof(d1_frame));
    d1_frame.hd.type = NGHTTP2_DATA;
    d1_frame.hd.stream_id = 3;
    on_frame_recv_callback(NULL, &d1_frame, &client);

    csilk_ctx_t* c = csilk_h2_get_or_create_stream(&client, 3);
    assert(c->request_dispatched == 0);

    /* Chunk 2 with END_STREAM */
    const char* d2 = "chunk2_payload";
    on_data_chunk_recv_callback(NULL, 0, 3, (const uint8_t*)d2, strlen(d2), &client);

    g_dispatched_count = 0;
    d1_frame.hd.flags |= NGHTTP2_FLAG_END_STREAM;
    on_frame_recv_callback(NULL, &d1_frame, &client);

    assert(c->request_dispatched == 1);
    assert(g_dispatched_count == 1);
    assert(strcmp(c->request.body, "chunk1_chunk2_payload") == 0);

    csilk_h2_free_streams(&client);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_headers_data_end_stream: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 3: HEADERS + DATA + Trailing HEADERS (Trailers)                       */
/* -------------------------------------------------------------------------- */
static void
test_h2_headers_data_trailers_end_stream(void)
{
    printf("Testing HEADERS + DATA + Trailing HEADERS (Trailers)...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {_test_handler};
    csilk_router_add(router, "POST", "/trailers", handlers, 1);

    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;

    nghttp2_frame h_frame;
    memset(&h_frame, 0, sizeof(h_frame));
    h_frame.hd.type = NGHTTP2_HEADERS;
    h_frame.hd.stream_id = 5;
    h_frame.headers.cat = NGHTTP2_HCAT_REQUEST;

    const char* m_name = ":method";
    const char* m_val = "POST";
    on_header_callback(NULL,
                       &h_frame,
                       (const uint8_t*)m_name,
                       strlen(m_name),
                       (const uint8_t*)m_val,
                       strlen(m_val),
                       0,
                       &client);

    const char* p_name = ":path";
    const char* p_val = "/trailers";
    on_header_callback(NULL,
                       &h_frame,
                       (const uint8_t*)p_name,
                       strlen(p_name),
                       (const uint8_t*)p_val,
                       strlen(p_val),
                       0,
                       &client);

    /* Body */
    const char* d = "stream body data";
    on_data_chunk_recv_callback(NULL, 0, 5, (const uint8_t*)d, strlen(d), &client);

    /* Trailing headers (trailers) */
    nghttp2_frame t_frame;
    memset(&t_frame, 0, sizeof(t_frame));
    t_frame.hd.type = NGHTTP2_HEADERS;
    t_frame.hd.stream_id = 5;
    t_frame.headers.cat = NGHTTP2_HCAT_HEADERS; /* Trailer category */

    const char* t_name = "x-checksum-sha256";
    const char* t_val = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    on_header_callback(NULL,
                       &t_frame,
                       (const uint8_t*)t_name,
                       strlen(t_name),
                       (const uint8_t*)t_val,
                       strlen(t_val),
                       0,
                       &client);

    g_dispatched_count = 0;
    t_frame.hd.flags |= NGHTTP2_FLAG_END_STREAM;
    on_frame_recv_callback(NULL, &t_frame, &client);

    csilk_ctx_t* c = csilk_h2_get_or_create_stream(&client, 5);
    assert(c->request_dispatched == 1);
    assert(g_dispatched_count == 1);
    assert(strcmp(csilk_ctx_get_header(c, "x-checksum-sha256"), t_val) == 0);

    csilk_h2_free_streams(&client);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_headers_data_trailers_end_stream: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 4: RST_STREAM Before Dispatch                                         */
/* -------------------------------------------------------------------------- */
static void
test_h2_rst_stream_before_dispatch(void)
{
    printf("Testing RST_STREAM before dispatch cancellation...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {_test_handler};
    csilk_router_add(router, "GET", "/reset", handlers, 1);

    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;

    nghttp2_frame h_frame;
    memset(&h_frame, 0, sizeof(h_frame));
    h_frame.hd.type = NGHTTP2_HEADERS;
    h_frame.hd.stream_id = 7;
    h_frame.headers.cat = NGHTTP2_HCAT_REQUEST;

    const char* m_name = ":method";
    const char* m_val = "GET";
    on_header_callback(NULL,
                       &h_frame,
                       (const uint8_t*)m_name,
                       strlen(m_name),
                       (const uint8_t*)m_val,
                       strlen(m_val),
                       0,
                       &client);

    /* Stream reset callback */
    g_dispatched_count = 0;
    on_stream_close_callback(NULL, 7, NGHTTP2_CANCEL, &client);

    /* Spurious END_STREAM received after reset */
    h_frame.hd.flags |= NGHTTP2_FLAG_END_STREAM;
    on_frame_recv_callback(NULL, &h_frame, &client);

    /* Must NOT have dispatched */
    assert(g_dispatched_count == 0);

    csilk_h2_free_streams(&client);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_rst_stream_before_dispatch: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 5: 100 Concurrent Streams Exactly-Once Dispatch                       */
/* -------------------------------------------------------------------------- */
static void
test_h2_100_concurrent_streams_dispatch(void)
{
    printf("Testing 100 concurrent HTTP/2 streams exactly-once dispatch...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {_test_handler};
    csilk_router_add(router, "GET", "/test", handlers, 1);

    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;

    const int NUM_STREAMS = 100;
    g_dispatched_count = 0;

    for (int i = 0; i < NUM_STREAMS; i++) {
        int32_t stream_id = i * 2 + 1;

        nghttp2_frame h_frame;
        memset(&h_frame, 0, sizeof(h_frame));
        h_frame.hd.type = NGHTTP2_HEADERS;
        h_frame.hd.stream_id = stream_id;
        h_frame.headers.cat = NGHTTP2_HCAT_REQUEST;

        const char* m_name = ":method";
        const char* m_val = "GET";
        on_header_callback(NULL,
                           &h_frame,
                           (const uint8_t*)m_name,
                           strlen(m_name),
                           (const uint8_t*)m_val,
                           strlen(m_val),
                           0,
                           &client);

        const char* p_name = ":path";
        const char* p_val = "/test";
        on_header_callback(NULL,
                           &h_frame,
                           (const uint8_t*)p_name,
                           strlen(p_name),
                           (const uint8_t*)p_val,
                           strlen(p_val),
                           0,
                           &client);

        h_frame.hd.flags |= NGHTTP2_FLAG_END_STREAM;
        on_frame_recv_callback(NULL, &h_frame, &client);
    }

    assert(g_dispatched_count == NUM_STREAMS);

    csilk_h2_free_streams(&client);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_100_concurrent_streams_dispatch: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 6: Header Size and Count Limits                                       */
/* -------------------------------------------------------------------------- */
static void
test_h2_header_limits(void)
{
    printf("Testing HTTP/2 header size and count limits...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {_test_handler};
    csilk_router_add(router, "GET", "/", handlers, 1);

    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_server_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_header_size = 64;
    cfg.max_headers_count = 2;
    csilk_server_set_config(server, &cfg);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;

    nghttp2_frame h_frame;
    memset(&h_frame, 0, sizeof(h_frame));
    h_frame.hd.type = NGHTTP2_HEADERS;
    h_frame.hd.stream_id = 1;
    h_frame.headers.cat = NGHTTP2_HCAT_REQUEST;

    const char* m_name = ":method";
    const char* m_val = "GET";
    assert(on_header_callback(NULL,
                              &h_frame,
                              (const uint8_t*)m_name,
                              strlen(m_name),
                              (const uint8_t*)m_val,
                              strlen(m_val),
                              0,
                              &client) == 0);

    const char* p_name = ":path";
    const char* p_val = "/";
    assert(on_header_callback(NULL,
                              &h_frame,
                              (const uint8_t*)p_name,
                              strlen(p_name),
                              (const uint8_t*)p_val,
                              strlen(p_val),
                              0,
                              &client) == 0);

    /* Third header exceeds max_headers_count = 2. */
    const char* x_name = "x-extra";
    const char* x_val = "v";
    assert(on_header_callback(NULL,
                              &h_frame,
                              (const uint8_t*)x_name,
                              strlen(x_name),
                              (const uint8_t*)x_val,
                              strlen(x_val),
                              0,
                              &client) == NGHTTP2_ERR_CALLBACK_FAILURE);

    /* Fresh stream: a single header block larger than max_header_size. */
    char big_val[100];
    memset(big_val, 'a', sizeof(big_val) - 1);
    big_val[sizeof(big_val) - 1] = '\0';
    const char* big_name = "x-huge";

    nghttp2_frame big_frame;
    memset(&big_frame, 0, sizeof(big_frame));
    big_frame.hd.type = NGHTTP2_HEADERS;
    big_frame.hd.stream_id = 3;
    big_frame.headers.cat = NGHTTP2_HCAT_REQUEST;

    assert(on_header_callback(NULL,
                              &big_frame,
                              (const uint8_t*)big_name,
                              strlen(big_name),
                              (const uint8_t*)big_val,
                              strlen(big_val),
                              0,
                              &client) == NGHTTP2_ERR_CALLBACK_FAILURE);

    csilk_h2_free_streams(&client);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_header_limits: PASS\n");
}

typedef struct {
    int    header_blocks;
    int    trailers_seen;
    int    end_stream_on_trailer;
    char   grpc_status[32];
    char   grpc_message[64];
    char   body[512];
    size_t body_len;
} test_h2_cli_cap_t;

static int
test_cli_on_header(nghttp2_session*     session,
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
    test_h2_cli_cap_t* cap = (test_h2_cli_cap_t*)user_data;
    if (frame->hd.type == NGHTTP2_HEADERS) {
        if (namelen == 11 && memcmp(name, "grpc-status", 11) == 0) {
            cap->trailers_seen++;
            snprintf(cap->grpc_status, sizeof(cap->grpc_status), "%.*s", (int)valuelen, value);
        } else if (namelen == 12 && memcmp(name, "grpc-message", 12) == 0) {
            snprintf(cap->grpc_message, sizeof(cap->grpc_message), "%.*s", (int)valuelen, value);
        }
    }
    return 0;
}

static int
test_cli_on_frame_recv(nghttp2_session* session, const nghttp2_frame* frame, void* user_data)
{
    (void)session;
    test_h2_cli_cap_t* cap = (test_h2_cli_cap_t*)user_data;
    if (frame->hd.type == NGHTTP2_HEADERS) {
        cap->header_blocks++;
        if (cap->header_blocks >= 2 && (frame->hd.flags & NGHTTP2_FLAG_END_STREAM)) {
            cap->end_stream_on_trailer = 1;
        }
    }
    return 0;
}

static int
test_cli_on_data_chunk(nghttp2_session* session,
                       uint8_t          flags,
                       int32_t          stream_id,
                       const uint8_t*   data,
                       size_t           len,
                       void*            user_data)
{
    (void)session;
    (void)flags;
    (void)stream_id;
    test_h2_cli_cap_t* cap = (test_h2_cli_cap_t*)user_data;
    if (cap->body_len + len < sizeof(cap->body)) {
        memcpy(cap->body + cap->body_len, data, len);
        cap->body_len += len;
        cap->body[cap->body_len] = '\0';
    }
    return 0;
}

static void
pump_srv_to_cli(nghttp2_session* srv_sess, nghttp2_session* cli_sess)
{
    for (;;) {
        const uint8_t* out = NULL;
        ssize_t        olen = nghttp2_session_mem_send(srv_sess, &out);
        assert(olen >= 0);
        if (olen == 0) {
            break;
        }
        ssize_t r = nghttp2_session_mem_recv(cli_sess, out, (size_t)olen);
        assert(r == olen);
    }
}

static void
pump_cli_to_srv(nghttp2_session* cli_sess, nghttp2_session* srv_sess)
{
    for (;;) {
        const uint8_t* out = NULL;
        ssize_t        olen = nghttp2_session_mem_send(cli_sess, &out);
        assert(olen >= 0);
        if (olen == 0) {
            break;
        }
        ssize_t r = nghttp2_session_mem_recv(srv_sess, out, (size_t)olen);
        assert(r == olen);
    }
}

static ssize_t
test_noop_send_cb(
    nghttp2_session* session, const uint8_t* data, size_t length, int flags, void* user_data)
{
    (void)session;
    (void)data;
    (void)flags;
    (void)user_data;
    return (ssize_t)length;
}

static void
test_spi_unary_handler(csilk_ctx_t* c)
{
    const csilk_h2_stream_ops_t* ops =
        (const csilk_h2_stream_ops_t*)csilk_plugin_get_capability(CSILK_CAP_H2_STREAM_OPS);
    assert(ops != NULL);
    assert(ops->is_h2(c) == 1);
    csilk_string(c, CSILK_STATUS_OK, "unary");
    const char* tkeys[] = {"grpc-status", "grpc-message"};
    const char* tvals[] = {"0", "ok"};
    assert(ops->submit_trailers(c, tkeys, tvals, 2) == 0);
}

static csilk_ctx_t* g_spi_stream_ctx = NULL;

static void
test_spi_stream_handler(csilk_ctx_t* c)
{
    const csilk_h2_stream_ops_t* ops =
        (const csilk_h2_stream_ops_t*)csilk_plugin_get_capability(CSILK_CAP_H2_STREAM_OPS);
    assert(ops != NULL);
    assert(ops->is_h2(c) == 1);
    csilk_ctx_set_async(c, 1);
    assert(ops->stream_begin(c, 200) == 0);
    assert(ops->stream_write(c, (const uint8_t*)"part1-", 6, 0) == 0);
    g_spi_stream_ctx = c;
}

static void
test_h2_stream_spi_trailers_and_streaming(void)
{
    printf("Testing HTTP/2 SPI response trailers and streaming writes...\n");

    const csilk_h2_stream_ops_t* ops =
        (const csilk_h2_stream_ops_t*)csilk_plugin_get_capability(CSILK_CAP_H2_STREAM_OPS);
    assert(ops != NULL);
    assert(ops->is_h2 != NULL);
    assert(ops->submit_trailers != NULL);
    assert(ops->stream_begin != NULL);
    assert(ops->stream_write != NULL);

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t h_unary[] = {test_spi_unary_handler};
    csilk_handler_t h_stream[] = {test_spi_stream_handler};
    csilk_router_add(router, "POST", "/svc/Unary", h_unary, 1);
    csilk_router_add(router, "POST", "/svc/Stream", h_stream, 1);
    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;
    /* Defer flush inside SPI calls so we pump wire frames in-memory via nghttp2_session_mem_send */
    client.h2_in_recv = 1;

    nghttp2_session_callbacks* srv_cb = NULL;
    assert(nghttp2_session_callbacks_new(&srv_cb) == 0);
    _csilk_h2_register_callbacks(srv_cb);
    nghttp2_session_callbacks_set_send_callback(srv_cb, test_noop_send_cb);
    assert(nghttp2_session_server_new(&client.h2_session, srv_cb, &client) == 0);
    nghttp2_session_callbacks_del(srv_cb);
    assert(nghttp2_submit_settings(client.h2_session, NGHTTP2_FLAG_NONE, NULL, 0) == 0);

    nghttp2_session_callbacks* cb = NULL;
    assert(nghttp2_session_callbacks_new(&cb) == 0);
    nghttp2_session_callbacks_set_on_header_callback(cb, test_cli_on_header);
    nghttp2_session_callbacks_set_on_frame_recv_callback(cb, test_cli_on_frame_recv);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(cb, test_cli_on_data_chunk);

    test_h2_cli_cap_t cap;
    memset(&cap, 0, sizeof(cap));
    nghttp2_session* cli_sess = NULL;
    assert(nghttp2_session_client_new(&cli_sess, cb, &cap) == 0);
    nghttp2_session_callbacks_del(cb);
    assert(nghttp2_submit_settings(cli_sess, NGHTTP2_FLAG_NONE, NULL, 0) == 0);

    pump_cli_to_srv(cli_sess, client.h2_session);
    pump_srv_to_cli(client.h2_session, cli_sess);

    /* 1. Client opens stream 1 (unary response + trailers) */
    nghttp2_nv req1[] = {
        {(uint8_t*)":method",    (uint8_t*)"POST",       7,  4,  NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":path",      (uint8_t*)"/svc/Unary", 5,  10, NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":scheme",    (uint8_t*)"https",      7,  5,  NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":authority", (uint8_t*)"localhost",  10, 9,  NGHTTP2_NV_FLAG_NONE},
    };
    int32_t sid1 = nghttp2_submit_request(cli_sess, NULL, req1, 4, NULL, NULL);
    assert(sid1 == 1);
    pump_cli_to_srv(cli_sess, client.h2_session);
    pump_srv_to_cli(client.h2_session, cli_sess);

    assert(strcmp(cap.body, "unary") == 0);
    assert(cap.trailers_seen == 1);
    assert(cap.end_stream_on_trailer == 1);
    assert(strcmp(cap.grpc_status, "0") == 0);
    assert(strcmp(cap.grpc_message, "ok") == 0);

    /* 2. Client opens stream 3 (streaming response + 2 DATA writes + trailers) */
    memset(&cap, 0, sizeof(cap));
    g_spi_stream_ctx = NULL;
    nghttp2_nv req3[] = {
        {(uint8_t*)":method",    (uint8_t*)"POST",        7,  4,  NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":path",      (uint8_t*)"/svc/Stream", 5,  11, NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":scheme",    (uint8_t*)"https",       7,  5,  NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":authority", (uint8_t*)"localhost",   10, 9,  NGHTTP2_NV_FLAG_NONE},
    };
    int32_t sid3 = nghttp2_submit_request(cli_sess, NULL, req3, 4, NULL, NULL);
    assert(sid3 == 3);
    pump_cli_to_srv(cli_sess, client.h2_session);
    assert(g_spi_stream_ctx != NULL);
    pump_srv_to_cli(client.h2_session, cli_sess);

    assert(ops->stream_write(g_spi_stream_ctx, (const uint8_t*)"part2", 5, 0) == 0);
    pump_srv_to_cli(client.h2_session, cli_sess);
    const char* tkeys3[] = {"grpc-status", "grpc-message"};
    const char* tvals3[] = {"14", "done"};
    assert(ops->submit_trailers(g_spi_stream_ctx, tkeys3, tvals3, 2) == 0);
    pump_srv_to_cli(client.h2_session, cli_sess);

    assert(strcmp(cap.body, "part1-part2") == 0);
    assert(cap.trailers_seen == 1);
    assert(cap.end_stream_on_trailer == 1);
    assert(strcmp(cap.grpc_status, "14") == 0);
    assert(strcmp(cap.grpc_message, "done") == 0);

    /* Verify non-H2 context returns 0 for is_h2 and fails closed on stream_begin */
    csilk_ctx_t* non_h2 = csilk_test_ctx_new();
    assert(ops->is_h2(non_h2) == 0);
    assert(ops->stream_begin(non_h2, 200) == -1);
    csilk_test_ctx_free(non_h2);

    nghttp2_session_del(cli_sess);
    csilk_h2_free_streams(&client);
    nghttp2_session_del(client.h2_session);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_stream_spi_trailers_and_streaming: PASS\n");
}

static void
test_h2_auto_alt_svc_advertisement(void)
{
    printf("Testing automatic Alt-Svc advertisement on H2 when h3_state is configured...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t h[] = {_test_handler};
    csilk_router_add(router, "GET", "/alt", h, 1);
    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    csilk_h3_state_t h3s = {.port = 8443};
    server->h3_state = &h3s;

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = server;
    client.protocol = CSILK_PROTO_HTTP2;
    client.h2_in_recv = 1;

    nghttp2_session_callbacks* srv_cb = NULL;
    assert(nghttp2_session_callbacks_new(&srv_cb) == 0);
    _csilk_h2_register_callbacks(srv_cb);
    nghttp2_session_callbacks_set_send_callback(srv_cb, test_noop_send_cb);
    assert(nghttp2_session_server_new(&client.h2_session, srv_cb, &client) == 0);
    nghttp2_session_callbacks_del(srv_cb);

    csilk_ctx_t* c = csilk_h2_get_or_create_stream(&client, 1);
    assert(c != NULL);
    csilk_string(c, CSILK_STATUS_OK, "hi");
    _csilk_send_response(c);
    const char* alt_svc = csilk_ctx_get_response_header(c, "Alt-Svc");
    assert(alt_svc != NULL && strcmp(alt_svc, "h3=\":8443\"; ma=86400") == 0);

    /* Explicit Alt-Svc is preserved */
    csilk_ctx_t* c2 = csilk_h2_get_or_create_stream(&client, 3);
    assert(c2 != NULL);
    csilk_ctx_set_header(c2, "Alt-Svc", "h3=\":9443\"; ma=60");
    csilk_string(c2, CSILK_STATUS_OK, "hi");
    _csilk_send_response(c2);
    alt_svc = csilk_ctx_get_response_header(c2, "Alt-Svc");
    assert(alt_svc != NULL && strcmp(alt_svc, "h3=\":9443\"; ma=60") == 0);

    server->h3_state = NULL;
    csilk_h2_free_streams(&client);
    nghttp2_session_del(client.h2_session);
    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_h2_auto_alt_svc_advertisement: PASS\n");
}

int
main(void)
{
    printf("=== Running HTTP/2 Dispatch Lifecycle Tests ===\n");
    test_h2_headers_end_stream();
    test_h2_headers_data_end_stream();
    test_h2_headers_data_trailers_end_stream();
    test_h2_rst_stream_before_dispatch();
    test_h2_100_concurrent_streams_dispatch();
    test_h2_header_limits();
    test_h2_stream_spi_trailers_and_streaming();
    test_h2_auto_alt_svc_advertisement();
    printf("=== All HTTP/2 Dispatch Lifecycle Tests Passed! ===\n");
    return 0;
}
