/**
 * @file test_body_stream.c
 * @brief Tests for streaming request body consumption and TCP read backpressure SPI.
 * @copyright MIT License
 */

#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"
#include <nghttp2/nghttp2.h>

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

typedef struct {
    _Atomic size_t   total_bytes;
    _Atomic size_t   chunk_calls;
    _Atomic int      seen_last;
    _Atomic uint32_t fnv_hash;
    _Atomic int      handler_called;
    _Atomic size_t   handler_body_len;
} stream_upload_state_t;

typedef struct {
    const csilk_body_stream_ops_t* ops;
    _Atomic size_t                 total_bytes;
    _Atomic int                    seen_last;
    _Atomic int                    did_pause;
    _Atomic int                    did_resume;
    _Atomic int                    pause_state_ok;
    _Atomic int                    resume_state_ok;
    _Atomic int                    handler_called;
} pause_resume_state_t;

typedef struct {
    csilk_io_timer_t      timer;
    csilk_ctx_t*          ctx;
    pause_resume_state_t* st;
} pause_timer_ctx_t;

static _Atomic int     g_server_ready = 0;
static csilk_server_t* g_server = nullptr;
static int             g_port = 0;

static stream_upload_state_t g_upload_state;
static _Atomic int           g_abort_chunk_calls = 0;
static _Atomic int           g_abort_handler_called = 0;
static _Atomic int           g_regular_handler_called = 0;
static pause_resume_state_t  g_pause_state;

static uint32_t
fnv1a_update(uint32_t h, const uint8_t* data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        h ^= (uint32_t)data[i];
        h *= 16777619u;
    }
    return h;
}

static int
on_upload_chunk(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last, void* user_data)
{
    stream_upload_state_t*         st = (stream_upload_state_t*)user_data;
    const csilk_body_stream_ops_t* ops =
        (const csilk_body_stream_ops_t*)csilk_plugin_get_capability(CSILK_CAP_BODY_STREAM_OPS);
    assert(ops != nullptr);
    assert(ops->is_streaming(c) == 1);
    assert(c->request.body_len == 0);
    assert(c->request.body == nullptr);

    if (len > 0 && data) {
        uint32_t h = atomic_load_explicit(&st->fnv_hash, memory_order_relaxed);
        h = fnv1a_update(h, data, len);
        atomic_store_explicit(&st->fnv_hash, h, memory_order_relaxed);
        atomic_fetch_add_explicit(&st->total_bytes, len, memory_order_relaxed);
    }
    atomic_fetch_add_explicit(&st->chunk_calls, 1, memory_order_relaxed);
    if (is_last) {
        atomic_store_explicit(&st->seen_last, 1, memory_order_release);
    }
    return 0;
}

static void
upload_handler(csilk_ctx_t* c)
{
    atomic_store_explicit(&g_upload_state.handler_called, 1, memory_order_release);
    atomic_store_explicit(
        &g_upload_state.handler_body_len, c->request.body_len, memory_order_relaxed);
    assert(c->request.body_len == 0);
    assert(c->request.body == nullptr);

    char resp[128];
    snprintf(resp,
             sizeof(resp),
             "streamed=%zu last=%d hash=%u",
             atomic_load_explicit(&g_upload_state.total_bytes, memory_order_acquire),
             atomic_load_explicit(&g_upload_state.seen_last, memory_order_acquire),
             atomic_load_explicit(&g_upload_state.fnv_hash, memory_order_acquire));
    csilk_string(c, CSILK_STATUS_OK, resp);
}

static int
on_abort_chunk(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last, void* user_data)
{
    (void)c;
    (void)data;
    (void)len;
    (void)is_last;
    (void)user_data;
    atomic_fetch_add_explicit(&g_abort_chunk_calls, 1, memory_order_relaxed);
    return -1;
}

static void
abort_handler(csilk_ctx_t* c)
{
    atomic_store_explicit(&g_abort_handler_called, 1, memory_order_release);
    csilk_string(c, CSILK_STATUS_OK, "unexpected");
}

static void
regular_handler(csilk_ctx_t* c)
{
    atomic_store_explicit(&g_regular_handler_called, 1, memory_order_release);
    csilk_string(c, CSILK_STATUS_OK, "regular");
}

static void
on_pause_timer_close(csilk_io_handle_t* h)
{
    pause_timer_ctx_t* tctx = (pause_timer_ctx_t*)h->data;
    free(tctx);
}

