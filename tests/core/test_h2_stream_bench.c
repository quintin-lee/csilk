#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_compat.h"
#include "internal/internal.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include <nghttp2/nghttp2.h>
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"
#include "base/header_map.h"
#include "csilk/core/http/h2.h"

/* Simple cycle counter for x86 / fallback */
#if defined(__x86_64__) || defined(_M_X64)
static inline uint64_t
rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
#else
static inline uint64_t
rdtsc(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
#endif

static inline double
now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* -------------------------------------------------------------------------- */
/* Test 1: Basic CRUD Operations                                              */
/* -------------------------------------------------------------------------- */
static void
test_h2_stream_crud(void)
{
    printf("Testing HTTP/2 stream CRUD operations...\n");

    csilk_client_t client;
    memset(&client, 0, sizeof(client));

    /* Create streams */
    csilk_ctx_t* s1 = csilk_h2_get_or_create_stream(&client, 1);
    csilk_ctx_t* s3 = csilk_h2_get_or_create_stream(&client, 3);
    csilk_ctx_t* s5 = csilk_h2_get_or_create_stream(&client, 5);
    csilk_ctx_t* s7 = csilk_h2_get_or_create_stream(&client, 7);

    assert(s1 != NULL && s1->stream_id == 1);
    assert(s3 != NULL && s3->stream_id == 3);
    assert(s5 != NULL && s5->stream_id == 5);
    assert(s7 != NULL && s7->stream_id == 7);
    assert(client.h2_stream_map.count == 4);

    /* Lookup existing streams */
    assert(csilk_h2_get_or_create_stream(&client, 1) == s1);
    assert(csilk_h2_get_or_create_stream(&client, 3) == s3);
    assert(csilk_h2_get_or_create_stream(&client, 5) == s5);
    assert(csilk_h2_get_or_create_stream(&client, 7) == s7);

    /* Remove stream 3 */
    int r = csilk_h2_remove_stream(&client, 3);
    assert(r == 0);
    assert(client.h2_stream_map.count == 3);
    assert(client.h2_stream_map.pool_count == 1);

    /* Try removing stream 3 again (must fail with -1) */
    assert(csilk_h2_remove_stream(&client, 3) == -1);

    /* Try removing non-existent stream */
    assert(csilk_h2_remove_stream(&client, 999) == -1);

    /* Remaining streams intact */
    assert(csilk_h2_get_or_create_stream(&client, 1) == s1);
    assert(csilk_h2_get_or_create_stream(&client, 5) == s5);
    assert(csilk_h2_get_or_create_stream(&client, 7) == s7);

    /* Cleanup all remaining streams */
    csilk_h2_free_streams(&client);
    assert(client.h2_stream_map.count == 0);
    assert(client.h2_stream_map.pool_count == 0);
    assert(client.h2_stream_map.free_list == NULL);
    assert(client.h2_stream_map.buckets == client.h2_stream_map.inline_buckets);

    printf("test_h2_stream_crud: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 1b: Stream Reference Counting & Deferred Recycling                    */
/* -------------------------------------------------------------------------- */
static void
test_h2_stream_refcounting_and_deferred_recycle(void)
{
    printf("Testing HTTP/2 stream refcounting & deferred recycling...\n");

    csilk_client_t client;
    memset(&client, 0, sizeof(client));

    /* Create stream 1 */
    csilk_ctx_t* s1 = csilk_h2_get_or_create_stream(&client, 1);
    assert(s1 != NULL && s1->stream_id == 1);
    assert(s1->stream_ref == 1);
    assert(s1->stream_closed == 0);

    /* Simulate async operation holding a reference */
    _csilk_stream_ref(s1);
    assert(s1->stream_ref == 2);

    /* Simulate nghttp2 stream close callback */
    int r = csilk_h2_remove_stream(&client, 1);
    assert(r == 0);
    assert(client.h2_stream_map.count == 0);
    /* Should NOT be in free_list yet because stream_ref == 1 */
    assert(client.h2_stream_map.pool_count == 0);
    assert(client.h2_stream_map.free_list == NULL);
    assert(s1->stream_closed == 1);
    assert(s1->stream_ref == 1);

    /* Simulate async completion releasing the last reference */
    _csilk_stream_unref(s1);
    /* Now it should be recycled into the pool */
    assert(client.h2_stream_map.pool_count == 1);
    assert(client.h2_stream_map.free_list == s1);

    /* Re-acquire stream 1 - should reuse recycled s1 from free_list */
    csilk_ctx_t* reused = csilk_h2_get_or_create_stream(&client, 3);
    assert(reused == s1);
    assert(reused->stream_id == 3);
    assert(reused->stream_ref == 1);
    assert(reused->stream_closed == 0);
    assert(client.h2_stream_map.pool_count == 0);

    csilk_h2_free_streams(&client);
    printf("test_h2_stream_refcounting_and_deferred_recycle: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 2: Table Resizing and Collision Handling                              */
/* -------------------------------------------------------------------------- */
static void
test_h2_stream_resize_and_collision(void)
{
    printf("Testing HTTP/2 stream table dynamic resizing and collision handling...\n");

    csilk_client_t client;
    memset(&client, 0, sizeof(client));

    const int    NUM_STREAMS = 250;
    csilk_ctx_t* ptrs[NUM_STREAMS];

    /* Insert 250 streams: 1, 3, 5, ..., 499 */
    for (int i = 0; i < NUM_STREAMS; i++) {
        int32_t stream_id = i * 2 + 1;
        ptrs[i] = csilk_h2_get_or_create_stream(&client, stream_id);
        assert(ptrs[i] != NULL);
        assert(ptrs[i]->stream_id == stream_id);
    }

    assert(client.h2_stream_map.count == NUM_STREAMS);
    assert(client.h2_stream_map.capacity >= (uint32_t)NUM_STREAMS);
    assert(client.h2_stream_map.buckets != client.h2_stream_map.inline_buckets);

    /* Verify all can be found correctly */
    for (int i = 0; i < NUM_STREAMS; i++) {
        int32_t      stream_id = i * 2 + 1;
        csilk_ctx_t* found = csilk_h2_get_or_create_stream(&client, stream_id);
        assert(found == ptrs[i]);
    }

    /* Delete even-indexed streams (they will be returned to pool up to pool_max) */
    for (int i = 0; i < NUM_STREAMS; i += 2) {
        int32_t stream_id = i * 2 + 1;
        assert(csilk_h2_remove_stream(&client, stream_id) == 0);
    }
    assert(client.h2_stream_map.count == NUM_STREAMS / 2);
    assert(client.h2_stream_map.pool_count == CSILK_H2_STREAM_POOL_MAX);

    /* Verify odd-indexed streams still present */
    for (int i = 1; i < NUM_STREAMS; i += 2) {
        int32_t      stream_id = i * 2 + 1;
        csilk_ctx_t* found = csilk_h2_get_or_create_stream(&client, stream_id);
        assert(found == ptrs[i]);
    }

    csilk_h2_free_streams(&client);
    assert(client.h2_stream_map.count == 0);
    assert(client.h2_stream_map.pool_count == 0);
    assert(client.h2_stream_map.free_list == NULL);
    assert(client.h2_stream_map.buckets == client.h2_stream_map.inline_buckets);

    printf("test_h2_stream_resize_and_collision: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 3: Stream Context & Arena Pool Recycling                              */
/* -------------------------------------------------------------------------- */
static void
test_h2_stream_pool_recycling(void)
{
    printf("Testing HTTP/2 stream context and arena pool recycling...\n");

    csilk_client_t client;
    memset(&client, 0, sizeof(client));

    /* Create initial stream */
    csilk_ctx_t* orig_ctx = csilk_h2_get_or_create_stream(&client, 1);
    assert(orig_ctx != NULL);
    csilk_arena_t* orig_arena = orig_ctx->arena;
    assert(orig_arena != NULL);

    /* Allocate memory inside arena */
    char* str = csilk_arena_strdup(orig_ctx->arena, "stream 1 initial arena content");
    assert(str != NULL && strcmp(str, "stream 1 initial arena content") == 0);

    /* Close stream 1 -> should enter free_list */
    assert(csilk_h2_remove_stream(&client, 1) == 0);
    assert(client.h2_stream_map.count == 0);
    assert(client.h2_stream_map.pool_count == 1);
    assert(client.h2_stream_map.free_list == orig_ctx);

    /* Perform 100 consecutive stream cycles, ensuring 100% address reuse and zero leak */
    for (int cycle = 0; cycle < 100; cycle++) {
        int32_t      stream_id = cycle * 2 + 3;
        csilk_ctx_t* c = csilk_h2_get_or_create_stream(&client, stream_id);
        assert(c == orig_ctx);
        assert(c->arena == orig_arena);
        assert(c->stream_id == stream_id);
        assert(client.h2_stream_map.pool_count == 0);

        /* Write to arena */
        char* data = csilk_arena_alloc(c->arena, 512);
        assert(data != NULL);
        snprintf(data, 512, "Stream ID %d test payload", stream_id);

        /* Close stream */
        assert(csilk_h2_remove_stream(&client, stream_id) == 0);
        assert(client.h2_stream_map.pool_count == 1);
    }

    csilk_h2_free_streams(&client);
    assert(client.h2_stream_map.pool_count == 0);
    assert(client.h2_stream_map.free_list == NULL);

    printf("test_h2_stream_pool_recycling: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Test 4: Pool Lifecycle Benchmark (Acquire + Arena Alloc + Release)          */
/* -------------------------------------------------------------------------- */
static void
benchmark_stream_pool_lifecycle(int iterations)
{
    printf("\n=== Benchmarking Stream Pool Lifecycle (Acquire -> Arena Alloc -> Release) ===\n");

    csilk_client_t client;
    memset(&client, 0, sizeof(client));

    uint64_t c_start = rdtsc();
    double   t_start = now_ns();

    for (int i = 0; i < iterations; i++) {
        int32_t      stream_id = (i % 64) * 2 + 1;
        csilk_ctx_t* c = csilk_h2_get_or_create_stream(&client, stream_id);
        assert(c != NULL);

        /* Use arena */
        void* p = csilk_arena_alloc(c->arena, 128);
        assert(p != NULL);

        /* Close stream (recycles to pool) */
        int r = csilk_h2_remove_stream(&client, stream_id);
        assert(r == 0);
    }

    double   t_elapsed = now_ns() - t_start;
    uint64_t c_elapsed = rdtsc() - c_start;

    double ns_per_cycle = t_elapsed / iterations;
    double cycles_per_cycle = (double)c_elapsed / iterations;
    double cycles_per_sec = (double)iterations / (t_elapsed / 1e9);

    printf("  Pool throughput:   %.2f ns/cycle | %.2f cycles/cycle | %.2f M stream-cycles/sec\n",
           ns_per_cycle,
           cycles_per_cycle,
           cycles_per_sec / 1e6);

    csilk_h2_free_streams(&client);
}

/* -------------------------------------------------------------------------- */
/* Test 5: Benchmark for 100, 1,000, 10,000 Concurrent Streams               */
/* -------------------------------------------------------------------------- */
static void
benchmark_stream_scale(int stream_count, int lookup_iterations)
{
    printf("\n=== Benchmarking %d Concurrent HTTP/2 Streams (%d lookups) ===\n",
           stream_count,
           lookup_iterations);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));

    int32_t* stream_ids = malloc(sizeof(int32_t) * (size_t)stream_count);
    assert(stream_ids != NULL);
    for (int i = 0; i < stream_count; i++) {
        stream_ids[i] = (int32_t)(i * 2 + 1);
    }

    /* 1. Insertion benchmark */
    double t_start = now_ns();
    for (int i = 0; i < stream_count; i++) {
        csilk_ctx_t* ctx = csilk_h2_get_or_create_stream(&client, stream_ids[i]);
        assert(ctx != NULL);
    }
    double t_insert = now_ns() - t_start;
    double ns_per_insert = t_insert / stream_count;

    printf("  Insert %d streams: %.2f ms (%.2f ns/insert, capacity: %u)\n",
           stream_count,
           t_insert / 1e6,
           ns_per_insert,
           client.h2_stream_map.capacity);

    /* 2. Lookup benchmark */
    uint64_t c_start = rdtsc();
    t_start = now_ns();

    uint32_t lfsr = 0xACE1u;
    for (int iter = 0; iter < lookup_iterations; iter++) {
        /* Pseudo-random stream index */
        lfsr = (lfsr >> 1) ^ (-(lfsr & 1u) & 0xB400u);
        int idx = (int)(lfsr % (uint32_t)stream_count);

        csilk_ctx_t* c = csilk_h2_get_or_create_stream(&client, stream_ids[idx]);
        assert(c != NULL);
    }

    double   t_lookup = now_ns() - t_start;
    uint64_t c_elapsed = rdtsc() - c_start;

    double ns_per_lookup = t_lookup / lookup_iterations;
    double cycles_per_lookup = (double)c_elapsed / lookup_iterations;
    double lookups_per_sec = (double)lookup_iterations / (t_lookup / 1e9);

    printf("  Lookup benchmark:  %.2f ns/lookup | %.2f cycles/lookup | %.2f M ops/sec\n",
           ns_per_lookup,
           cycles_per_lookup,
           lookups_per_sec / 1e6);

    /* 3. Deletion benchmark */
    t_start = now_ns();
    for (int i = 0; i < stream_count; i++) {
        int r = csilk_h2_remove_stream(&client, stream_ids[i]);
        assert(r == 0);
    }
    double t_delete = now_ns() - t_start;
    double ns_per_delete = t_delete / stream_count;

    printf("  Delete %d streams: %.2f ms (%.2f ns/delete)\n",
           stream_count,
           t_delete / 1e6,
           ns_per_delete);

    assert(client.h2_stream_map.count == 0);
    csilk_h2_free_streams(&client);
    free(stream_ids);
}

static void
benchmark_stream_scale_rounds(int stream_count, int rounds)
{
    enum { lookup_iterations = 200000 };
    double insert_samples[8];
    double lookup_samples[8];
    double delete_samples[8];
    assert(rounds > 0 && rounds <= 8);

    for (int round = 0; round < rounds; round++) {
        csilk_client_t client;
        memset(&client, 0, sizeof(client));
        int32_t* stream_ids = malloc(sizeof(*stream_ids) * (size_t)stream_count);
        assert(stream_ids != NULL);
        for (int i = 0; i < stream_count; i++) {
            stream_ids[i] = (int32_t)(i * 2 + 1);
        }

        double start = now_ns();
        for (int i = 0; i < stream_count; i++) {
            assert(csilk_h2_get_or_create_stream(&client, stream_ids[i]) != NULL);
        }
        insert_samples[round] = now_ns() - start;

        uint32_t lfsr = 0xACE1u;
        start = now_ns();
        for (int i = 0; i < lookup_iterations; i++) {
            lfsr = (lfsr >> 1) ^ (-(lfsr & 1u) & 0xB400u);
            assert(csilk_h2_get_or_create_stream(
                       &client, stream_ids[lfsr % (uint32_t)stream_count]) != NULL);
        }
        lookup_samples[round] = now_ns() - start;

        start = now_ns();
        for (int i = 0; i < stream_count; i++) {
            assert(csilk_h2_remove_stream(&client, stream_ids[i]) == 0);
        }
        delete_samples[round] = now_ns() - start;
        csilk_h2_free_streams(&client);
        free(stream_ids);
    }

    printf("H2_ROUNDS streams=%d rounds=%d insert_median_ns=%.2f lookup_median_ns=%.2f "
           "delete_median_ns=%.2f\n",
           stream_count,
           rounds,
           insert_samples[rounds / 2] / stream_count,
           lookup_samples[rounds / 2] / lookup_iterations,
           delete_samples[rounds / 2] / stream_count);
}

/* -------------------------------------------------------------------------- */
/* Test 6: Formal RST_STREAM, 10k Reuse, and Connection Close Verification    */
/* -------------------------------------------------------------------------- */

static void
test_h2_formal_lifecycle(void)
{
    printf("\n=== Running HTTP/2 Formal Lifecycle Verification ===\n");

    csilk_server_t s;
    memset(&s, 0, sizeof(s));
    worker_pool_t wp;
    memset(&wp, 0, sizeof(wp));
    _csilk_worker_pool_atomics_init(&wp, &s, 0);
    _csilk_worker_init_arena_pool(&wp);
    _csilk_worker_init_read_buf_pool(&wp);
    s.worker_pools = &wp;
    s.worker_pool_count = 1;
    _csilk_worker_set_current_pool(&wp);

    csilk_client_t* client = pool_get(&wp);
    client->server = &s;
    client->owner_pool = &wp;
    client->protocol = CSILK_PROTO_HTTP2;

    /* 1. RST_STREAM cleanup */
    csilk_ctx_t* c1 = csilk_h2_get_or_create_stream(client, 1);
    assert(c1 != NULL);
    c1->request.body = malloc(1024);
    c1->request.body_len = 1024;
    c1->request.body_ownership = CSILK_OWN_HEAP;

    extern int on_stream_close_callback(nghttp2_session*, int32_t, uint32_t, void*);
    on_stream_close_callback(NULL, 1, 0, client);

    assert(client->h2_stream_map.count == 0);
    assert(client->h2_stream_map.pool_count == 1);
    assert(client->h2_stream_map.free_list == c1);

    /* 2. 10,000 stream reuses */
    for (int i = 0; i < 10000; i++) {
        int32_t      stream_id = i * 2 + 3;
        csilk_ctx_t* ctx = csilk_h2_get_or_create_stream(client, stream_id);
        assert(ctx == c1);
        assert(ctx->stream_id == stream_id);
        assert(ctx->request.body == NULL);
        assert(csilk_h2_remove_stream(client, stream_id) == 0);
    }
    assert(client->h2_stream_map.pool_count == 1);

    /* 3. Connection close with 50 active streams */
    for (int i = 0; i < 50; i++) {
        csilk_ctx_t* c = csilk_h2_get_or_create_stream(client, i * 2 + 1);
        assert(c != NULL);
        csilk_arena_alloc(c->arena, 512);
    }
    assert(client->h2_stream_map.count == 50);

    _csilk_conn_set_state(client, CSILK_CONN_CLOSING);
    client_destroy(client);

    assert(client->state == CSILK_CONN_INIT);
    assert(client->h2_stream_map.count == 0);
    assert(client->h2_stream_map.pool_count == 0);

    int client_cnt = atomic_load_explicit(&wp.client_pool_count, memory_order_relaxed);
    for (int i = 0; i < client_cnt; i++) {
        free(wp.client_pool[i]);
    }
    int arena_cnt = atomic_load_explicit(&wp.arena_pool_count, memory_order_relaxed);
    for (int i = 0; i < arena_cnt; i++) {
        csilk_arena_free(wp.arena_pool[i]);
    }
    for (int tier = 0; tier < CSILK_READ_BUF_TIER_COUNT; tier++) {
        int buf_cnt = atomic_load_explicit(&wp.read_buf_counts[tier], memory_order_relaxed);
        for (int i = 0; i < buf_cnt; i++) {
            free(wp.read_buf_tiers[tier][i]);
        }
    }

    printf(
        "  -> PASS: RST_STREAM, 10k reuses, and Connection Close with active streams verified!\n");
}

static void
test_h2_stream_full_field_reset_contract(void)
{
    printf("Testing HTTP/2 stream pool full field reset contract...\n");

    csilk_client_t client;
    memset(&client, 0, sizeof(client));

    csilk_ctx_t* c1 = csilk_h2_get_or_create_stream(&client, 1);
    assert(c1 != NULL);

    /* Dirty all fields */
    c1->request.method = "POST";
    c1->request.path = strdup("/api/test");
    c1->request.body = malloc(256);
    c1->request.body_len = 256;
    c1->request.body_ownership = CSILK_OWN_HEAP;
    csilk_ctx_set_request_header(c1, "X-Request-Dirty", "dirty-value");
    csilk_ctx_set_header(c1, "X-Response-Dirty", "dirty-response");
    map_set(c1->arena, (csilk_header_map_t*)&c1->request.query_params, "q", "search");
    map_set(c1->arena, (csilk_header_map_t*)&c1->request.form_params, "user", "admin");
    c1->response.status = 404;
    c1->response.body = "error";
    c1->response.body_len = 5;
    c1->is_async = 1;
    c1->is_websocket = 1;
    c1->is_sse = 1;
    c1->response_started = 1;
    c1->aborted = 1;
    c1->panicked = 1;
    c1->headers_received = 1;
    c1->end_stream_received = 1;
    c1->request_dispatched = 1;
    c1->request_cancelled = 1;
    c1->params_count = 5;
    c1->handler_index = 3;

    uint64_t old_seq = c1->request_seq;
    uint64_t old_gen = c1->stream_gen;

    /* Close stream -> enters free_list */
    assert(csilk_h2_remove_stream(&client, 1) == 0);
    assert(client.h2_stream_map.pool_count == 1);
    assert(client.h2_stream_map.free_list == c1);

    /* Re-acquire -> must get c1 with 100% clean fields */
    csilk_ctx_t* reused = csilk_h2_get_or_create_stream(&client, 3);
    assert(reused == c1);
    assert(reused->stream_id == 3);
    assert(reused->request_seq > old_seq);
    assert(reused->stream_gen > old_gen);
    assert(reused->stream_ref == 1);
    assert(reused->stream_state == CSILK_STREAM_STATE_ACTIVE);
    assert(reused->stream_closed == 0);
    assert(reused->headers_received == 0);
    assert(reused->end_stream_received == 0);
    assert(reused->request_dispatched == 0);
    assert(reused->request_cancelled == 0);
    assert(reused->handler_index == -1);
    assert(reused->aborted == 0);
    assert(reused->panicked == 0);
    assert(reused->is_async == 0);
    assert(reused->is_websocket == 0);
    assert(reused->is_sse == 0);
    assert(reused->response_started == 0);
    assert(reused->params_count == 0);
    assert(reused->defer_head == NULL);
    assert(reused->storage_head == NULL);
    assert(reused->current_handler == NULL);

    /* Verify request / response scalar and map resets */
    assert(reused->request.method == NULL);
    assert(reused->request.path == NULL);
    assert(reused->request.body == NULL);
    assert(reused->request.body_len == 0);
    assert(reused->request.headers.count == 0);
    assert(reused->request.headers.used == 0);
    assert(reused->request.query_params.used == 0);
    assert(reused->request.form_params.used == 0);
    assert(reused->response.status == 0);
    assert(reused->response.body == NULL);
    assert(reused->response.body_len == 0);
    assert(reused->response.headers.count == 0);
    assert(reused->response.headers.used == 0);

    csilk_h2_free_streams(&client);
    printf("test_h2_stream_full_field_reset_contract: PASS\n");
}

/* -------------------------------------------------------------------------- */
/* Main Runner                                                                */
/* -------------------------------------------------------------------------- */
int
main(void)
{
    printf("=== Running HTTP/2 Stream Hash Map & Pool Tests & Benchmarks ===\n\n");

    test_h2_stream_crud();
    test_h2_stream_refcounting_and_deferred_recycle();
    test_h2_stream_resize_and_collision();
    test_h2_stream_pool_recycling();
    test_h2_stream_full_field_reset_contract();
    test_h2_formal_lifecycle();

    benchmark_stream_pool_lifecycle(500000);

    benchmark_stream_scale(10, 500000);
    benchmark_stream_scale(100, 500000);
    benchmark_stream_scale(1000, 500000);
    benchmark_stream_scale(10000, 500000);
    benchmark_stream_scale_rounds(10, 5);
    benchmark_stream_scale_rounds(100, 5);
    benchmark_stream_scale_rounds(1000, 5);
    benchmark_stream_scale_rounds(10000, 5);

    printf("\n=== All HTTP/2 Stream Hash Map & Pool Tests Passed! ===\n");
    return 0;
}
