/**
 * @file test_h2_e2e_bench.c
 * @brief Real TCP HTTP/2 (TLS 1.3 + ALPN h2 + nghttp2 multiplexing) E2E benchmark.
 */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <poll.h>
#endif

#include "../test_compat.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

/* Must follow test_compat.h / platform.h so ssize_t is defined on MSVC/clang-cl. */
#include <nghttp2/nghttp2.h>
#include <openssl/err.h>
#include <openssl/ssl.h>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define H2_E2E_IS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define H2_E2E_IS_SANITIZER 1
#endif
#endif
#ifndef H2_E2E_IS_SANITIZER
#define H2_E2E_IS_SANITIZER 0
#endif

#if defined(_WIN32) || H2_E2E_IS_SANITIZER
#define H2_E2E_CLIENTS 4
#define H2_E2E_REQUESTS_PER_CLIENT 80
#define H2_E2E_WARMUP_REQUESTS 20
#define H2_E2E_MAX_STREAMS 16
#else
#define H2_E2E_CLIENTS 32
#define H2_E2E_REQUESTS_PER_CLIENT 500
#define H2_E2E_WARMUP_REQUESTS 100
#define H2_E2E_MAX_STREAMS 64
#endif

#define H2_E2E_ROUNDS 5
#define H2_E2E_TIMEOUT_MS 10000
#define H2_E2E_TOTAL_SAMPLES ((size_t)H2_E2E_CLIENTS * H2_E2E_REQUESTS_PER_CLIENT * H2_E2E_ROUNDS)
#define H2_E2E_MIN_COMPLETION_RATIO 0.90

static _Atomic(int)    g_server_ready;
static csilk_server_t* g_server;
static const char*     g_cert_path = NULL;
static const char*     g_key_path = NULL;

static int
file_exists(const char* path)
{
    FILE* fp = fopen(path, "rb");
    if (fp) {
        fclose(fp);
        return 1;
    }
    return 0;
}

static int
locate_test_certs(void)
{
    static const char* const cert_candidates[] = {
        "tests/test_cert.pem",
        "../tests/test_cert.pem",
        "../../tests/test_cert.pem",
    };
    static const char* const key_candidates[] = {
        "tests/test_key.pem",
        "../tests/test_key.pem",
        "../../tests/test_key.pem",
    };
    for (size_t i = 0; i < sizeof(cert_candidates) / sizeof(cert_candidates[0]); i++) {
        if (file_exists(cert_candidates[i]) && file_exists(key_candidates[i])) {
            g_cert_path = cert_candidates[i];
            g_key_path = key_candidates[i];
            return 0;
        }
    }
    return -1;
}

static uint64_t
now_ns(void)
{
    return csilk_monotonic_ns();
}

static void
health_handler(csilk_ctx_t* c)
{
    csilk_string(c, 200, "ok");
}

static void
on_server_start(csilk_server_t* s)
{
    (void)s;
    atomic_store_explicit(&g_server_ready, 1, memory_order_release);
}

typedef struct {
    int port;
    int workers;
} server_args_t;

static void*
server_main(void* raw_args)
{
    server_args_t*  args = raw_args;
    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {health_handler};
    assert(router != NULL);
    assert(csilk_router_add(router, "GET", "/health", handlers, 1) == 0);
    g_server = csilk_server_new(router);
    assert(g_server != NULL);
    csilk_server_config_t config = {
        .worker_threads = args->workers,
        .idle_timeout_ms = 10000,
        .max_body_size = 1024 * 1024,
        .max_header_size = 64 * 1024,
        .listen_backlog = 512,
        .tcp_nodelay = 1,
        .enable_tls = 1,
        .tls_cert_file = (char*)g_cert_path,
        .tls_key_file = (char*)g_key_path,
    };
    csilk_server_set_config(g_server, &config);
    csilk_server_add_hook(g_server, CSILK_HOOK_SERVER_START, (void*)on_server_start);
    if (csilk_server_run(g_server, args->port) < 0) {
        atomic_store_explicit(&g_server_ready, -1, memory_order_release);
    }
    csilk_server_free(g_server);
    csilk_router_free(router);
    return NULL;
}

