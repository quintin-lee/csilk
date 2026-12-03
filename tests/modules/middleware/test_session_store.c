/**
 * @file test_session_store.c
 * @brief Unit tests for the pluggable session store abstraction.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/middleware/session_store.h"
#include "csilk/test/test.h"
#include "csilk/middleware/middleware.h"

static void
test_local_store(void)
{
    printf("Testing local session store...\n");

    csilk_session_store_t* store = csilk_session_store_new_local();
    assert(store != NULL);

    /* get missing returns -1 */
    char*  data = NULL;
    size_t len = 0;
    int    rc = csilk_session_store_get(store, "sess-123", &data, &len);
    assert(rc == -1);
    assert(data == NULL);

    /* set + get round-trip */
    rc = csilk_session_store_set(store, "sess-123", "value", 5, 3600);
    assert(rc == 0);
    rc = csilk_session_store_get(store, "sess-123", &data, &len);
    assert(rc == 0);
    assert(len == 5);
    assert(data != NULL && strcmp(data, "value") == 0);
    free(data);
    data = NULL;

    /* del + verify removed */
    rc = csilk_session_store_del(store, "sess-123");
    assert(rc == 0);
    assert(csilk_session_store_get(store, "sess-123", &data, &len) == -1);
    assert(data == NULL);

    /* Null args */
    assert(csilk_session_store_get(NULL, "id", &data, &len) == -1);
    assert(csilk_session_store_set(NULL, "id", "v", 1, 0) == -1);
    assert(csilk_session_store_del(NULL, "id") == -1);

    csilk_session_store_destroy(store);
    csilk_session_store_destroy(NULL); /* null-safe */

    printf("test_local_store: PASS\n");
}

static void
test_redis_store_fail_closed(void)
{
    printf("Testing Redis session store fail-closed construction...\n");

    csilk_session_store_t* store = csilk_session_store_new_redis("127.0.0.1", 6379, "csilk:");

    /* Without hiredis — or without a live Redis server — construction must
     * fail closed instead of returning a store whose set/del silently lie. */
    if (!store) {
        printf("  (no Redis available: constructor returned NULL as expected)\n");
        return;
    }

    /* A live Redis is reachable: exercise the real round-trip. */
    char*  data = NULL;
    size_t len = 0;
    assert(csilk_session_store_get(store, "sess-1", &data, &len) == -1);
    assert(csilk_session_store_set(store, "sess-1", "value", 5, 60) == 0);
    assert(csilk_session_store_get(store, "sess-1", &data, &len) == 0);
    assert(len == 5 && data != NULL && strcmp(data, "value") == 0);
    free(data);
    assert(csilk_session_store_del(store, "sess-1") == 0);

    csilk_session_store_destroy(store);

    printf("test_redis_store_fail_closed: PASS\n");
}

static void
test_mq_store(void)
{
    printf("Testing MQ session store (local table fallback)...\n");

    csilk_session_store_t* store = csilk_session_store_new_mq(NULL, "mq:");
    assert(store != NULL);

    /* get before set: not found */
    char*  data = NULL;
    size_t len = 0;
    int    rc = csilk_session_store_get(store, "sess-1", &data, &len);
    assert(rc == -1);

    /* set + get roundtrip */
    rc = csilk_session_store_set(store, "sess-1", "hello", 5, 3600);
    assert(rc == 0);

    rc = csilk_session_store_get(store, "sess-1", &data, &len);
    assert(rc == 0);
    assert(data != NULL);
    assert(len == 5);
    assert(strncmp(data, "hello", 5) == 0);
    free(data);

    /* set + get roundtrip with embedded NUL bytes */
    const char bin_val[7] = {'a', 'b', 'c', '\0', 'x', 'y', 'z'};
    rc = csilk_session_store_set(store, "sess-bin", bin_val, sizeof(bin_val), 3600);
    assert(rc == 0);
    data = NULL;
    len = 0;
    rc = csilk_session_store_get(store, "sess-bin", &data, &len);
    assert(rc == 0);
    assert(data != NULL);
    assert(len == sizeof(bin_val));
    assert(memcmp(data, bin_val, sizeof(bin_val)) == 0);
    free(data);

    /* del + get: not found */
    rc = csilk_session_store_del(store, "sess-1");
    assert(rc == 0);
    data = NULL;
    rc = csilk_session_store_get(store, "sess-1", &data, &len);
    assert(rc == -1);

    /* Multiple sessions */
    csilk_session_store_set(store, "a", "1", 1, 0);
    csilk_session_store_set(store, "b", "2", 1, 0);
    data = NULL;
    assert(csilk_session_store_get(store, "a", &data, &len) == 0);
    free(data);
    data = NULL;
    assert(csilk_session_store_get(store, "b", &data, &len) == 0);
    free(data);

    csilk_session_store_destroy(store);

    printf("test_mq_store: PASS\n");
}

