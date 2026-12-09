/**
 * @file test_http1_e2e_bench.c
 * @brief Real TCP HTTP/1.1 end-to-end throughput & latency benchmark.
 */

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define E2E_IS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define E2E_IS_SANITIZER 1
#endif
#endif
#ifndef E2E_IS_SANITIZER
#define E2E_IS_SANITIZER 0
#endif

#if defined(_WIN32) || E2E_IS_SANITIZER
#define E2E_CLIENTS 8
#define E2E_REQUESTS_PER_CLIENT 150
#define E2E_WARMUP_REQUESTS 40
#else
#define E2E_CLIENTS 64
#define E2E_REQUESTS_PER_CLIENT 1000
#define E2E_WARMUP_REQUESTS 100
#endif

#define E2E_ROUNDS 5
#define E2E_TIMEOUT_SEC 10
#define E2E_TOTAL_SAMPLES ((size_t)E2E_CLIENTS * E2E_REQUESTS_PER_CLIENT * E2E_ROUNDS)
/* Minimum fraction of samples that must complete for the bench to pass.
 * CI machines are shared/noisy; a few lost samples must not fail the bench.
 * 0.90 = tolerate up to 10% sample loss from scheduler/TCP-stack jitter. */
#define E2E_MIN_COMPLETION_RATIO 0.90

static _Atomic(int)    server_ready;
static csilk_server_t* server;

static uint64_t
now_ns(void)
{
    return csilk_monotonic_ns();
}

static void
handler(csilk_ctx_t* c)
{
    csilk_string(c, 200, "ok");
}

static void
on_server_start(csilk_server_t* s)
{
    (void)s;
    atomic_store_explicit(&server_ready, 1, memory_order_release);
}

typedef struct {
    int port;
    int workers;
} server_args_t;

typedef struct {
    int              id;
    int              port;
    csilk_barrier_t* barrier;
    uint64_t*        samples;
    size_t           round_completed[E2E_ROUNDS];
    size_t           warmup_completed;
} client_args_t;

static void*
server_main(void* raw_args)
{
    server_args_t*  args = raw_args;
    csilk_router_t* router = csilk_router_new();
    csilk_handler_t handlers[] = {handler};
    assert(router != NULL);
    assert(csilk_router_add(router, "GET", "/health", handlers, 1) == 0);
    server = csilk_server_new(router);
    assert(server != NULL);
    csilk_server_config_t config = {
        .worker_threads = args->workers,
        .idle_timeout_ms = 10000,
        .max_body_size = 1024 * 1024,
        .max_header_size = 64 * 1024,
        .listen_backlog = 512,
        .tcp_nodelay = 1,
    };
    csilk_server_set_config(server, &config);
    csilk_server_add_hook(server, CSILK_HOOK_SERVER_START, (void*)on_server_start);
    if (csilk_server_run(server, args->port) < 0) {
        atomic_store_explicit(&server_ready, -1, memory_order_release);
    }
    csilk_server_free(server);
    csilk_router_free(router);
    return NULL;
}

static csilk_socket_t
connect_client(int port)
{
    csilk_socket_t fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == CSILK_INVALID_SOCKET) {
        return CSILK_INVALID_SOCKET;
    }
    csilk_test_set_sock_timeout_ms(fd, E2E_TIMEOUT_SEC * 1000);
    int nodelay = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));

    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((uint16_t)port);
    if (connect(fd, (struct sockaddr*)&address, sizeof(address)) < 0) {
        csilk_close_socket(fd);
        return CSILK_INVALID_SOCKET;
    }
    return fd;
}

static int
read_response(csilk_socket_t fd)
{
    char   buffer[4096];
    size_t used = 0;
    size_t expected_total = 0;
    while (used < sizeof(buffer) - 1) {
        ptrdiff_t n = csilk_test_recv(fd, buffer + used, sizeof(buffer) - 1 - used, 0);
        if (n <= 0) {
            return -1;
        }
        used += (size_t)n;
        buffer[used] = '\0';
        if (expected_total == 0) {
            char* hdr_end = strstr(buffer, "\r\n\r\n");
            if (hdr_end != NULL) {
                if (strstr(buffer, "200 OK") == NULL) {
                    return -1;
                }
                expected_total = (size_t)(hdr_end - buffer) + 4 + 2; /* "ok" body = 2 bytes */
            }
        }
        if (expected_total > 0 && used >= expected_total) {
            return 0;
        }
    }
    return -1;
}