/* --- Non-blocking TLS + nghttp2 client --- */

typedef struct {
    uint64_t start_ns;
    int      in_use;
    int      status_ok;
    size_t   body_len;
    char     body[8];
} h2_stream_slot_t;

typedef struct {
    csilk_socket_t   fd;
    SSL*             ssl;
    nghttp2_session* session;

    uint8_t* send_buf;
    size_t   send_len;
    size_t   send_off;
    size_t   send_cap;

    h2_stream_slot_t slots[H2_E2E_MAX_STREAMS];
    int              in_flight;

    int       record_samples;
    uint64_t* phase_samples;
    size_t    phase_cap;
    size_t    phase_completed;
    int       had_error;
} h2_client_conn_t;

static int
set_nonblocking(csilk_socket_t fd)
{
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(fd, FIONBIO, &mode) == 0 ? 0 : -1;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return -1;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 ? 0 : -1;
#endif
}

static int
wait_socket(csilk_socket_t fd, int want_read, int want_write, int timeout_ms)
{
#ifdef _WIN32
    fd_set rfds, wfds;
    FD_ZERO(&rfds);
    FD_ZERO(&wfds);
    if (want_read) {
        FD_SET(fd, &rfds);
    }
    if (want_write) {
        FD_SET(fd, &wfds);
    }
    struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
    int            rc = select(0, want_read ? &rfds : NULL, want_write ? &wfds : NULL, NULL, &tv);
    return rc > 0 ? 0 : -1;
#else
    struct pollfd pfd = {
        .fd = fd,
        .events = (short)((want_read ? POLLIN : 0) | (want_write ? POLLOUT : 0)),
        .revents = 0,
    };
    int rc;
    do {
        rc = poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);
    if (rc <= 0 || (pfd.revents & (POLLERR | POLLNVAL))) {
        return -1;
    }
    return 0;
#endif
}

static int
client_on_header(nghttp2_session*     session,
                 const nghttp2_frame* frame,
                 const uint8_t*       name,
                 size_t               namelen,
                 const uint8_t*       value,
                 size_t               valuelen,
                 uint8_t              flags,
                 void*                user_data)
{
    (void)flags;
    (void)user_data;
    if (frame->hd.type != NGHTTP2_HEADERS || frame->headers.cat != NGHTTP2_HCAT_RESPONSE) {
        return 0;
    }
    h2_stream_slot_t* slot =
        (h2_stream_slot_t*)nghttp2_session_get_stream_user_data(session, frame->hd.stream_id);
    if (slot && namelen == 7 && memcmp(name, ":status", 7) == 0 && valuelen == 3 &&
        memcmp(value, "200", 3) == 0) {
        slot->status_ok = 1;
    }
    return 0;
}

static int
client_on_data_chunk(nghttp2_session* session,
                     uint8_t          flags,
                     int32_t          stream_id,
                     const uint8_t*   data,
                     size_t           len,
                     void*            user_data)
{
    (void)flags;
    (void)user_data;
    h2_stream_slot_t* slot =
        (h2_stream_slot_t*)nghttp2_session_get_stream_user_data(session, stream_id);
    if (slot && len > 0) {
        size_t avail = sizeof(slot->body) - slot->body_len;
        size_t copy = len < avail ? len : avail;
        if (copy > 0) {
            memcpy(slot->body + slot->body_len, data, copy);
        }
        slot->body_len += len;
    }
    return 0;
}

static int
client_on_stream_close(nghttp2_session* session,
                       int32_t          stream_id,
                       uint32_t         error_code,
                       void*            user_data)
{
    h2_client_conn_t* conn = (h2_client_conn_t*)user_data;
    h2_stream_slot_t* slot =
        (h2_stream_slot_t*)nghttp2_session_get_stream_user_data(session, stream_id);
    if (slot) {
        uint64_t lat = now_ns() - slot->start_ns;
        if (error_code == 0 && slot->status_ok && slot->body_len == 2 &&
            memcmp(slot->body, "ok", 2) == 0) {
            if (conn->record_samples && conn->phase_samples &&
                conn->phase_completed < conn->phase_cap) {
                conn->phase_samples[conn->phase_completed] = lat;
            }
            conn->phase_completed++;
        } else {
            conn->had_error = 1;
        }
        slot->in_use = 0;
        if (conn->in_flight > 0) {
            conn->in_flight--;
        }
    }
    return 0;
}

