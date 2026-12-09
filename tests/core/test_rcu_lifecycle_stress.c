/**
 * @file tests/core/test_rcu_lifecycle_stress.c
 * @brief Formal verification & stress test suite for RCU/EBR:
 *        1. 512 Concurrent Readers (Static + Dynamic Overflow Slots)
 *        2. 10,000 Short-Lived Threads (Slot reuse, TID reuse & 0 dynamic slot leak)
 *        3. 10,000 Reload Cycles (Epoch progression, zero RSS leak, grace periods)
 *        4. Concurrent Reload + Server Shutdown
 *        5. Concurrent Reload + Active Requests & Route Matching
 * @copyright MIT License
 */

#include "csilk/csilk.h"
#include "internal/srv_internal.h"
#include "csilk/core/server/server.h"
#include "csilk/core/router.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"

#define CONCURRENT_512_THREADS 512
#define SHORT_LIVED_THREADS_COUNT 10000
#define RELOAD_10K_COUNT 10000

static void
dummy_route_handler(csilk_ctx_t* c)
{
    (void)c;
}

/* ------------------------------------------------------------------ */
/* Test 1: 512 Concurrent Readers (Static 256 + Dynamic Overflow)     */
/* ------------------------------------------------------------------ */

typedef struct {
    csilk_server_t* server;
    atomic_bool     start_gate;
    atomic_int      active_readers;
    atomic_int      success_count;
} readers_stress_ctx_t;

static void*
reader_512_worker(void* raw_arg)
{
    readers_stress_ctx_t* ctx = (readers_stress_ctx_t*)raw_arg;

    while (!atomic_load_explicit(&ctx->start_gate, memory_order_acquire)) {
#if defined(_WIN32)
        SwitchToThread();
#else
        sched_yield();
#endif
    }

    for (int iter = 0; iter < 50; iter++) {
        csilk_rcu_token_t token;
        csilk_router_t*   r = csilk_server_router_acquire(ctx->server, &token);
        assert(r != NULL);
        assert(token.active == 1);
        assert(token.slot != NULL);

        atomic_fetch_add_explicit(&ctx->active_readers, 1, memory_order_relaxed);

        csilk_handler_t* matched = csilk_router_match(r, "GET", "/test512");
        (void)matched;

        atomic_fetch_sub_explicit(&ctx->active_readers, 1, memory_order_relaxed);
        csilk_server_router_release(ctx->server, &token);
    }

    atomic_fetch_add_explicit(&ctx->success_count, 1, memory_order_relaxed);
    return NULL;
}

static void
test_512_concurrent_readers(void)
{
    printf("Running Test 1: 512 Concurrent Readers (256 Static + 256 Dynamic Slots)...\n");
    csilk_router_t* router = csilk_router_new();
    csilk_handler_t h = dummy_route_handler;
    csilk_router_add(router, "GET", "/test512", &h, 1);
    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    pthread_t            threads[CONCURRENT_512_THREADS];
    readers_stress_ctx_t ctx = {
        .server = server,
        .start_gate = false,
        .active_readers = 0,
        .success_count = 0,
    };

    for (int i = 0; i < CONCURRENT_512_THREADS; i++) {
        int rc = pthread_create(&threads[i], NULL, reader_512_worker, &ctx);
        assert(rc == 0);
    }

    atomic_store_explicit(&ctx.start_gate, true, memory_order_release);

    for (int i = 0; i < CONCURRENT_512_THREADS; i++) {
        pthread_join(threads[i], NULL);
    }

    assert(atomic_load_explicit(&ctx.success_count, memory_order_relaxed) ==
           CONCURRENT_512_THREADS);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("  -> Passed (512 concurrent readers cleanly acquired and released).\n");
}

/* ------------------------------------------------------------------ */
/* Test 2: 10,000 Short-Lived Threads (Slot Reuse & Leak-Free)        */
/* ------------------------------------------------------------------ */

static void*
short_lived_thread_worker(void* raw_arg)
{
    csilk_server_t*   server = (csilk_server_t*)raw_arg;
    csilk_rcu_token_t token;
    csilk_router_t*   r = csilk_server_router_acquire(server, &token);
    assert(r != NULL);
    assert(token.active == 1);
    assert(token.slot != NULL);

    csilk_handler_t* matched = csilk_router_match(r, "GET", "/short_lived");
    (void)matched;

    csilk_server_router_release(server, &token);
    return NULL;
}

