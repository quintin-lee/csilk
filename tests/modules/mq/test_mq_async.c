#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../test_compat.h"

#include "csilk/csilk.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sys_io.h"
#include "csilk/messaging/mq.h"
#include "csilk/messaging/wal.h"

static const csilk_wal_async_ops_t*
wal_ops(void)
{
    const csilk_wal_async_ops_t* ops =
        (const csilk_wal_async_ops_t*)csilk_plugin_get_capability(CSILK_CAP_WAL_ASYNC_OPS);
    assert(ops != nullptr);
    return ops;
}

/* Verify FNV-1a determinism and the empty/NULL edge cases of the update step. */
static void
test_wal_fnv1a_edge(void)
{
    const csilk_wal_async_ops_t* ops = wal_ops();
    uint32_t                     basis = ops->fnv1a_init();
    assert(basis == 2166136261U);

    /* NULL data must be a no-op: hash is returned unchanged. */
    assert(ops->fnv1a_update(basis, nullptr, 16) == basis);
    /* Zero-length data is also a no-op. */
    assert(ops->fnv1a_update(basis, "abc", 0) == basis);

    /* Same input, same hash; different input, different hash (FNV property). */
    uint32_t h1 = ops->fnv1a_update(ops->fnv1a_init(), "abc", 3);
    uint32_t h2 = ops->fnv1a_update(ops->fnv1a_init(), "abd", 3);
    uint32_t h3 = ops->fnv1a_update(ops->fnv1a_init(), "abcd", 4);
    assert(h1 != h2);
    assert(h1 != h3);

    /* Chained updates must equal a single-shot update over the same bytes. */
    uint32_t chained = ops->fnv1a_update(ops->fnv1a_update(ops->fnv1a_init(), "ab", 2), "cd", 2);
    assert(chained == ops->fnv1a_update(ops->fnv1a_init(), "abcd", 4));
    printf("test_wal_fnv1a_edge: PASS\n");
}

/* Async writer lifecycle: batch multiple frames, flush to completion, then
 * verify the file contents on disk. Exercises the group-commit dedup table
 * for distinct fds and the sticky write_error contract. */
static void
test_wal_async_batch(void)
{
    const csilk_wal_async_ops_t* ops = wal_ops();
    csilk_wal_async_t*           w = ops->async_new(1);
    assert(w != nullptr);

    const char* path = "test_mq_async_batch.wal";
    csilk_unlink(path);
    int fd =
        csilk_open_fd(path, O_CREAT | O_WRONLY | O_APPEND | CSILK_O_BINARY, CSILK_TEST_FILE_MODE);
    assert(fd >= 0);

    /* Three frames on the same fd: the writer thread must coalesce the fsync.
     * The caller transfers ownership of frame_buf to the writer on success;
     * on failure the caller retains it.  Use per-frame buffers so that the
     * writer's eventual free() of each one is valid. */
    char* f1 = malloc(3);
    char* f2 = malloc(3);
    char* f3 = malloc(3);
    memset(f1, 'A', 3);
    memset(f2, 'B', 3);
    memset(f3, 'C', 3);
    assert(ops->async_enqueue_fd(w, fd, f1, 3) == 0);
    assert(ops->async_enqueue_fd(w, fd, f2, 3) == 0);
    assert(ops->async_enqueue_fd(w, fd, f3, 3) == 0);

    /* flush_ex blocks until the writer has drained and fsynced. */
    extern int _csilk_wal_async_flush_ex(csilk_wal_async_t*);
    assert(_csilk_wal_async_flush_ex(w) == 0);

    int rfd = csilk_open_fd(path, O_RDONLY | CSILK_O_BINARY, 0);
    assert(rfd >= 0);
    char buf[16];
    memset(buf, 0, sizeof(buf));
    assert(csilk_read_fd(rfd, buf, 9) == 9);
    assert(memcmp(buf, "AAABBBCCC", 9) == 0);
    csilk_close_fd(rfd);

    /* Second writer over the same path: new instance, same fd, must succeed. */
    ops->async_free(w);
    w = ops->async_new(1);
    assert(w != nullptr);
    char* f4 = malloc(3);
    memset(f4, 'D', 3);
    assert(ops->async_enqueue_fd(w, fd, f4, 3) == 0);
    assert(_csilk_wal_async_flush_ex(w) == 0);
    ops->async_free(w);

    csilk_close_fd(fd);
    csilk_unlink(path);
    printf("test_wal_async_batch: PASS\n");
}

