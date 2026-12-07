#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../test_compat.h"

#include "csilk/csilk.h"
#include "csilk/core/sys_io.h"

static int   received_count = 0;
static char* received_payloads[3] = {nullptr, nullptr, nullptr};

void
on_msg(csilk_mq_ctx_t* ctx)
{
    size_t      len = 0;
    const char* payload = (const char*)csilk_mq_get_payload(ctx, &len);

    if (received_count < 3) {
        received_payloads[received_count] = malloc(len + 1);
        memcpy(received_payloads[received_count], payload, len);
        received_payloads[received_count][len] = '\0';
    }

    received_count++;
    csilk_mq_next(ctx);
}

void
test_mq_wal_persistence_recovery()
{
    printf("Testing MQ WAL Persistence and Recovery (Task 4)...\n");
    const char* wal_path = "test_full.wal";
    csilk_unlink(wal_path);

    /* Phase 1: Publish messages and shut down */
    {
        printf("Phase 1: Publishing 3 messages...\n");
        csilk_router_t* router = csilk_router_new();
        csilk_server_t* server = csilk_server_new(router);
        csilk_mq_t*     mq = csilk_server_get_mq(server);

        int rc = csilk_mq_set_persistence(mq, wal_path);
        assert(rc == 0);

        rc = csilk_mq_publish(mq, "test.wal", "msg1", 4);
        assert(rc == 0);
        rc = csilk_mq_publish(mq, "test.wal", "msg2", 4);
        assert(rc == 0);
        rc = csilk_mq_publish(mq, "test.wal", "msg3", 4);
        assert(rc == 0);

        /* Wait a bit for WAL to be written if it's async (though usually it's sync
         * in this impl) */
        csilk_sleep_ms(100);

        csilk_server_free(server);
        csilk_router_free(router);

        /* Ensure all libuv handles are closed and loop finishes (libuv only) */
#ifndef CSILK_USE_URING
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
#endif
    }

    /* Phase 2: Re-init and verify recovery */
    printf("Phase 2: Re-initializing and verifying recovery...\n");
    received_count = 0;
    {
        csilk_router_t* router = csilk_router_new();
        csilk_server_t* server = csilk_server_new(router);
        csilk_mq_t*     mq = csilk_server_get_mq(server);

        /* Subscribe BEFORE setting persistence to catch recovered messages */
        csilk_mq_subscribe(mq, "test.wal", on_msg);

        /* Set persistence to the SAME file - this triggers recovery */
        int rc = csilk_mq_set_persistence(mq, wal_path);
        assert(rc == 0);

        /* Run loop to process recovered messages (libuv only) */
#ifndef CSILK_USE_URING
        csilk_io_loop_t* loop = csilk_io_default_loop();

        /* We expect 3 messages. Recovery usually queues them via uv_async or
         * similar. */
        /* Run until no more active handles or requested number of messages received
         */
        int retries = 0;
        while (received_count < 3 && retries < 100) {
            csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
            csilk_sleep_ms(10);
            retries++;
        }
#endif /* CSILK_USE_URING */

        if (received_count != 3) {
            printf("Error: received_count is %d, expected 3\n", received_count);
            exit(1);
        }

        assert(strcmp(received_payloads[0], "msg1") == 0);
        assert(strcmp(received_payloads[1], "msg2") == 0);
        assert(strcmp(received_payloads[2], "msg3") == 0);

        printf("Successfully recovered 3 messages: %s, %s, %s\n",
               received_payloads[0],
               received_payloads[1],
               received_payloads[2]);

        /* Clean up allocated payloads */
        for (int i = 0; i < 3; i++) {
            free(received_payloads[i]);
            received_payloads[i] = nullptr;
        }

        csilk_server_free(server);
        csilk_router_free(router);
#ifndef CSILK_USE_URING
        csilk_io_run(loop, CSILK_IO_RUN_DEFAULT);
#endif
    }

    csilk_unlink(wal_path);
    printf("test_mq_wal: PASS\n");
}

static void
test_mq_wal_async_spi(void)
{
    const csilk_wal_async_ops_t* ops =
        (const csilk_wal_async_ops_t*)csilk_plugin_get_capability(CSILK_CAP_WAL_ASYNC_OPS);
    assert(ops != nullptr);
    assert(ops->fnv1a_init != nullptr);
    assert(ops->fnv1a_update != nullptr);
    assert(ops->async_new != nullptr);
    assert(ops->async_free != nullptr);
    assert(ops->async_enqueue_fd != nullptr);
    assert(ops->async_flush != nullptr);

    uint32_t h1 = ops->fnv1a_init();
    assert(h1 == 2166136261U);
    uint32_t h2 = ops->fnv1a_update(h1, "csilk", 5);
    assert(h2 != h1);
    assert(ops->fnv1a_update(ops->fnv1a_init(), "csilk", 5) == h2);
    printf("test_mq_wal_async_spi: PASS\n");
}

/* Write/fsync failures must surface through the flush error path instead of
 * being silently discarded (WAL durability contract). */
static void
test_mq_wal_async_write_error(void)
{
    const csilk_wal_async_ops_t* ops =
        (const csilk_wal_async_ops_t*)csilk_plugin_get_capability(CSILK_CAP_WAL_ASYNC_OPS);
    assert(ops != nullptr);

    extern int _csilk_wal_async_flush_ex(csilk_wal_async_t*);

    csilk_wal_async_t* writer = ops->async_new(1);
    assert(writer != nullptr);

    /* Grab a descriptor number, then close it so the writer's write() fails
     * with EBADF while the enqueue-time fd check still accepts it. */
    int doomed_fd = csilk_open_fd(CSILK_TEST_DEV_NULL, O_WRONLY, 0);
    assert(doomed_fd >= 0);
    csilk_close_fd(doomed_fd);

    char* frame = malloc(8);
    assert(frame != nullptr);
    memset(frame, 'x', 8);
    assert(ops->async_enqueue_fd(writer, doomed_fd, frame, 8) == 0);

    /* Errors are sticky: a second flush must keep reporting failure. */
    assert(_csilk_wal_async_flush_ex(writer) == -1);
    assert(_csilk_wal_async_flush_ex(writer) == -1);

    ops->async_free(writer);
    printf("test_mq_wal_async_write_error: PASS\n");
}

int
main()
{
    test_mq_wal_persistence_recovery();
    test_mq_wal_async_spi();
    test_mq_wal_async_write_error();
    return 0;
}