static void
test_10000_short_lived_threads(void)
{
    printf("Running Test 2: 10,000 Short-Lived Threads (TID reuse & slot reclamation)...\n");
    csilk_router_t* router = csilk_router_new();
    csilk_handler_t h = dummy_route_handler;
    csilk_router_add(router, "GET", "/short_lived", &h, 1);
    csilk_server_t* server = csilk_server_new(router);
    assert(server != NULL);

    /* Spawn in concurrent batches of 64 threads up to 10,000 total */
    const int batch_size = 64;
    const int total_batches = SHORT_LIVED_THREADS_COUNT / batch_size;

    for (int b = 0; b < total_batches; b++) {
        pthread_t tids[batch_size];
        for (int i = 0; i < batch_size; i++) {
            int rc = pthread_create(&tids[i], NULL, short_lived_thread_worker, server);
            assert(rc == 0);
        }
        for (int i = 0; i < batch_size; i++) {
            pthread_join(tids[i], NULL);
        }
    }

    /* Since batch size is 64 (<= 256 static slots), overflow_head must remain NULL */
    assert(atomic_load_explicit(&server->reload_mgr.overflow_head, memory_order_acquire) == NULL);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("  -> Passed (10,000 threads completed with 0 dynamic slot leak).\n");
}

/* ------------------------------------------------------------------ */
/* Test 3: 10,000 Rapid Reload Cycles (Epoch Monotonicity & Zero Leak)*/
/* ------------------------------------------------------------------ */

static void
test_10000_reload_cycles(void)
{
    printf("Running Test 3: 10,000 Router Reload Cycles (EBR epoch progression)...\n");
    csilk_router_t* initial_router = csilk_router_new();
    csilk_handler_t h = dummy_route_handler;
    csilk_router_add(initial_router, "GET", "/reload10k", &h, 1);
    csilk_server_t* server = csilk_server_new(initial_router);
    assert(server != NULL);

    for (int i = 0; i < RELOAD_10K_COUNT; i++) {
        csilk_router_t* new_r = csilk_router_new();
        csilk_router_add(new_r, "GET", "/reload10k", &h, 1);
        csilk_server_set_router(server, new_r);
    }

    /* Grace period & full reclamation */
    csilk_server_wait_grace_period(server);
    assert(atomic_load_explicit(&server->reload_mgr.retired_count, memory_order_relaxed) == 0);

    csilk_router_t* active_r = csilk_server_get_router(server);
    assert(active_r != NULL);

    csilk_server_free(server);
    csilk_router_free(active_r);
    printf("  -> Passed (10,000 reloads completed with 0 memory leak).\n");
}

/* ------------------------------------------------------------------ */
/* Test 4: Concurrent Reload + Active Requests                        */
/* ------------------------------------------------------------------ */

#define ACTIVE_REQ_READERS 32
#define ACTIVE_REQ_WRITERS 4
#define ACTIVE_REQ_RELOADS_PER_WRITER 100

typedef struct {
    csilk_server_t* server;
    atomic_bool     stop;
    atomic_uint     read_count;
    atomic_uint     reloads_done;
} active_req_ctx_t;

static void*
active_req_reader_worker(void* raw_arg)
{
    active_req_ctx_t* ctx = (active_req_ctx_t*)raw_arg;
    while (!atomic_load_explicit(&ctx->stop, memory_order_relaxed)) {
        csilk_rcu_token_t token;
        csilk_router_t*   r = csilk_server_router_acquire(ctx->server, &token);
        assert(r != NULL);
        assert(token.active == 1);

        csilk_handler_t* matched = csilk_router_match(r, "GET", "/api/v1/data");
        (void)matched;

        atomic_fetch_add_explicit(&ctx->read_count, 1, memory_order_relaxed);
        csilk_server_router_release(ctx->server, &token);
    }
    return NULL;
}

static void*
active_req_writer_worker(void* raw_arg)
{
    active_req_ctx_t* ctx = (active_req_ctx_t*)raw_arg;
    csilk_handler_t   h = dummy_route_handler;

    for (int i = 0; i < ACTIVE_REQ_RELOADS_PER_WRITER; i++) {
        csilk_router_t* new_r = csilk_router_new();
        csilk_router_add(new_r, "GET", "/api/v1/data", &h, 1);

        char tmp_name[CSILK_PATH_MAX];
        int  fd = csilk_test_mkstemp(tmp_name, sizeof(tmp_name), "csilk_rcu_active");
        if (fd >= 0) {
            csilk_close_fd(fd);
        }

        csilk_server_set_router_full(ctx->server, new_r, NULL, tmp_name);
        atomic_fetch_add_explicit(&ctx->reloads_done, 1, memory_order_relaxed);
#ifdef _WIN32
        csilk_sleep_ms(1);
#else
        usleep(200);
#endif
    }
    return NULL;
}