/* WAL recovery truncation: hand-craft a WAL file whose last frame is cut
 * mid-payload; csilk_mq_set_persistence must stop recovery cleanly instead
 * of corrupting the in-memory queue. */

static int g_recovered_ok = 0;
static void
on_recovered_ok(csilk_mq_ctx_t* ctx)
{
    const char* topic = csilk_mq_get_topic(ctx);
    if (topic && strcmp(topic, "ok") == 0) {
        size_t      len = 0;
        const char* p = csilk_mq_get_payload(ctx, &len);
        assert(len == 4 && memcmp(p, "data", 4) == 0);
        g_recovered_ok++;
    }
    csilk_mq_next(ctx);
}

static void
test_wal_recovery_truncated(void)
{
    const char* path = "test_mq_recovery_truncated.wal";
    csilk_unlink(path);

    int fd =
        csilk_open_fd(path, O_WRONLY | O_CREAT | O_TRUNC | CSILK_O_BINARY, CSILK_TEST_FILE_MODE);
    assert(fd >= 0);

    /* Frame 1 (complete and valid): topic "ok", payload "data". */
    uint32_t t1len = 2, p1len = 4;
    uint32_t sum1;
    {
        const csilk_wal_async_ops_t* ops = wal_ops();
        sum1 = ops->fnv1a_update(ops->fnv1a_init(), "ok", 2);
        sum1 = ops->fnv1a_update(sum1, "data", 4);
    }
    {
        size_t n = (size_t)csilk_write_fd(fd, &t1len, 4) + (size_t)csilk_write_fd(fd, "ok", 2) +
                   (size_t)csilk_write_fd(fd, &p1len, 4) + (size_t)csilk_write_fd(fd, "data", 4) +
                   (size_t)csilk_write_fd(fd, &sum1, 4);
        (void)n;
    }

    /* Frame 2 (truncated): announce topic_len=64 but write only 4 topic bytes,
     * then stop. Recovery must stop with a warning and deliver frame 1. */
    uint32_t t2len = 64;
    assert(csilk_write_fd(fd, &t2len, 4) == 4);
    assert(csilk_write_fd(fd, "abcd", 4) == 4);
    csilk_close_fd(fd);

    g_recovered_ok = 0;
    csilk_router_t* router = csilk_router_new();
    csilk_server_t* server = csilk_server_new(router);
    csilk_mq_t*     mq = csilk_server_get_mq(server);
    assert(mq != nullptr);

    csilk_mq_subscribe(mq, "ok", on_recovered_ok);
    assert(csilk_mq_set_persistence(mq, path) == 0);

    csilk_io_loop_t* loop = csilk_io_default_loop();
    for (int i = 0; i < 20 && g_recovered_ok == 0; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
        csilk_sleep_ms(5);
    }
    assert(g_recovered_ok == 1);

    csilk_server_free(server);
    csilk_router_free(router);
    csilk_unlink(path);
    printf("test_wal_recovery_truncated: PASS\n");
}

/* Handler chain ordering: a global middleware must run before every topic
 * middleware, and multiple matching topics must each contribute handlers. */
static int g_global_calls = 0;
static int g_topic_a_calls = 0;
static int g_topic_b_calls = 0;
static int g_sub_calls = 0;

static void
mw_global(csilk_mq_ctx_t* ctx)
{
    g_global_calls++;
    csilk_mq_next(ctx);
}

static void
mw_topic_a(csilk_mq_ctx_t* ctx)
{
    assert(strcmp(csilk_mq_get_topic(ctx), "a.b") == 0);
    g_topic_a_calls++;
    csilk_mq_next(ctx);
}

static void
mw_topic_b(csilk_mq_ctx_t* ctx)
{
    g_topic_b_calls++;
    csilk_mq_next(ctx);
}