static void
on_pause_timer_fire(csilk_io_timer_t* handle)
{
    pause_timer_ctx_t* tctx = (pause_timer_ctx_t*)handle->data;
    if (tctx && tctx->ctx && tctx->st && tctx->st->ops) {
        csilk_client_t* client = (csilk_client_t*)tctx->ctx->_internal_client;
        assert(client != nullptr);
        assert(client->read_paused == 1);
        int rc = tctx->st->ops->resume(tctx->ctx);
        assert(rc == 0);
        if (client->read_paused == 0) {
            atomic_store_explicit(&tctx->st->resume_state_ok, 1, memory_order_release);
        }
        atomic_store_explicit(&tctx->st->did_resume, 1, memory_order_release);
    }
    csilk_io_timer_stop(handle);
    csilk_io_close((csilk_io_handle_t*)handle, on_pause_timer_close);
}

static int
on_pause_chunk(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last, void* user_data)
{
    (void)data;
    pause_resume_state_t* st = (pause_resume_state_t*)user_data;
    if (len > 0) {
        atomic_fetch_add_explicit(&st->total_bytes, len, memory_order_relaxed);
    }
    if (!is_last && atomic_exchange_explicit(&st->did_pause, 1, memory_order_acq_rel) == 0) {
        csilk_client_t* client = (csilk_client_t*)c->_internal_client;
        assert(client != nullptr);
        int rc = st->ops->pause(c);
        assert(rc == 0);
        if (client->read_paused == 1) {
            atomic_store_explicit(&st->pause_state_ok, 1, memory_order_release);
        }
        pause_timer_ctx_t* tctx = calloc(1, sizeof(*tctx));
        assert(tctx != nullptr);
        tctx->ctx = c;
        tctx->st = st;
        tctx->timer.data = tctx;
        csilk_io_timer_init(client->handle.loop, &tctx->timer);
        csilk_io_timer_start(&tctx->timer, on_pause_timer_fire, 15, 0);
    }
    if (is_last) {
        atomic_store_explicit(&st->seen_last, 1, memory_order_release);
    }
    return 0;
}

static void
pause_handler(csilk_ctx_t* c)
{
    atomic_store_explicit(&g_pause_state.handler_called, 1, memory_order_release);
    char resp[128];
    snprintf(resp,
             sizeof(resp),
             "paused_ok=%d resumed_ok=%d bytes=%zu",
             atomic_load_explicit(&g_pause_state.pause_state_ok, memory_order_acquire),
             atomic_load_explicit(&g_pause_state.resume_state_ok, memory_order_acquire),
             atomic_load_explicit(&g_pause_state.total_bytes, memory_order_acquire));
    csilk_string(c, CSILK_STATUS_OK, resp);
}

static void
on_server_start(csilk_server_t* s)
{
    (void)s;
    atomic_store_explicit(&g_server_ready, 1, memory_order_release);
}

static void
run_server_thread(void* arg)
{
    csilk_server_t* s = (csilk_server_t*)arg;
    csilk_server_run(s, g_port);
}

static csilk_socket_t
connect_loopback(int port)
{
    csilk_socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == CSILK_INVALID_SOCKET) {
        return CSILK_INVALID_SOCKET;
    }
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons((uint16_t)port);
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        csilk_close_socket(sock);
        return CSILK_INVALID_SOCKET;
    }
    return sock;
}