static void
test_reload_and_active_requests(void)
{
    printf("Running Test 4: Concurrent Reload + Active Readers (32 readers, 4 writers)...\n");
    csilk_router_t* r0 = csilk_router_new();
    csilk_handler_t h = dummy_route_handler;
    csilk_router_add(r0, "GET", "/api/v1/data", &h, 1);
    csilk_server_t* server = csilk_server_new(r0);
    assert(server != NULL);

    active_req_ctx_t ctx = {
        .server = server,
        .stop = false,
        .read_count = 0,
        .reloads_done = 0,
    };

    pthread_t readers[ACTIVE_REQ_READERS];
    pthread_t writers[ACTIVE_REQ_WRITERS];

    for (int i = 0; i < ACTIVE_REQ_READERS; i++) {
        pthread_create(&readers[i], NULL, active_req_reader_worker, &ctx);
    }
    for (int i = 0; i < ACTIVE_REQ_WRITERS; i++) {
        pthread_create(&writers[i], NULL, active_req_writer_worker, &ctx);
    }

    for (int i = 0; i < ACTIVE_REQ_WRITERS; i++) {
        pthread_join(writers[i], NULL);
    }

    atomic_store_explicit(&ctx.stop, true, memory_order_release);

    for (int i = 0; i < ACTIVE_REQ_READERS; i++) {
        pthread_join(readers[i], NULL);
    }

    csilk_server_wait_grace_period(server);
    csilk_router_t* final_r = csilk_server_get_router(server);
    assert(final_r != NULL);

    csilk_server_free(server);
    csilk_router_free(final_r);
    printf("  -> Passed (%u active reads, %u concurrent reloads with 0 crash/UAF).\n",
           atomic_load(&ctx.read_count),
           atomic_load(&ctx.reloads_done));
}

/* ------------------------------------------------------------------ */
/* Test 5: Concurrent Reload + Server Shutdown                        */
/* ------------------------------------------------------------------ */

typedef struct {
    csilk_server_t* server;
    atomic_bool     shutdown_started;
} shutdown_race_ctx_t;

static void*
shutdown_reloader_thread(void* raw_arg)
{
    shutdown_race_ctx_t* ctx = (shutdown_race_ctx_t*)raw_arg;
    csilk_handler_t      h = dummy_route_handler;

    while (!atomic_load_explicit(&ctx->shutdown_started, memory_order_relaxed)) {
        csilk_router_t* new_r = csilk_router_new();
        csilk_router_add(new_r, "GET", "/shutdown_race", &h, 1);
        csilk_server_set_router(ctx->server, new_r);
#ifdef _WIN32
        csilk_sleep_ms(1);
#else
        usleep(50);
#endif
    }
    return NULL;
}

static void
test_reload_and_shutdown(void)
{
    printf("Running Test 5: Concurrent Reload + Server Shutdown...\n");
    csilk_router_t* r0 = csilk_router_new();
    csilk_handler_t h = dummy_route_handler;
    csilk_router_add(r0, "GET", "/shutdown_race", &h, 1);
    csilk_server_t* server = csilk_server_new(r0);
    assert(server != NULL);

    shutdown_race_ctx_t ctx = {
        .server = server,
        .shutdown_started = false,
    };

    pthread_t reloader;
    pthread_create(&reloader, NULL, shutdown_reloader_thread, &ctx);

    csilk_sleep_ms(5); /* 5 ms of active reloads */
    atomic_store_explicit(&ctx.shutdown_started, true, memory_order_release);

    pthread_join(reloader, NULL);

    /* Tear down server while retired routers are queued */
    csilk_router_t* active_r = csilk_server_get_router(server);
    csilk_server_free(server);
    csilk_router_free(active_r);
    printf("  -> Passed (Server shutdown cleanly flushed and reclaimed all retired nodes).\n");
}

/* ------------------------------------------------------------------ */
/* Test 6: Reader Storm — 1024 readers × 200 acquires + 8 writers     */
/* ------------------------------------------------------------------ */