static int
send_buf_append(h2_client_conn_t* conn, const uint8_t* data, size_t len)
{
    if (len == 0) {
        return 0;
    }
    if (conn->send_off == conn->send_len) {
        conn->send_off = 0;
        conn->send_len = 0;
    } else if (conn->send_off > 0 && conn->send_len + len > conn->send_cap) {
        size_t rem = conn->send_len - conn->send_off;
        memmove(conn->send_buf, conn->send_buf + conn->send_off, rem);
        conn->send_off = 0;
        conn->send_len = rem;
    }

    if (conn->send_len + len > conn->send_cap) {
        size_t new_cap = conn->send_cap ? conn->send_cap * 2 : 65536;
        while (new_cap < conn->send_len + len) {
            new_cap *= 2;
        }
        uint8_t* nb = realloc(conn->send_buf, new_cap);
        if (!nb) {
            return -1;
        }
        conn->send_buf = nb;
        conn->send_cap = new_cap;
    }

    memcpy(conn->send_buf + conn->send_len, data, len);
    conn->send_len += len;
    return 0;
}

static int
drain_nghttp2_send(h2_client_conn_t* conn)
{
    for (;;) {
        const uint8_t* data = NULL;
        ssize_t        n = nghttp2_session_mem_send(conn->session, &data);
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            return 0;
        }
        if (send_buf_append(conn, data, (size_t)n) != 0) {
            return -1;
        }
    }
}

static int
flush_ssl_send(h2_client_conn_t* conn, int* want_read_out, int* want_write_out)
{
    while (conn->send_off < conn->send_len) {
        size_t rem = conn->send_len - conn->send_off;
        int    chunk = rem > 65536 ? 65536 : (int)rem;
        int    n = SSL_write(conn->ssl, conn->send_buf + conn->send_off, chunk);
        if (n > 0) {
            conn->send_off += (size_t)n;
            continue;
        }
        int err = SSL_get_error(conn->ssl, n);
        if (err == SSL_ERROR_WANT_WRITE) {
            *want_write_out = 1;
            return 0;
        }
        if (err == SSL_ERROR_WANT_READ) {
            *want_read_out = 1;
            return 0;
        }
        return -1;
    }
    conn->send_off = 0;
    conn->send_len = 0;
    return 0;
}

static int
pump_ssl_recv(h2_client_conn_t* conn, int* want_read_out, int* want_write_out)
{
    uint8_t rbuf[16384];
    for (;;) {
        int n = SSL_read(conn->ssl, rbuf, sizeof(rbuf));
        if (n > 0) {
            ssize_t rv = nghttp2_session_mem_recv(conn->session, rbuf, (size_t)n);
            if (rv < 0) {
                return -1;
            }
            continue;
        }
        int err = SSL_get_error(conn->ssl, n);
        if (err == SSL_ERROR_WANT_READ) {
            *want_read_out = 1;
            return 0;
        }
        if (err == SSL_ERROR_WANT_WRITE) {
            *want_write_out = 1;
            return 0;
        }
        return -1;
    }
}