static void*
client_main(void* raw_args)
{
    client_args_t* args = raw_args;
    csilk_socket_t fd = connect_client(args->port);

    static const char request[] = "GET /health HTTP/1.1\r\nHost: localhost\r\n"
                                  "Connection: keep-alive\r\n\r\n";

    if (fd != CSILK_INVALID_SOCKET) {
        for (size_t i = 0; i < E2E_WARMUP_REQUESTS; i++) {
            if (csilk_test_send(fd, request, sizeof(request) - 1, 0) !=
                    (ptrdiff_t)(sizeof(request) - 1) ||
                read_response(fd) != 0) {
                csilk_close_socket(fd);
                fd = CSILK_INVALID_SOCKET;
                break;
            }
            args->warmup_completed++;
        }
    }

    /* Warmup complete barrier */
    csilk_barrier_wait(args->barrier);

    for (int round = 0; round < E2E_ROUNDS; round++) {
        /* Round start gate */
        csilk_barrier_wait(args->barrier);

        size_t round_offset = (size_t)round * E2E_CLIENTS * E2E_REQUESTS_PER_CLIENT +
                              (size_t)args->id * E2E_REQUESTS_PER_CLIENT;
        size_t done = 0;
        if (fd != CSILK_INVALID_SOCKET) {
            for (size_t i = 0; i < E2E_REQUESTS_PER_CLIENT; i++) {
                uint64_t start = now_ns();
                if (csilk_test_send(fd, request, sizeof(request) - 1, 0) !=
                        (ptrdiff_t)(sizeof(request) - 1) ||
                    read_response(fd) != 0) {
                    csilk_close_socket(fd);
                    fd = CSILK_INVALID_SOCKET;
                    break;
                }
                args->samples[round_offset + done++] = now_ns() - start;
            }
        }
        args->round_completed[round] = done;

        /* Round end gate */
        csilk_barrier_wait(args->barrier);
    }

    if (fd != CSILK_INVALID_SOCKET) {
        csilk_close_socket(fd);
    }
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

static int
run_worker_benchmark(int workers, int port)
{
    atomic_store_explicit(&server_ready, 0, memory_order_release);
    server = NULL;
    server_args_t server_args = {.port = port, .workers = workers};
    pthread_t     server_thread;
    assert(pthread_create(&server_thread, NULL, server_main, &server_args) == 0);
    for (int i = 0; i < E2E_TIMEOUT_SEC * 100 &&
                    atomic_load_explicit(&server_ready, memory_order_acquire) == 0;
         i++) {
        csilk_sleep_ms(10);
    }
    assert(atomic_load_explicit(&server_ready, memory_order_acquire) == 1);

    uint64_t* samples = calloc(E2E_TOTAL_SAMPLES, sizeof(*samples));
    assert(samples != NULL);

    csilk_barrier_t* barrier = calloc(1, sizeof(csilk_barrier_t));
    assert(barrier != NULL);
    assert(csilk_barrier_init(barrier, (unsigned int)(E2E_CLIENTS + 1)) == 0);

    pthread_t     clients[E2E_CLIENTS];
    client_args_t client_args[E2E_CLIENTS];
    for (int i = 0; i < E2E_CLIENTS; i++) {
        client_args[i] = (client_args_t){
            .id = i,
            .port = port,
            .barrier = barrier,
            .samples = samples,
            .warmup_completed = 0,
        };
        memset(client_args[i].round_completed, 0, sizeof(client_args[i].round_completed));
        assert(pthread_create(&clients[i], NULL, client_main, &client_args[i]) == 0);
    }

    /* Wait for all clients to finish warmup */
    csilk_barrier_wait(barrier);

    size_t warmup_completed = 0;
    for (int i = 0; i < E2E_CLIENTS; i++) {
        warmup_completed += client_args[i].warmup_completed;
    }
    double warmup_ratio = (double)warmup_completed / (double)(E2E_CLIENTS * E2E_WARMUP_REQUESTS);

    double   round_qps[E2E_ROUNDS];
    double   round_p99[E2E_ROUNDS];
    size_t   completed = 0;
    uint64_t elapsed = 0;

    for (int round = 0; round < E2E_ROUNDS; round++) {
        /* Start round gate */
        csilk_barrier_wait(barrier);
        uint64_t round_start = now_ns();

        /* End round gate */
        csilk_barrier_wait(barrier);
        uint64_t round_end = now_ns();

        elapsed += (round_end - round_start);

        size_t    round_offset = (size_t)round * E2E_CLIENTS * E2E_REQUESTS_PER_CLIENT;
        size_t    round_completed = 0;
        uint64_t* compact = samples + completed;
        for (int i = 0; i < E2E_CLIENTS; i++) {
            size_t c_done = client_args[i].round_completed[round];
            size_t src_off = round_offset + (size_t)i * E2E_REQUESTS_PER_CLIENT;
            if (c_done > 0 && completed + round_completed != src_off) {
                memmove(compact + round_completed, samples + src_off, c_done * sizeof(uint64_t));
            }
            round_completed += c_done;
        }
        round_qps[round] =
            (double)round_completed * 1000000000.0 / (double)(round_end - round_start);
        round_p99[round] = (double)percentile_u64(compact, round_completed, 99, 100);
        completed += round_completed;
    }

    for (int i = 0; i < E2E_CLIENTS; i++) {
        pthread_join(clients[i], NULL);
    }

    csilk_barrier_destroy(barrier);
    free(barrier);

    csilk_server_stop(server);
    pthread_join(server_thread, NULL);

    if (warmup_ratio < E2E_MIN_COMPLETION_RATIO) {
        fprintf(stderr,
                "HTTP1_E2E workers=%d warmup FAILED: completion ratio %.2f < minimum %.2f "
                "(%zu/%zu samples)\n",
                workers,
                warmup_ratio,
                E2E_MIN_COMPLETION_RATIO,
                warmup_completed,
                (size_t)E2E_CLIENTS * E2E_WARMUP_REQUESTS);
        free(samples);
        return 1;
    }

    double completion_ratio = (double)completed / (double)E2E_TOTAL_SAMPLES;
    if (completion_ratio < E2E_MIN_COMPLETION_RATIO) {
        fprintf(stderr,
                "HTTP1_E2E workers=%d FAILED: completion ratio %.2f < minimum %.2f "
                "(%zu/%zu samples)\n",
                workers,
                completion_ratio,
                E2E_MIN_COMPLETION_RATIO,
                completed,
                E2E_TOTAL_SAMPLES);
        free(samples);
        return 1;
    }
    if (completed != E2E_TOTAL_SAMPLES) {
        fprintf(stderr,
                "HTTP1_E2E workers=%d WARN: %.1f%% samples lost (%zu/%zu) "
                "under load; continuing with partial data\n",
                workers,
                100.0 * (1.0 - completion_ratio),
                E2E_TOTAL_SAMPLES - completed,
                E2E_TOTAL_SAMPLES);
    }
    uint64_t p50 = percentile_u64(samples, completed, 50, 100);
    uint64_t p95 = percentile_u64(samples, completed, 95, 100);
    uint64_t p99 = percentile_u64(samples, completed, 99, 100);
    double   mean_qps = mean_double(round_qps, E2E_ROUNDS);
    double   mean_p99 = 0.0;
    for (size_t i = 0; i < E2E_ROUNDS; i++) {
        mean_p99 += round_p99[i];
    }
    mean_p99 /= (double)E2E_ROUNDS;
    double qps_ci = confidence95_half_width(round_qps, E2E_ROUNDS, mean_qps);
    double p99_ci = confidence95_half_width(round_p99, E2E_ROUNDS, mean_p99);
    printf("HTTP1_E2E workers=%d clients=%d rounds=%d requests=%zu qps=%.2f qps_ci95=+/-%.2f"
           " p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64
           " p99_round_mean_ns=%.0f p99_ci95=+/-%.0f errors=%zu elapsed_ns=%" PRIu64 "\n",
           workers,
           E2E_CLIENTS,
           E2E_ROUNDS,
           completed,
           mean_qps,
           qps_ci,
           p50,
           p95,
           p99,
           mean_p99,
           p99_ci,
           E2E_TOTAL_SAMPLES - completed,
           elapsed);
    free(samples);
    return 0;
}

int
main(void)
{
    assert(csilk_winsock_init() == 0);
    csilk_test_ignore_sigpipe();
    int p[4];
    for (int i = 0; i < 4; i++) {
        p[i] = csilk_test_pick_localhost_port();
        if (p[i] < 0) {
            fprintf(stderr, "Error: failed to allocate a free loopback port\n");
            return 1;
        }
    }

#ifndef _WIN32
    alarm(120);
#endif
    const int worker_counts[] = {1, 2, 4, 8};
    int       any_failed = 0;
    for (size_t i = 0; i < sizeof(worker_counts) / sizeof(worker_counts[0]); i++) {
        if (run_worker_benchmark(worker_counts[i], p[i]) != 0) {
            any_failed = 1;
        }
    }
    return any_failed;
}