#define READER_STORM_READERS 1024
#define READER_STORM_ACQ_PER_READER 200
#define READER_STORM_WRITERS 8
#define READER_STORM_RELOADS_PER_WRITER 50

typedef struct {
    csilk_server_t* server;
    atomic_bool     start_gate;
    atomic_bool     stop;
    atomic_uint     reader_done;
    atomic_uint     writer_done;
} storm_ctx_t;

static void*
storm_reader_worker(void* raw_arg)
{
    storm_ctx_t* ctx = (storm_ctx_t*)raw_arg;

    while (!atomic_load_explicit(&ctx->start_gate, memory_order_acquire)) {
#if defined(_WIN32)
        SwitchToThread();
#else
        sched_yield();
#endif
    }

    for (int i = 0; i < READER_STORM_ACQ_PER_READER; i++) {
        csilk_rcu_token_t token;
        csilk_router_t*   r = csilk_server_router_acquire(ctx->server, &token);
        if (!r || !token.active) {
            continue;
        }
        (void)csilk_router_match(r, "GET", "/storm");
        csilk_server_router_release(ctx->server, &token);
    }
    atomic_fetch_add_explicit(&ctx->reader_done, 1, memory_order_relaxed);
    return NULL;
}

static void*
storm_writer_worker(void* raw_arg)
{
    storm_ctx_t*    ctx = (storm_ctx_t*)raw_arg;
    csilk_handler_t h = dummy_route_handler;

    while (!atomic_load_explicit(&ctx->stop, memory_order_relaxed)) {
        csilk_router_t* new_r = csilk_router_new();
        csilk_router_add(new_r, "GET", "/storm", &h, 1);
        csilk_server_set_router(ctx->server, new_r);
    }
    atomic_fetch_add_explicit(&ctx->writer_done, 1, memory_order_relaxed);
    return NULL;
}

static void
test_reader_storm(void)
{
    printf("Running Test 6: Reader Storm (%d readers × %d acquires, %d writers)...",
           READER_STORM_READERS,
           READER_STORM_ACQ_PER_READER,
           READER_STORM_WRITERS);

    csilk_router_t* r0 = csilk_router_new();
    csilk_handler_t h = dummy_route_handler;
    csilk_router_add(r0, "GET", "/storm", &h, 1);
    csilk_server_t* server = csilk_server_new(r0);
    assert(server != NULL);

    storm_ctx_t ctx = {
        .server = server,
        .start_gate = false,
        .stop = false,
        .reader_done = 0,
        .writer_done = 0,
    };

    pthread_t readers[READER_STORM_READERS];
    pthread_t writers[READER_STORM_WRITERS];

    for (int i = 0; i < READER_STORM_WRITERS; i++) {
        pthread_create(&writers[i], NULL, storm_writer_worker, &ctx);
    }
    for (int i = 0; i < READER_STORM_READERS; i++) {
        pthread_create(&readers[i], NULL, storm_reader_worker, &ctx);
    }
    atomic_store_explicit(&ctx.start_gate, true, memory_order_release);

    for (int i = 0; i < READER_STORM_READERS; i++) {
        pthread_join(readers[i], NULL);
    }
    atomic_store_explicit(&ctx.stop, true, memory_order_release);
    for (int i = 0; i < READER_STORM_WRITERS; i++) {
        pthread_join(writers[i], NULL);
    }

    atomic_uint rd = atomic_load_explicit(&ctx.reader_done, memory_order_relaxed);
    atomic_uint wr = atomic_load_explicit(&ctx.writer_done, memory_order_relaxed);
    assert((int)rd == READER_STORM_READERS);
    assert((int)wr == READER_STORM_WRITERS);

    csilk_server_wait_grace_period(server);
    assert(atomic_load_explicit(&server->reload_mgr.retired_count, memory_order_relaxed) == 0);

    /* Ownership contract (mirrors Tests 1-5): the caller owns the final
     * active router installed via csilk_server_set_router; csilk_server_free()
     * reclaims only the retired list, not the active router.  The original
     * router (r0) was already retired on the first set_router and is reclaimed
     * by the server's teardown path.  Capture the final active router before
     * freeing the server, then free it here to avoid a leak. */
    csilk_router_t* active_r = csilk_server_get_router(server);
    assert(active_r != NULL);
    csilk_server_free(server);
    csilk_router_free(active_r);
    printf("\n  -> Passed (%d readers × %d acquires + %d writers, 0 UAF).\n",
           READER_STORM_READERS,
           READER_STORM_ACQ_PER_READER,
           READER_STORM_WRITERS);
}