static int
h2_conn_open(h2_client_conn_t* conn, SSL_CTX* ssl_ctx, int port)
{
    memset(conn, 0, sizeof(*conn));
    conn->fd = CSILK_INVALID_SOCKET;

    csilk_socket_t fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == CSILK_INVALID_SOCKET) {
        return -1;
    }
    int nodelay = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        csilk_close_socket(fd);
        return -1;
    }
    if (set_nonblocking(fd) != 0) {
        csilk_close_socket(fd);
        return -1;
    }
    conn->fd = fd;

    conn->ssl = SSL_new(ssl_ctx);
    if (!conn->ssl || SSL_set_fd(conn->ssl, (int)fd) != 1) {
        return -1;
    }
    SSL_set_connect_state(conn->ssl);

    for (;;) {
        int r = SSL_do_handshake(conn->ssl);
        if (r == 1) {
            break;
        }
        int err = SSL_get_error(conn->ssl, r);
        if (err == SSL_ERROR_WANT_READ) {
            if (wait_socket(fd, 1, 0, H2_E2E_TIMEOUT_MS) != 0) {
                return -1;
            }
        } else if (err == SSL_ERROR_WANT_WRITE) {
            if (wait_socket(fd, 0, 1, H2_E2E_TIMEOUT_MS) != 0) {
                return -1;
            }
        } else {
            return -1;
        }
    }

    const unsigned char* alpn = NULL;
    unsigned int         alpn_len = 0;
    SSL_get0_alpn_selected(conn->ssl, &alpn, &alpn_len);
    if (!alpn || alpn_len != 2 || memcmp(alpn, "h2", 2) != 0) {
        return -1;
    }

    nghttp2_session_callbacks* cbs = NULL;
    if (nghttp2_session_callbacks_new(&cbs) != 0) {
        return -1;
    }
    nghttp2_session_callbacks_set_on_header_callback(cbs, client_on_header);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(cbs, client_on_data_chunk);
    nghttp2_session_callbacks_set_on_stream_close_callback(cbs, client_on_stream_close);

    int rv = nghttp2_session_client_new(&conn->session, cbs, conn);
    nghttp2_session_callbacks_del(cbs);
    if (rv != 0) {
        return -1;
    }

    nghttp2_settings_entry iv[2] = {
        {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, H2_E2E_MAX_STREAMS},
        {NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE,    1024 * 1024       },
    };
    if (nghttp2_submit_settings(conn->session, NGHTTP2_FLAG_NONE, iv, 2) != 0) {
        return -1;
    }
    if (drain_nghttp2_send(conn) != 0) {
        return -1;
    }
    int wr = 0, ww = 0;
    if (flush_ssl_send(conn, &wr, &ww) != 0) {
        return -1;
    }
    return 0;
}

static void
h2_conn_close(h2_client_conn_t* conn)
{
    if (conn->session) {
        nghttp2_session_del(conn->session);
        conn->session = NULL;
    }
    if (conn->ssl) {
        SSL_free(conn->ssl);
        conn->ssl = NULL;
    }
    if (conn->fd != CSILK_INVALID_SOCKET) {
        csilk_close_socket(conn->fd);
        conn->fd = CSILK_INVALID_SOCKET;
    }
    free(conn->send_buf);
    conn->send_buf = NULL;
}

static h2_stream_slot_t*
alloc_stream_slot(h2_client_conn_t* conn)
{
    for (int i = 0; i < H2_E2E_MAX_STREAMS; i++) {
        if (!conn->slots[i].in_use) {
            conn->slots[i].in_use = 1;
            conn->slots[i].status_ok = 0;
            conn->slots[i].body_len = 0;
            conn->slots[i].start_ns = now_ns();
            return &conn->slots[i];
        }
    }
    return NULL;
}