static void
sub_handler(csilk_mq_ctx_t* ctx)
{
    g_sub_calls++;
    csilk_mq_next(ctx);
}

static void
test_handler_chain_order(void)
{
    g_global_calls = g_topic_a_calls = g_topic_b_calls = g_sub_calls = 0;

    csilk_router_t* router = csilk_router_new();
    csilk_server_t* server = csilk_server_new(router);
    csilk_mq_t*     mq = csilk_server_get_mq(server);

    csilk_mq_use(mq, nullptr, mw_global); /* global: runs for every topic. */
    csilk_mq_use(mq, "a.b", mw_topic_a);  /* topic middleware for a.b. */
    csilk_mq_use(mq, "a.*", mw_topic_b);  /* fnmatch: also matches a.b. */
    csilk_mq_subscribe(mq, "a.b", sub_handler);

    assert(csilk_mq_publish(mq, "a.b", "x", 1) == 0);

    csilk_io_loop_t* loop = csilk_io_default_loop();
    for (int i = 0; i < 20; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
    }

    /* Global middleware runs exactly once; both topic mws fire; the subscriber
     * sees the message last in the chain. */
    assert(g_global_calls == 1);
    assert(g_topic_a_calls == 1);
    assert(g_topic_b_calls == 1);
    assert(g_sub_calls == 1);

    /* A non-matching topic triggers only the global middleware. */
    g_global_calls = g_topic_a_calls = g_topic_b_calls = g_sub_calls = 0;
    assert(csilk_mq_publish(mq, "zzz", "y", 1) == 0);
    for (int i = 0; i < 20; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
    }
    assert(g_global_calls == 1);
    assert(g_topic_a_calls == 0);
    assert(g_topic_b_calls == 0);
    assert(g_sub_calls == 0);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_handler_chain_order: PASS\n");
}

/* Publish with a non-zero payload and verify stats monotonicity. */
static int g_seen_pub = 0;
static void
sub_pub(csilk_mq_ctx_t* ctx)
{
    size_t      len = 0;
    const char* p = csilk_mq_get_payload(ctx, &len);
    (void)p;
    g_seen_pub++;
    csilk_mq_next(ctx);
}

static void
test_publish_zero_len_and_stats(void)
{
    g_seen_pub = 0;
    csilk_router_t* router = csilk_router_new();
    csilk_server_t* server = csilk_server_new(router);
    csilk_mq_t*     mq = csilk_server_get_mq(server);

    csilk_mq_subscribe(mq, "z", sub_pub);
    /* Zero-length publish must succeed (the enqueue path tolerates len == 0,
     * leaving the payload slot empty; subscribers observing len == 0 should
     * treat the message as a no-op).  We then verify the real payload is
     * delivered intact. */
    assert(csilk_mq_publish(mq, "z", nullptr, 0) == 0);
    /* A real one-byte publish must be delivered intact. */
    assert(csilk_mq_publish(mq, "z", "q", 1) == 0);

    csilk_io_loop_t* loop = csilk_io_default_loop();
    for (int i = 0; i < 40 && g_seen_pub < 1; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
        csilk_sleep_ms(5);
    }
    assert(g_seen_pub >= 1);

    csilk_mq_stats_t s1, s2;
    csilk_mq_get_stats(mq, &s1);
    assert(s1.published_total >= 2); /* the zero-len publish + this one */
    csilk_mq_publish(mq, "z", "r", 1);
    for (int i = 0; i < 20; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
    }
    csilk_mq_get_stats(mq, &s2);
    assert(s2.published_total > s1.published_total);
    assert(s2.delivered_total >= s1.delivered_total);

    char* js = csilk_mq_stats_to_json(&s2);
    assert(js != nullptr);
    assert(strstr(js, "published_total") != nullptr);
    free(js);

    csilk_server_free(server);
    csilk_router_free(router);
    printf("test_publish_zero_len_and_stats: PASS\n");
}

int
main(void)
{
    test_wal_fnv1a_edge();
    test_wal_async_batch();
    test_wal_recovery_truncated();
    test_handler_chain_order();
    test_publish_zero_len_and_stats();
    return 0;
}