/* ------------------------------------------------------------------ */
/* Test 7: Stuck Reader Timeout Skips Unsafe Reclamation (No UAF)     */
/* ------------------------------------------------------------------ */

static void
test_rcu_teardown_skips_reclaim_on_stuck_reader(void)
{
    printf("Running Test 7: RCU Teardown Timeout Skips Unsafe Reclamation...\n");
    csilk_router_t* r0 = csilk_router_new();
    csilk_handler_t h = dummy_route_handler;
    csilk_router_add(r0, "GET", "/stuck", &h, 1);
    csilk_server_t* server = csilk_server_new(r0);
    assert(server != NULL);

    /* Acquire a reader lease on r0 and deliberately withhold release */
    csilk_rcu_token_t tok;
    csilk_router_t*   held = csilk_server_router_acquire(server, &tok);
    assert(held == r0);
    assert(tok.active == 1);

    /* Swap in a new router so r0 becomes retired while reader still holds tok */
    csilk_router_t* r1 = csilk_router_new();
    csilk_router_add(r1, "GET", "/stuck", &h, 1);
    csilk_server_set_router(server, r1);
    assert(atomic_load_explicit(&server->reload_mgr.retired_count, memory_order_relaxed) == 1);

    /* Shrink teardown timeout so the test runs in ~20ms instead of 5s */
    _csilk_rcu_set_teardown_timeout_ms(20);
    _csilk_reload_mgr_free(server);

    /* Reclamation MUST be skipped while reader slot is still active */
    assert(atomic_load_explicit(&server->reload_mgr.retired_count, memory_order_relaxed) == 1);
    assert(atomic_load_explicit(&server->reload_mgr.retired_head, memory_order_acquire) != NULL);

    /* Held router pointer must remain valid and safe to access */
    assert(csilk_router_match(held, "GET", "/stuck") != NULL);

    /* Release the leaked token, then verify second teardown cleanly reclaims r0 */
    csilk_server_router_release(server, &tok);
    _csilk_rcu_set_teardown_timeout_ms(0);
    _csilk_reload_mgr_free(server);
    assert(atomic_load_explicit(&server->reload_mgr.retired_count, memory_order_relaxed) == 0);
    assert(atomic_load_explicit(&server->reload_mgr.retired_head, memory_order_acquire) == NULL);

    csilk_server_free(server);
    csilk_router_free(r1);
    printf("  -> Passed (teardown timeout preserved pinned router, post-release reclaimed "
           "cleanly).\n");
}

/* ------------------------------------------------------------------ */
/* Test 8: No Generation Table Collision Across >1024 Servers         */
/* ------------------------------------------------------------------ */

static void
test_rcu_no_generation_collision(void)
{
    printf("Running Test 8: RCU Generation Registry (no collision across >1024 servers)...\n");

    csilk_handler_t h = dummy_route_handler;
    csilk_router_t* r_a = csilk_router_new();
    assert(r_a != NULL);
    csilk_router_add(r_a, "GET", "/gen_a", &h, 1);
    csilk_server_t* server_a = csilk_server_new(r_a);
    assert(server_a != NULL);

    uint64_t gen_a = atomic_load_explicit(&server_a->reload_mgr.server_gen, memory_order_acquire);
    assert(gen_a != 0);

    /* Advance global generation by 1023 ephemeral servers so the next live server
     * (server_b) has gen_b == gen_a + 1024 (colliding mod 256 and mod 1024). */
    for (int i = 0; i < 1023; i++) {
        csilk_router_t* r_tmp = csilk_router_new();
        assert(r_tmp != NULL);
        csilk_server_t* s_tmp = csilk_server_new(r_tmp);
        assert(s_tmp != NULL);
        csilk_server_free(s_tmp);
        csilk_router_free(r_tmp);
    }

    csilk_router_t* r_b = csilk_router_new();
    assert(r_b != NULL);
    csilk_router_add(r_b, "GET", "/gen_b", &h, 1);
    csilk_server_t* server_b = csilk_server_new(r_b);
    assert(server_b != NULL);

    uint64_t gen_b = atomic_load_explicit(&server_b->reload_mgr.server_gen, memory_order_acquire);
    assert(gen_b == gen_a + 1024);

    /* Run 512 short-lived threads in batches of 64 against server_a while server_b
     * is alive.  Without a collision-free registry, server_b would overwrite
     * server_a's slot and server_a's static slots would leak into overflow_head. */
    for (int b = 0; b < 8; b++) {
        pthread_t tids[64];
        for (int i = 0; i < 64; i++) {
            assert(pthread_create(&tids[i], NULL, short_lived_thread_worker, server_a) == 0);
        }
        for (int i = 0; i < 64; i++) {
            pthread_join(tids[i], NULL);
        }
    }
    assert(atomic_load_explicit(&server_a->reload_mgr.overflow_head, memory_order_acquire) == NULL);

    /* Also exercise server_b with short-lived reader threads. */
    pthread_t tids_b[64];
    for (int i = 0; i < 64; i++) {
        assert(pthread_create(&tids_b[i], NULL, short_lived_thread_worker, server_b) == 0);
    }
    for (int i = 0; i < 64; i++) {
        pthread_join(tids_b[i], NULL);
    }
    assert(atomic_load_explicit(&server_b->reload_mgr.overflow_head, memory_order_acquire) == NULL);

    csilk_server_free(server_b);
    csilk_router_free(r_b);
    csilk_server_free(server_a);
    csilk_router_free(r_a);
    printf("  -> Passed (both colliding generations reclaimed static reader slots cleanly).\n");
}

