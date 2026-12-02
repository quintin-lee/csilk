#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "csilk/csilk.h"
#include "csilk/core/sys_io.h"

static int global_mw_called = 0;
static int topic_mw_called = 0;
static int sub_called = 0;

void
global_mw(csilk_mq_ctx_t* ctx)
{
    global_mw_called++;
    csilk_mq_next(ctx);
}

void
topic_mw(csilk_mq_ctx_t* ctx)
{
    topic_mw_called++;
    csilk_mq_next(ctx);
}

void
sub_handler(csilk_mq_ctx_t* ctx)
{
    size_t      len;
    const char* p = csilk_mq_get_payload(ctx, &len);
    assert(strncmp(p, "hello", len) == 0);
    sub_called++;
}

void
test_mq_flow()
{
    printf("Testing MQ Flow...\n");
    csilk_io_loop_t* loop = csilk_io_default_loop();

    csilk_router_t* router = csilk_router_new();
    csilk_server_t* server = csilk_server_new(router);
    csilk_mq_t*     mq = csilk_server_get_mq(server);

    csilk_mq_use(mq, nullptr, global_mw);
    csilk_mq_use(mq, "events", topic_mw);
    csilk_mq_subscribe(mq, "events", sub_handler);

    csilk_mq_publish(mq, "events", "hello", 5);

    /* Run loop briefly to process async event */
    /* Note: uv_run with CSILK_IO_RUN_NOWAIT might need to be called multiple times
     to ensure the async wakeup and the subsequent processing are both handled.
   */
    for (int i = 0; i < 5; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
    }

    assert(global_mw_called == 1);
    assert(topic_mw_called == 1);
    assert(sub_called == 1);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_mq_flow: PASS\n");
}

static int wildcard_sub_called = 0;

void
wildcard_sub_handler(csilk_mq_ctx_t* ctx)
{
    wildcard_sub_called++;
}

void
test_mq_wildcard()
{
    printf("Testing MQ Wildcard Topic Matching...\n");
    csilk_io_loop_t* loop = csilk_io_default_loop();

    csilk_router_t* router = csilk_router_new();
    csilk_server_t* server = csilk_server_new(router);
    csilk_mq_t*     mq = csilk_server_get_mq(server);

    wildcard_sub_called = 0;
    csilk_mq_subscribe(mq, "system.*.error", wildcard_sub_handler);

    /* Should match system.db.error */
    csilk_mq_publish(mq, "system.db.error", "db error", 8);

    /* Should not match system.db.info */
    csilk_mq_publish(mq, "system.db.info", "db info", 7);

    /* Should match system.net.error */
    csilk_mq_publish(mq, "system.net.error", "net error", 9);

    for (int i = 0; i < 10; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
    }

    assert(wildcard_sub_called == 2);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_mq_wildcard: PASS\n");
}

static _Atomic int offload_worker_called = 0;

void
my_worker(const char* topic, const void* payload, size_t len)
{
    offload_worker_called++;
    /* Validate the delivered payload inside the worker thread, which owns
     * the data, instead of sharing a buffer with the main thread. */
    assert(len == 4 && memcmp(payload, "work", 4) == 0);
}

void
offload_sub(csilk_mq_ctx_t* ctx)
{
    csilk_mq_offload(ctx, my_worker);
}

void
test_mq_offload()
{
    printf("Testing MQ Offload (Background Worker)...\n");
    csilk_io_loop_t* loop = csilk_io_default_loop();

    csilk_router_t* router = csilk_router_new();
    csilk_server_t* server = csilk_server_new(router);
    csilk_mq_t*     mq = csilk_server_get_mq(server);

    offload_worker_called = 0;
    csilk_mq_subscribe(mq, "offload", offload_sub);

    csilk_mq_publish(mq, "offload", "work", 4);

    /* Run loop until worker is called.
     We need to give it some time as it runs in a thread pool. */
    for (int i = 0; i < 50 && offload_worker_called == 0; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
        usleep(10000); /* 10ms */
    }

    assert(offload_worker_called == 1);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_mq_offload: PASS\n");
}

static int abort_mw_called = 0;
static int post_abort_called = 0;
static int multi_handler_called = 0;

void
abort_mw(csilk_mq_ctx_t* ctx)
{
    const char* topic = csilk_mq_get_topic(ctx);
    assert(topic != nullptr && strcmp(topic, "abort.topic") == 0);
    abort_mw_called++;
    csilk_mq_abort(ctx);
    csilk_mq_next(ctx);
}

void
post_abort_sub(csilk_mq_ctx_t* ctx)
{
    (void)ctx;
    post_abort_called++;
}

void
noop_mw(csilk_mq_ctx_t* ctx)
{
    csilk_mq_next(ctx);
}

void
multi_sub(csilk_mq_ctx_t* ctx)
{
    multi_handler_called++;
    csilk_mq_next(ctx);
}

void
test_mq_abort_and_stats(void)
{
    printf("Testing MQ abort, null guards, growth, and stats JSON...\n");
    assert(csilk_server_get_mq(nullptr) == nullptr);
    assert(csilk_ctx_get_mq(nullptr) == nullptr);
    csilk_mq_next(nullptr);
    csilk_mq_abort(nullptr);
    assert(csilk_mq_get_topic(nullptr) == nullptr);
    assert(csilk_mq_get_payload(nullptr, nullptr) == nullptr);
    assert(csilk_mq_stats_to_json(nullptr) == nullptr);

    csilk_mq_stats_t empty_stats;
    memset(&empty_stats, 0xA5, sizeof(empty_stats));
    csilk_mq_get_stats(nullptr, &empty_stats);
    assert(empty_stats.published_total == 0 && empty_stats.topic_count == 0);

    csilk_io_loop_t* loop = csilk_io_default_loop();
    csilk_router_t*  router = csilk_router_new();
    csilk_server_t*  server = csilk_server_new(router);
    csilk_mq_t*      mq = csilk_server_get_mq(server);
    assert(mq != nullptr);

    csilk_mq_use(nullptr, "abort.topic", noop_mw);
    csilk_mq_use(mq, "abort.topic", nullptr);

    for (int i = 0; i < 5; i++) {
        csilk_mq_use(mq, nullptr, noop_mw);
        csilk_mq_subscribe(mq, "multi.topic", multi_sub);
    }

    abort_mw_called = 0;
    post_abort_called = 0;
    multi_handler_called = 0;
    csilk_mq_use(mq, "abort.topic", abort_mw);
    csilk_mq_subscribe(mq, "abort.topic", post_abort_sub);

    assert(csilk_mq_publish(mq, "abort.topic", "stop", 4) == 0);
    assert(csilk_mq_publish(mq, "multi.topic", "go", 2) == 0);

    for (int i = 0; i < 10; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
    }

    assert(abort_mw_called == 1);
    assert(post_abort_called == 0);
    assert(multi_handler_called == 5);

    csilk_mq_stats_t stats = {0};
    csilk_mq_get_stats(mq, nullptr);
    csilk_mq_get_stats(mq, &stats);
    assert(stats.published_total >= 2);
    assert(stats.topic_count >= 2);

    char* json = csilk_mq_stats_to_json(&stats);
    assert(json != nullptr);
    assert(strstr(json, "published_total") != nullptr);
    assert(strstr(json, "topic_count") != nullptr);
    free(json);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_mq_abort_and_stats: PASS\n");
}

int
main()
{
    test_mq_flow();
    test_mq_wildcard();
    test_mq_offload();
    test_mq_abort_and_stats();
    return 0;
}