static int
send_all(csilk_socket_t sock, const void* buf, size_t len)
{
    const uint8_t* p = (const uint8_t*)buf;
    size_t         sent = 0;
    while (sent < len) {
        int n = csilk_test_send(sock, (const char*)(p + sent), len - sent, 0);
        if (n <= 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

static size_t
recv_until_close(csilk_socket_t sock, char* buf, size_t cap)
{
    size_t off = 0;
    while (off + 1 < cap) {
        int n = csilk_test_recv(sock, buf + off, cap - off - 1, 0);
        if (n <= 0) {
            break;
        }
        off += (size_t)n;
    }
    buf[off] = '\0';
    return off;
}

static void
reset_upload_state(void)
{
    atomic_store(&g_upload_state.total_bytes, 0);
    atomic_store(&g_upload_state.chunk_calls, 0);
    atomic_store(&g_upload_state.seen_last, 0);
    atomic_store(&g_upload_state.fnv_hash, 2166136261u);
    atomic_store(&g_upload_state.handler_called, 0);
    atomic_store(&g_upload_state.handler_body_len, 999);
}

static void
test_h1_streaming_8mb_and_zero_len(const csilk_body_stream_ops_t* ops)
{
    (void)ops;
    printf("Testing H1 8 MB streaming upload over 64 KB max_body_size...\n");

    const size_t total = 8u * 1024u * 1024u;
    uint8_t*     payload = malloc(total);
    assert(payload != nullptr);
    uint32_t expected_hash = 2166136261u;
    for (size_t i = 0; i < total; i++) {
        payload[i] = (uint8_t)(i % 251u);
    }
    expected_hash = fnv1a_update(expected_hash, payload, total);

    reset_upload_state();

    csilk_socket_t sock = connect_loopback(g_port);
    assert(sock != CSILK_INVALID_SOCKET);

    char hdr[256];
    int  hlen = snprintf(hdr,
                        sizeof(hdr),
                        "POST /stream/upload HTTP/1.1\r\n"
                         "Host: localhost\r\n"
                         "Content-Length: %zu\r\n"
                         "Connection: close\r\n\r\n",
                        total);
    assert(send_all(sock, hdr, (size_t)hlen) == 0);
    assert(send_all(sock, payload, total) == 0);

    char resp[1024];
    recv_until_close(sock, resp, sizeof(resp));
    csilk_close_socket(sock);
    free(payload);

    assert(strstr(resp, "200 OK") != nullptr);
    char expected[128];
    snprintf(expected, sizeof(expected), "streamed=%zu last=1 hash=%u", total, expected_hash);
    assert(strstr(resp, expected) != nullptr);
    assert(atomic_load(&g_upload_state.handler_called) == 1);
    assert(atomic_load(&g_upload_state.handler_body_len) == 0);
    assert(atomic_load(&g_upload_state.seen_last) == 1);

    /* Also test Content-Length: 0 on a streaming route still delivers is_last=1. */
    reset_upload_state();
    sock = connect_loopback(g_port);
    assert(sock != CSILK_INVALID_SOCKET);
    const char* empty_req = "POST /stream/upload HTTP/1.1\r\n"
                            "Host: localhost\r\n"
                            "Content-Length: 0\r\n"
                            "Connection: close\r\n\r\n";
    assert(send_all(sock, empty_req, strlen(empty_req)) == 0);
    recv_until_close(sock, resp, sizeof(resp));
    csilk_close_socket(sock);
    assert(strstr(resp, "200 OK") != nullptr);
    assert(strstr(resp, "streamed=0 last=1") != nullptr);
}

static void
test_h1_abort_and_non_stream_limit(void)
{
    printf("Testing H1 streaming abort callback and regular max_body_size preservation...\n");

    atomic_store(&g_abort_chunk_calls, 0);
    atomic_store(&g_abort_handler_called, 0);

    const size_t sz = 256u * 1024u;
    uint8_t*     buf = calloc(1, sz);
    assert(buf != nullptr);
    memset(buf, 'A', sz);

    csilk_socket_t sock = connect_loopback(g_port);
    assert(sock != CSILK_INVALID_SOCKET);
    char hdr[256];
    int  hlen = snprintf(hdr,
                        sizeof(hdr),
                        "POST /stream/abort HTTP/1.1\r\n"
                         "Host: localhost\r\n"
                         "Content-Length: %zu\r\n"
                         "Connection: close\r\n\r\n",
                        sz);
    assert(send_all(sock, hdr, (size_t)hlen) == 0);
    (void)send_all(sock, buf, sz);

    char resp[512];
    recv_until_close(sock, resp, sizeof(resp));
    csilk_close_socket(sock);

    assert(atomic_load(&g_abort_chunk_calls) >= 1);
    assert(atomic_load(&g_abort_handler_called) == 0);

    /* Non-streaming route must still enforce max_body_size (64 KB). */
    atomic_store(&g_regular_handler_called, 0);
    sock = connect_loopback(g_port);
    assert(sock != CSILK_INVALID_SOCKET);
    hlen = snprintf(hdr,
                    sizeof(hdr),
                    "POST /regular HTTP/1.1\r\n"
                    "Host: localhost\r\n"
                    "Content-Length: %zu\r\n"
                    "Connection: close\r\n\r\n",
                    sz);
    assert(send_all(sock, hdr, (size_t)hlen) == 0);
    (void)send_all(sock, buf, sz);
    recv_until_close(sock, resp, sizeof(resp));
    csilk_close_socket(sock);
    free(buf);

    assert(atomic_load(&g_regular_handler_called) == 0);
}

static void
test_h1_pause_resume_backpressure(const csilk_body_stream_ops_t* ops)
{
    printf("Testing H1 pause()/resume() read backpressure...\n");

    g_pause_state.ops = ops;
    atomic_store(&g_pause_state.total_bytes, 0);
    atomic_store(&g_pause_state.seen_last, 0);
    atomic_store(&g_pause_state.did_pause, 0);
    atomic_store(&g_pause_state.did_resume, 0);
    atomic_store(&g_pause_state.pause_state_ok, 0);
    atomic_store(&g_pause_state.resume_state_ok, 0);
    atomic_store(&g_pause_state.handler_called, 0);

    const size_t total = 256u * 1024u;
    uint8_t*     buf = malloc(total);
    assert(buf != nullptr);
    memset(buf, 'P', total);

    csilk_socket_t sock = connect_loopback(g_port);
    assert(sock != CSILK_INVALID_SOCKET);
    char hdr[256];
    int  hlen = snprintf(hdr,
                        sizeof(hdr),
                        "POST /stream/pause HTTP/1.1\r\n"
                         "Host: localhost\r\n"
                         "Content-Length: %zu\r\n"
                         "Connection: close\r\n\r\n",
                        total);
    assert(send_all(sock, hdr, (size_t)hlen) == 0);
    assert(send_all(sock, buf, total) == 0);

    char resp[512];
    recv_until_close(sock, resp, sizeof(resp));
    csilk_close_socket(sock);
    free(buf);

    assert(strstr(resp, "200 OK") != nullptr);
    assert(strstr(resp, "paused_ok=1 resumed_ok=1 bytes=262144") != nullptr);
    assert(atomic_load(&g_pause_state.did_resume) == 1);
    assert(atomic_load(&g_pause_state.seen_last) == 1);
    assert(atomic_load(&g_pause_state.handler_called) == 1);
}

static void
test_h2_streaming_data_chunks(const csilk_body_stream_ops_t* ops)
{
    printf("Testing H2 DATA chunk streaming...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {upload_handler};
    csilk_router_add(router, "POST", "/stream/h2", handlers, 1);

    csilk_server_t* h2_server = csilk_server_new(router);
    assert(h2_server != nullptr);
    csilk_server_config_t cfg = {0};
    assert(csilk_server_get_config(h2_server, &cfg) == 0);
    cfg.max_body_size = 64u * 1024u;
    csilk_server_set_config(h2_server, &cfg);

    reset_upload_state();
    assert(ops->register_route_prefix(
               h2_server, "POST", "/stream/h2", on_upload_chunk, &g_upload_state) == 0);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.server = h2_server;
    client.protocol = CSILK_PROTO_HTTP2;

    nghttp2_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.hd.type = NGHTTP2_HEADERS;
    frame.hd.stream_id = 1;
    frame.headers.cat = NGHTTP2_HCAT_REQUEST;

    const char* names[] = {":method", ":path", ":scheme"};
    const char* vals[] = {"POST", "/stream/h2", "https"};
    for (int i = 0; i < 3; i++) {
        assert(on_header_callback(nullptr,
                                  &frame,
                                  (const uint8_t*)names[i],
                                  strlen(names[i]),
                                  (const uint8_t*)vals[i],
                                  strlen(vals[i]),
                                  0,
                                  &client) == 0);
    }
    /* Complete initial HEADERS frame (without END_STREAM) -> attaches body stream. */
    assert(on_frame_recv_callback(nullptr, &frame, &client) == 0);

    uint8_t chunk[32768];
    for (size_t i = 0; i < sizeof(chunk); i++) {
        chunk[i] = (uint8_t)(i % 199u);
    }
    uint32_t expected_hash = 2166136261u;
    for (int i = 0; i < 4; i++) {
        assert(on_data_chunk_recv_callback(nullptr, 0, 1, chunk, sizeof(chunk), &client) == 0);
        expected_hash = fnv1a_update(expected_hash, chunk, sizeof(chunk));
    }

    /* Final DATA frame END_STREAM. */
    nghttp2_frame data_end;
    memset(&data_end, 0, sizeof(data_end));
    data_end.hd.type = NGHTTP2_DATA;
    data_end.hd.stream_id = 1;
    data_end.hd.flags = NGHTTP2_FLAG_END_STREAM;
    assert(on_frame_recv_callback(nullptr, &data_end, &client) == 0);

    assert(atomic_load(&g_upload_state.total_bytes) == 4u * sizeof(chunk));
    assert(atomic_load(&g_upload_state.seen_last) == 1);
    assert(atomic_load(&g_upload_state.fnv_hash) == expected_hash);
    assert(atomic_load(&g_upload_state.handler_called) == 1);
    assert(atomic_load(&g_upload_state.handler_body_len) == 0);

    on_stream_close_callback(nullptr, 1, 0, &client);
    csilk_h2_free_streams(&client);
    csilk_server_free(h2_server);
    csilk_router_free(router);
}

static void
test_set_handler_and_unregister(const csilk_body_stream_ops_t* ops)
{
    printf("Testing set_handler() and unregister_route_prefix()...\n");

    csilk_router_t* router = csilk_router_new();
    csilk_server_t* s = csilk_server_new(router);
    assert(s != nullptr);

    assert(ops->register_route_prefix(s, "PUT", "/custom/up", on_upload_chunk, &g_upload_state) ==
           0);
    assert(ops->unregister_route_prefix(s, "PUT", "/custom/up") == 0);
    assert(ops->unregister_route_prefix(s, "PUT", "/custom/up") == -ENOENT);

    csilk_ctx_t* ctx = calloc(1, sizeof(*ctx));
    assert(ctx != nullptr);
    ctx->server = s;
    assert(ops->is_streaming(ctx) == 0);
    assert(ops->set_handler(ctx, on_upload_chunk, &g_upload_state) == 0);
    assert(ops->is_streaming(ctx) == 1);

    reset_upload_state();
    const uint8_t sample[] = "hello-stream";
    assert(_csilk_body_stream_feed(ctx, sample, sizeof(sample) - 1, 1) == 0);
    assert(atomic_load(&g_upload_state.total_bytes) == sizeof(sample) - 1);
    assert(atomic_load(&g_upload_state.seen_last) == 1);

    free(ctx);
    csilk_server_free(s);
    csilk_router_free(router);
}

int
main(void)
{
    (void)csilk_winsock_init();
    const csilk_body_stream_ops_t* ops =
        (const csilk_body_stream_ops_t*)csilk_plugin_get_capability(CSILK_CAP_BODY_STREAM_OPS);
    assert(ops != nullptr);
    assert(ops->set_handler != nullptr);
    assert(ops->register_route_prefix != nullptr);
    assert(ops->unregister_route_prefix != nullptr);
    assert(ops->pause != nullptr);
    assert(ops->resume != nullptr);
    assert(ops->is_streaming != nullptr);

    test_set_handler_and_unregister(ops);

    g_port = csilk_test_pick_localhost_port();
    assert(g_port > 0);

    csilk_router_t* router = csilk_router_new();
    csilk_handler_t h_up[] = {upload_handler};
    csilk_handler_t h_ab[] = {abort_handler};
    csilk_handler_t h_pa[] = {pause_handler};
    csilk_handler_t h_rg[] = {regular_handler};
    csilk_router_add(router, "POST", "/stream/upload", h_up, 1);
    csilk_router_add(router, "POST", "/stream/abort", h_ab, 1);
    csilk_router_add(router, "POST", "/stream/pause", h_pa, 1);
    csilk_router_add(router, "POST", "/regular", h_rg, 1);

    g_server = csilk_server_new(router);
    assert(g_server != nullptr);
    csilk_server_config_t cfg = {0};
    assert(csilk_server_get_config(g_server, &cfg) == 0);
    cfg.worker_threads = 1;
    cfg.max_body_size = 64u * 1024u;
    csilk_server_set_config(g_server, &cfg);

    assert(ops->register_route_prefix(
               g_server, "POST", "/stream/upload", on_upload_chunk, &g_upload_state) == 0);
    assert(ops->register_route_prefix(g_server, "POST", "/stream/abort", on_abort_chunk, nullptr) ==
           0);
    assert(ops->register_route_prefix(
               g_server, "POST", "/stream/pause", on_pause_chunk, &g_pause_state) == 0);
    csilk_server_add_hook(g_server, CSILK_HOOK_SERVER_START, on_server_start);

    csilk_thread_t tid;
    assert(csilk_thread_create(&tid, run_server_thread, g_server) == 0);
    for (int i = 0; i < 200 && atomic_load_explicit(&g_server_ready, memory_order_acquire) == 0;
         i++) {
        csilk_sleep_ms(10);
    }
    assert(atomic_load(&g_server_ready) == 1);

    test_h1_streaming_8mb_and_zero_len(ops);
    test_h1_abort_and_non_stream_limit();
    test_h1_pause_resume_backpressure(ops);

    csilk_server_stop(g_server);
    csilk_thread_join(&tid);
    csilk_server_free(g_server);
    csilk_router_free(router);

    test_h2_streaming_data_chunks(ops);

    printf("ALL test_body_stream checks PASSED!\n");
    return 0;
}