static int
run_h2_phase(h2_client_conn_t* conn,
             size_t            target_requests,
             int               streams_per_conn,
             int               record_samples,
             uint64_t*         samples,
             size_t            sample_cap,
             size_t*           completed_out)
{
    static const nghttp2_nv req_nva[] = {
        {(uint8_t*)":method",    (uint8_t*)"GET",       7,  3, NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":path",      (uint8_t*)"/health",   5,  7, NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":scheme",    (uint8_t*)"https",     7,  5, NGHTTP2_NV_FLAG_NONE},
        {(uint8_t*)":authority", (uint8_t*)"localhost", 10, 9, NGHTTP2_NV_FLAG_NONE},
    };

    conn->record_samples = record_samples;
    conn->phase_samples = samples;
    conn->phase_cap = sample_cap;
    conn->phase_completed = 0;
    conn->had_error = 0;

    size_t submitted = 0;
    while (conn->phase_completed < target_requests && !conn->had_error) {
        while (submitted < target_requests && conn->in_flight < streams_per_conn) {
            h2_stream_slot_t* slot = alloc_stream_slot(conn);
            if (!slot) {
                conn->had_error = 1;
                break;
            }
            int32_t sid = nghttp2_submit_request(
                conn->session, NULL, req_nva, sizeof(req_nva) / sizeof(req_nva[0]), NULL, slot);
            if (sid < 0) {
                slot->in_use = 0;
                conn->had_error = 1;
                break;
            }
            conn->in_flight++;
            submitted++;
        }

        if (drain_nghttp2_send(conn) != 0) {
            conn->had_error = 1;
            break;
        }

        int want_read = 0;
        int want_write = 0;
        if (flush_ssl_send(conn, &want_read, &want_write) != 0) {
            conn->had_error = 1;
            break;
        }
        if (pump_ssl_recv(conn, &want_read, &want_write) != 0) {
            conn->had_error = 1;
            break;
        }
        if (drain_nghttp2_send(conn) != 0) {
            conn->had_error = 1;
            break;
        }
        if (flush_ssl_send(conn, &want_read, &want_write) != 0) {
            conn->had_error = 1;
            break;
        }

        if (conn->phase_completed >= target_requests || conn->had_error) {
            break;
        }

        if (submitted < target_requests && conn->in_flight < streams_per_conn) {
            continue;
        }

        int poll_read = want_read || conn->in_flight > 0;
        int poll_write = want_write || (conn->send_off < conn->send_len);
        if ((poll_read || poll_write) &&
            wait_socket(conn->fd, poll_read, poll_write, H2_E2E_TIMEOUT_MS) != 0) {
            conn->had_error = 1;
            break;
        }
    }

    *completed_out = conn->phase_completed;
    return conn->had_error ? -1 : 0;
}

typedef struct {
    int              id;
    int              port;
    int              streams_per_conn;
    SSL_CTX*         ssl_ctx;
    csilk_barrier_t* barrier;
    uint64_t*        samples;
    size_t           round_completed[H2_E2E_ROUNDS];
    size_t           warmup_completed;
} client_args_t;

static void*
client_main(void* raw_args)
{
    client_args_t*   args = raw_args;
    h2_client_conn_t conn;
    int              ok = (h2_conn_open(&conn, args->ssl_ctx, args->port) == 0);

    if (ok) {
        size_t wdone = 0;
        if (run_h2_phase(
                &conn, H2_E2E_WARMUP_REQUESTS, args->streams_per_conn, 0, NULL, 0, &wdone) != 0) {
            ok = 0;
        }
        args->warmup_completed = wdone;
    }

    /* Warmup complete barrier */
    csilk_barrier_wait(args->barrier);

    for (int round = 0; round < H2_E2E_ROUNDS; round++) {
        /* Round start gate */
        csilk_barrier_wait(args->barrier);

        size_t round_offset = (size_t)round * H2_E2E_CLIENTS * H2_E2E_REQUESTS_PER_CLIENT +
                              (size_t)args->id * H2_E2E_REQUESTS_PER_CLIENT;
        size_t done = 0;
        if (ok) {
            if (run_h2_phase(&conn,
                             H2_E2E_REQUESTS_PER_CLIENT,
                             args->streams_per_conn,
                             1,
                             args->samples + round_offset,
                             H2_E2E_REQUESTS_PER_CLIENT,
                             &done) != 0) {
                ok = 0;
            }
        }
        args->round_completed[round] = done;

        /* Round end gate */
        csilk_barrier_wait(args->barrier);
    }

    h2_conn_close(&conn);
    return NULL;
}

static int
compare_u64(const void* left, const void* right)
{
    const uint64_t a = *(const uint64_t*)left;
    const uint64_t b = *(const uint64_t*)right;
    return (a > b) - (a < b);
}

static uint64_t
percentile_u64(uint64_t* values, size_t count, size_t numerator, size_t denominator)
{
    if (count == 0) {
        return 0;
    }
    qsort(values, count, sizeof(values[0]), compare_u64);
    size_t index = (count - 1) * numerator / denominator;
    return values[index];
}