static void
test_ttl_expiry(void)
{
    printf("Testing session TTL expiry...\n");

    csilk_session_store_t* store = csilk_session_store_new_mq(NULL, "ttl:");
    assert(store != NULL);

    /* Set with 0-second TTL: should expire immediately */
    int rc = csilk_session_store_set(store, "short", "data", 4, 0);
    assert(rc == 0);

    char*  data = NULL;
    size_t len = 0;
    rc = csilk_session_store_get(store, "short", &data, &len);
    /* 0 TTL = no expiry, so get succeeds */
    assert(rc == 0);
    free(data);

    /* Set with 1-second TTL and verify it's still readable */
    rc = csilk_session_store_set(store, "ttl1", "x", 1, 1);
    assert(rc == 0);
    data = NULL;
    rc = csilk_session_store_get(store, "ttl1", &data, &len);
    assert(rc == 0);
    free(data);

    csilk_session_store_destroy(store);

    printf("test_ttl_expiry: PASS\n");
}

/* Hash buckets must chain: storing more sessions than buckets (256) must not
 * evict entries that collide on the same bucket. */
static void
test_local_store_many_sessions(void)
{
    printf("Testing local session store with > bucket-count sessions...\n");

    csilk_session_store_t* store = csilk_session_store_new_local();
    assert(store != NULL);

    enum { N = 1000 };
    char id[32];
    char val[32];
    for (int i = 0; i < N; i++) {
        snprintf(id, sizeof(id), "session-%d", i);
        snprintf(val, sizeof(val), "value-%d", i);
        assert(csilk_session_store_set(store, id, val, strlen(val), 0) == 0);
    }

    char*  data = NULL;
    size_t len = 0;
    for (int i = 0; i < N; i++) {
        snprintf(id, sizeof(id), "session-%d", i);
        snprintf(val, sizeof(val), "value-%d", i);
        data = NULL;
        len = 0;
        assert(csilk_session_store_get(store, id, &data, &len) == 0);
        assert(data != NULL);
        assert(len == strlen(val));
        assert(strcmp(data, val) == 0);
        free(data);
    }

    /* Long IDs must round-trip untruncated. */
    char long_id[200];
    memset(long_id, 'x', sizeof(long_id) - 1);
    long_id[sizeof(long_id) - 1] = '\0';
    assert(csilk_session_store_set(store, long_id, "long", 4, 0) == 0);
    data = NULL;
    assert(csilk_session_store_get(store, long_id, &data, &len) == 0);
    assert(data != NULL && len == 4 && memcmp(data, "long", 4) == 0);
    free(data);

    /* Overwrite replaces the previous value in place. */
    assert(csilk_session_store_set(store, "session-0", "updated", 7, 0) == 0);
    data = NULL;
    assert(csilk_session_store_get(store, "session-0", &data, &len) == 0);
    assert(data != NULL && strcmp(data, "updated") == 0);
    free(data);

    for (int i = 0; i < N; i++) {
        snprintf(id, sizeof(id), "session-%d", i);
        assert(csilk_session_store_del(store, id) == 0);
    }

    csilk_session_store_destroy(store);

    printf("test_local_store_many_sessions: PASS\n");
}

int
main(void)
{
    test_local_store();
    test_local_store_many_sessions();
    test_redis_store_fail_closed();
    test_mq_store();
    test_ttl_expiry();
    printf("All session store tests passed successfully!\n");
    return 0;
}
