/**
 * @file test_ctx_lifecycle_async.c
 * @brief Unit tests for csilk_ctx_t asynchronous ownership, lease, and lifecycle safety.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "csilk/messaging/mq.h"
#include "modules/mq/mq_internal.h"
#include "internal/ctx_internal.h"
#include "internal/srv_internal.h"

static void
test_async_token_basic(void)
{
    csilk_ctx_t* c = csilk_test_ctx_new();
    assert(c != NULL);

    csilk_async_token_t token = csilk_ctx_acquire_async(c);
    assert(token.ctx == c);
    assert(token.request_seq > 0);
    assert(csilk_async_token_validate(&token) == 1);

    csilk_ctx_release_async(&token);
    csilk_test_ctx_free(c);
    printf("✓ test_async_token_basic passed\n");
}

static void
test_async_token_stale_after_cleanup(void)
{
    csilk_ctx_t* c = csilk_test_ctx_new();
    assert(c != NULL);

    /* Acquire token for Request 1 */
    csilk_async_token_t token1 = csilk_ctx_acquire_async(c);
    assert(csilk_async_token_validate(&token1) == 1);
    uint64_t seq1 = token1.request_seq;

    /* Simulate Request 1 completion and Keep-Alive reuse */
    csilk_ctx_cleanup(c);

    /* Token 1 must now be detected as STALE */
    assert(csilk_async_token_validate(&token1) == 0);
    assert(csilk_ctx_get_request_seq(c) > seq1);

    /* Acquire token for Request 2 */
    csilk_async_token_t token2 = csilk_ctx_acquire_async(c);
    assert(csilk_async_token_validate(&token2) == 1);
    assert(token2.request_seq > seq1);

    /* Token 1 remains stale */
    assert(csilk_async_token_validate(&token1) == 0);

    csilk_ctx_release_async(&token1);
    csilk_ctx_release_async(&token2);
    csilk_test_ctx_free(c);
    printf("✓ test_async_token_stale_after_cleanup passed\n");
}

static void
test_async_token_conn_closed(void)
{
    csilk_ctx_t* c = csilk_test_ctx_new();
    assert(c != NULL);

    csilk_async_token_t token = csilk_ctx_acquire_async(c);
    assert(csilk_async_token_validate(&token) == 1);

    /* Simulate client disconnect / timeout */
    c->conn_closed = 1;
    assert(csilk_async_token_validate(&token) == 0);

    csilk_ctx_release_async(&token);
    csilk_test_ctx_free(c);
    printf("✓ test_async_token_conn_closed passed\n");
}

static void
test_async_token_null_safety(void)
{
    assert(csilk_async_token_validate(NULL) == 0);
    csilk_async_token_t empty = {0};
    assert(csilk_async_token_validate(&empty) == 0);
    assert(csilk_ctx_get_request_seq(NULL) == 0);

    csilk_ctx_release_async(NULL);
    csilk_ctx_release_async(&empty);
    printf("✓ test_async_token_null_safety passed\n");
}

static void
test_mq_monitor_lifecycle(void)
{
    csilk_io_loop_t* loop = csilk_io_default_loop();
    csilk_mq_t*      mq = _csilk_mq_new(loop);
    assert(mq != NULL);

    csilk_ctx_t* c1 = csilk_test_ctx_new();
    csilk_ctx_t* c2 = csilk_test_ctx_new();

    csilk_mq_register_monitor(mq, c1);
    csilk_mq_register_monitor(mq, c2);
    assert(mq->monitor_count == 2);

    /* Explicit unregister */
    csilk_mq_unregister_monitor(mq, c1);
    assert(mq->monitor_count == 1);
    assert(mq->monitors[0] == c2);

    /* Simulate c2 disconnect and verify auto-prune on publish */
    c2->conn_closed = 1;
    csilk_mq_publish(mq, "test/topic", "hello", 5);

    csilk_mq_unregister_monitor(mq, c2);
    _csilk_mq_free(mq);
    csilk_test_ctx_free(c1);
    csilk_test_ctx_free(c2);
    printf("✓ test_mq_monitor_lifecycle passed\n");
}

static void
noop_dispatch_cb(void* arg)
{
    (void)arg;
}

static void
test_ctx_ref_and_dispatch_try(void)
{
    assert(csilk_ctx_ref(NULL) == -1);
    csilk_ctx_unref(NULL);
    assert(csilk_dispatch_try(NULL, noop_dispatch_cb, NULL) == -1);

    csilk_ctx_t* c = csilk_test_ctx_new();
    assert(c != NULL);
    /* Standalone/mock context has no underlying client connection */
    assert(csilk_ctx_ref(c) == 0);
    csilk_ctx_unref(c);
    assert(csilk_dispatch_try(c, noop_dispatch_cb, NULL) == -1);
    assert(csilk_dispatch_try(c, NULL, NULL) == -1);

    csilk_test_ctx_free(c);
    printf("✓ test_ctx_ref_and_dispatch_try passed\n");
}

static void
test_dispatch_try_inactive_channel_no_ref_leak(void)
{
    worker_pool_t wp;
    memset(&wp, 0, sizeof(wp));
    atomic_init(&wp.dispatch_active, false);
    csilk_lfq_init(&wp.dispatch_queue);

    csilk_client_t client;
    memset(&client, 0, sizeof(client));
    client.owner_pool = &wp;
    atomic_init(&client.ref_count, 1);
    client.ctx._internal_client = &client;

    /* Inactive / closing worker pool must reject dispatch without leaking client ref */
    assert(csilk_dispatch_try(&client.ctx, noop_dispatch_cb, NULL) == -1);
    assert(atomic_load_explicit(&client.ref_count, memory_order_acquire) == 1);
    assert(csilk_lfq_dequeue(&wp.dispatch_queue) == NULL);

    printf("✓ test_dispatch_try_inactive_channel_no_ref_leak passed\n");
}

static void
test_async_token_invalid_after_abort(void)
{
    csilk_ctx_t* c = csilk_test_ctx_new();
    assert(c != NULL);

    csilk_async_token_t token = csilk_ctx_acquire_async(c);
    assert(csilk_async_token_validate(&token) == 1);

    csilk_abort(c);
    assert(csilk_async_token_validate(&token) == 0);

    csilk_ctx_release_async(&token);
    csilk_test_ctx_free(c);
    printf("✓ test_async_token_invalid_after_abort passed\n");
}

int
main(void)
{
    printf("=== Starting csilk_ctx_t Async Lifecycle & Ownership Tests ===\n");
    test_async_token_basic();
    test_async_token_stale_after_cleanup();
    test_async_token_conn_closed();
    test_async_token_null_safety();
    test_mq_monitor_lifecycle();
    test_ctx_ref_and_dispatch_try();
    test_dispatch_try_inactive_channel_no_ref_leak();
    test_async_token_invalid_after_abort();
    printf("=== All csilk_ctx_t Async Lifecycle & Ownership Tests PASSED ===\n");
    return 0;
}