static double
mean_double(const double* values, size_t count)
{
    double sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        sum += values[i];
    }
    return sum / (double)count;
}

static double
confidence95_half_width(const double* values, size_t count, double mean)
{
    if (count < 2) {
        return 0.0;
    }
    double sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        double delta = values[i] - mean;
        sum += delta * delta;
    }
    double standard_error = sqrt(sum / (double)(count - 1)) / sqrt((double)count);
    return 2.7764451051977987 * standard_error;
}

static SSL_CTX*
create_client_ssl_ctx(void)
{
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        return NULL;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    if (SSL_CTX_set_alpn_protos(ctx, (const unsigned char*)"\x02h2", 3) != 0) {
        SSL_CTX_free(ctx);
        return NULL;
    }
    return ctx;
}

static int
run_h2_benchmark(int workers, int streams_per_conn, int port, SSL_CTX* ssl_ctx)
{
    atomic_store_explicit(&g_server_ready, 0, memory_order_release);
    g_server = NULL;
    server_args_t server_args = {.port = port, .workers = workers};
    pthread_t     server_thread;
    assert(pthread_create(&server_thread, NULL, server_main, &server_args) == 0);
    for (int i = 0; i < 1000 && atomic_load_explicit(&g_server_ready, memory_order_acquire) == 0;
         i++) {
        csilk_sleep_ms(10);
    }
    assert(atomic_load_explicit(&g_server_ready, memory_order_acquire) == 1);

    uint64_t* samples = calloc(H2_E2E_TOTAL_SAMPLES, sizeof(*samples));
    assert(samples != NULL);

    csilk_barrier_t* barrier = calloc(1, sizeof(csilk_barrier_t));
    assert(barrier != NULL);
    assert(csilk_barrier_init(barrier, (unsigned int)(H2_E2E_CLIENTS + 1)) == 0);

    pthread_t     clients[H2_E2E_CLIENTS];
    client_args_t client_args[H2_E2E_CLIENTS];
    for (int i = 0; i < H2_E2E_CLIENTS; i++) {
        client_args[i] = (client_args_t){
            .id = i,
            .port = port,
            .streams_per_conn = streams_per_conn,
            .ssl_ctx = ssl_ctx,
            .barrier = barrier,
            .samples = samples,
            .warmup_completed = 0,
        };
        memset(client_args[i].round_completed, 0, sizeof(client_args[i].round_completed));
        assert(pthread_create(&clients[i], NULL, client_main, &client_args[i]) == 0);
    }

    /* Warmup complete gate */
    csilk_barrier_wait(barrier);

    size_t warmup_completed = 0;
    for (int i = 0; i < H2_E2E_CLIENTS; i++) {
        warmup_completed += client_args[i].warmup_completed;
    }
    double warmup_ratio =
        (double)warmup_completed / (double)(H2_E2E_CLIENTS * H2_E2E_WARMUP_REQUESTS);

    double   round_qps[H2_E2E_ROUNDS];
    size_t   completed = 0;
    uint64_t elapsed = 0;

    for (int round = 0; round < H2_E2E_ROUNDS; round++) {
        csilk_barrier_wait(barrier);
        uint64_t round_start = now_ns();

        csilk_barrier_wait(barrier);
        uint64_t round_end = now_ns();
        elapsed += (round_end - round_start);

        size_t    round_offset = (size_t)round * H2_E2E_CLIENTS * H2_E2E_REQUESTS_PER_CLIENT;
        size_t    round_completed = 0;
        uint64_t* compact = samples + completed;
        for (int i = 0; i < H2_E2E_CLIENTS; i++) {
            size_t c_done = client_args[i].round_completed[round];
            size_t src_off = round_offset + (size_t)i * H2_E2E_REQUESTS_PER_CLIENT;
            if (c_done > 0 && completed + round_completed != src_off) {
                memmove(compact + round_completed, samples + src_off, c_done * sizeof(uint64_t));
            }
            round_completed += c_done;
        }
        round_qps[round] =
            (double)round_completed * 1000000000.0 / (double)(round_end - round_start);
        completed += round_completed;
    }

    for (int i = 0; i < H2_E2E_CLIENTS; i++) {
        pthread_join(clients[i], NULL);
    }
    csilk_barrier_destroy(barrier);
    free(barrier);

    csilk_server_stop(g_server);
    pthread_join(server_thread, NULL);

    if (warmup_ratio < H2_E2E_MIN_COMPLETION_RATIO) {
        fprintf(stderr,
                "HTTP2_E2E workers=%d streams=%d warmup FAILED: %.2f < %.2f\n",
                workers,
                streams_per_conn,
                warmup_ratio,
                H2_E2E_MIN_COMPLETION_RATIO);
        free(samples);
        return 1;
    }

    double completion_ratio = (double)completed / (double)H2_E2E_TOTAL_SAMPLES;
    if (completion_ratio < H2_E2E_MIN_COMPLETION_RATIO) {
        fprintf(stderr,
                "HTTP2_E2E workers=%d streams=%d FAILED: %.2f < %.2f (%zu/%zu)\n",
                workers,
                streams_per_conn,
                completion_ratio,
                H2_E2E_MIN_COMPLETION_RATIO,
                completed,
                H2_E2E_TOTAL_SAMPLES);
        free(samples);
        return 1;
    }

    uint64_t p50 = percentile_u64(samples, completed, 50, 100);
    uint64_t p95 = percentile_u64(samples, completed, 95, 100);
    uint64_t p99 = percentile_u64(samples, completed, 99, 100);
    double   mean_qps = mean_double(round_qps, H2_E2E_ROUNDS);
    double   qps_ci = confidence95_half_width(round_qps, H2_E2E_ROUNDS, mean_qps);

    printf("HTTP2_E2E workers=%d clients=%d streams_per_conn=%d rounds=%d requests=%zu "
           "qps=%.2f qps_ci95=+/-%.2f p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64
           " errors=%zu elapsed_ns=%" PRIu64 "\n",
           workers,
           H2_E2E_CLIENTS,
           streams_per_conn,
           H2_E2E_ROUNDS,
           completed,
           mean_qps,
           qps_ci,
           p50,
           p95,
           p99,
           H2_E2E_TOTAL_SAMPLES - completed,
           elapsed);

    free(samples);
    return 0;
}