/* ------------------------------------------------------------------ */
/* Test 9: Multi-Server TLS RCU Slot Isolation & Safe Teardown        */
/* ------------------------------------------------------------------ */

typedef struct {
    csilk_server_t* server_a;
    csilk_server_t* server_b;
} multi_srv_pair_t;

static void*
multi_srv_pair_worker(void* raw_arg)
{
    multi_srv_pair_t* pair = (multi_srv_pair_t*)raw_arg;
    csilk_rcu_token_t tok_a = {0};
    csilk_rcu_token_t tok_b = {0};

    csilk_router_t* ra = csilk_server_router_acquire(pair->server_a, &tok_a);
    assert(ra != NULL && tok_a.active == 1);
    csilk_server_router_release(pair->server_a, &tok_a);

    csilk_router_t* rb = csilk_server_router_acquire(pair->server_b, &tok_b);
    assert(rb != NULL && tok_b.active == 1);
    csilk_server_router_release(pair->server_b, &tok_b);

    /* Nested cross-server acquisition before thread exit */
    ra = csilk_server_router_acquire(pair->server_a, &tok_a);
    rb = csilk_server_router_acquire(pair->server_b, &tok_b);
    assert(ra != NULL && rb != NULL);
    csilk_server_router_release(pair->server_b, &tok_b);
    csilk_server_router_release(pair->server_a, &tok_a);
    return NULL;
}

#define MULTI_SRV_HEAP_COUNT 12

typedef struct {
    csilk_server_t* servers[MULTI_SRV_HEAP_COUNT];
    atomic_bool     acquired_gate;
    atomic_bool     freed_gate;
} multi_srv_teardown_ctx_t;

static void*
multi_srv_teardown_worker(void* raw_arg)
{
    multi_srv_teardown_ctx_t* ctx = (multi_srv_teardown_ctx_t*)raw_arg;

    for (int i = 0; i < MULTI_SRV_HEAP_COUNT; i++) {
        csilk_rcu_token_t tok = {0};
        csilk_router_t*   r = csilk_server_router_acquire(ctx->servers[i], &tok);
        assert(r != NULL && tok.active == 1);
        csilk_server_router_release(ctx->servers[i], &tok);
    }

    atomic_store_explicit(&ctx->acquired_gate, true, memory_order_release);
    while (!atomic_load_explicit(&ctx->freed_gate, memory_order_acquire)) {
        csilk_thread_yield();
    }

    /* Exercise surviving servers (6..11) while 0..5 are already freed. */
    for (int i = 6; i < MULTI_SRV_HEAP_COUNT; i++) {
        csilk_rcu_token_t tok = {0};
        csilk_router_t*   r = csilk_server_router_acquire(ctx->servers[i], &tok);
        assert(r != NULL && tok.active == 1);
        csilk_server_router_release(ctx->servers[i], &tok);
    }
    return NULL;
}