int
main(void)
{
    assert(csilk_winsock_init() == 0);
    csilk_test_ignore_sigpipe();
    if (locate_test_certs() != 0) {
        fprintf(stderr, "Error: tests/test_cert.pem or tests/test_key.pem not found\n");
        return 1;
    }

    SSL_CTX* client_ssl_ctx = create_client_ssl_ctx();
    assert(client_ssl_ctx != NULL);

#ifndef _WIN32
    alarm(180);
#endif

    typedef struct {
        int workers;
        int streams_per_conn;
    } h2_case_t;

    const h2_case_t cases[] = {
        {1, 16                },
        {2, 16                },
        {4, 16                },
        {8, 16                },
        {8, 1                 },
        {8, 8                 },
        {8, H2_E2E_MAX_STREAMS},
    };
    const size_t ncases = sizeof(cases) / sizeof(cases[0]);
    int          any_failed = 0;

    for (size_t i = 0; i < ncases; i++) {
        /* Skip duplicate (8, 16) when H2_E2E_MAX_STREAMS == 16 (sanitizer/Win32 mode) */
        if (i == ncases - 1 && cases[i].streams_per_conn == 16) {
            continue;
        }
        int port = csilk_test_pick_localhost_port();
        if (port < 0) {
            fprintf(stderr, "Error: failed to allocate a free loopback port\n");
            any_failed = 1;
            break;
        }
        if (run_h2_benchmark(cases[i].workers, cases[i].streams_per_conn, port, client_ssl_ctx) !=
            0) {
            any_failed = 1;
        }
    }

    SSL_CTX_free(client_ssl_ctx);
    return any_failed;
}