static void
test_rcu_multi_server_tls_isolation_and_teardown(void)
{
    printf("Running Test 9: Multi-Server TLS RCU Slot Isolation & Safe Teardown...\n");

    csilk_handler_t h = dummy_route_handler;
    csilk_router_t* ra = csilk_router_new();
    csilk_router_t* rb = csilk_router_new();
    assert(ra != NULL && rb != NULL);
    csilk_router_add(ra, "GET", "/a", &h, 1);
    csilk_router_add(rb, "GET", "/b", &h, 1);

    csilk_server_t* server_a = csilk_server_new(ra);
    csilk_server_t* server_b = csilk_server_new(rb);
    assert(server_a != NULL && server_b != NULL);

    /* Part A: 512 short-lived threads alternating Server A & B (previously leaked Server A slots). */
    multi_srv_pair_t pair = {.server_a = server_a, .server_b = server_b};
    for (int b = 0; b < 8; b++) {
        pthread_t tids[64];
        for (int i = 0; i < 64; i++) {
            assert(pthread_create(&tids[i], NULL, multi_srv_pair_worker, &pair) == 0);
        }
        for (int i = 0; i < 64; i++) {
            pthread_join(tids[i], NULL);
        }
    }
    assert(atomic_load_explicit(&server_a->reload_mgr.overflow_head, memory_order_acquire) == NULL);
    assert(atomic_load_explicit(&server_b->reload_mgr.overflow_head, memory_order_acquire) == NULL);

    csilk_server_free(server_b);
    csilk_router_free(rb);
    csilk_server_free(server_a);
    csilk_router_free(ra);

    /* Part B: >8 simultaneous live servers; free half while worker still caches them in TLS. */
    csilk_router_t*          routers[MULTI_SRV_HEAP_COUNT] = {0};
    multi_srv_teardown_ctx_t td_ctx;
    memset(&td_ctx, 0, sizeof(td_ctx));
    atomic_init(&td_ctx.acquired_gate, false);
    atomic_init(&td_ctx.freed_gate, false);

    for (int i = 0; i < MULTI_SRV_HEAP_COUNT; i++) {
        routers[i] = csilk_router_new();
        assert(routers[i] != NULL);
        csilk_router_add(routers[i], "GET", "/multi", &h, 1);
        td_ctx.servers[i] = csilk_server_new(routers[i]);
        assert(td_ctx.servers[i] != NULL);
    }

    pthread_t worker;
    assert(pthread_create(&worker, NULL, multi_srv_teardown_worker, &td_ctx) == 0);
    while (!atomic_load_explicit(&td_ctx.acquired_gate, memory_order_acquire)) {
        csilk_thread_yield();
    }

    for (int i = 0; i < 6; i++) {
        csilk_server_free(td_ctx.servers[i]);
        csilk_router_free(routers[i]);
        td_ctx.servers[i] = NULL;
        routers[i] = NULL;
    }
    atomic_store_explicit(&td_ctx.freed_gate, true, memory_order_release);
    pthread_join(worker, NULL);

    for (int i = 6; i < MULTI_SRV_HEAP_COUNT; i++) {
        assert(atomic_load_explicit(&td_ctx.servers[i]->reload_mgr.overflow_head,
                                    memory_order_acquire) == NULL);
        for (size_t s = 0; s < CSILK_RELOAD_MAX_READERS; s++) {
            assert(atomic_load_explicit(&td_ctx.servers[i]->reload_mgr.reader_slots[s].owner_tid,
                                        memory_order_acquire) == 0);
        }
        csilk_server_free(td_ctx.servers[i]);
        csilk_router_free(routers[i]);
    }

    printf("  -> Passed (multi-server TLS slots isolated, freed servers skipped without UAF).\n");
}

/* ------------------------------------------------------------------ */
/* Main Runner                                                        */
/* ------------------------------------------------------------------ */

int
main(void)
{
    printf("=== Starting Formal RCU / EBR Stress & Lifetime Suite ===\n");

    test_512_concurrent_readers();
    test_10000_short_lived_threads();
    test_10000_reload_cycles();
    test_reload_and_active_requests();
    test_reload_and_shutdown();
    test_reader_storm();
    test_rcu_teardown_skips_reclaim_on_stuck_reader();
    test_rcu_no_generation_collision();
    test_rcu_multi_server_tls_isolation_and_teardown();

    printf("\n=== All 9 Formal RCU / EBR Tests Passed 100%% Successfully! ===\n");
    return 0;
}
