#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/core/sync.h"
#include "csilk/test/test.h"
#include "csilk/middleware/middleware.h"

typedef struct {
    int tid;
} session_worker_arg_t;

static void
session_concurrent_worker(void* arg)
{
    session_worker_arg_t* w = (session_worker_arg_t*)arg;
    for (int i = 0; i < 64; i++) {
        csilk_ctx_t* c = csilk_test_ctx_new();
        assert(c != nullptr);
        csilk_session_t* s = csilk_session_new(c, nullptr);
        assert(s != nullptr);
        char val[32];
        snprintf(val, sizeof(val), "t%d-%d", w->tid, i);
        csilk_session_set(c, "k", val);
        const char* got = (const char*)csilk_session_get(c, "k");
        assert(got != nullptr && strcmp(got, val) == 0);
        if ((i % 7) == 0) {
            csilk_session_free(c, s);
            assert(csilk_session_get(c, "k") == nullptr);
        }
        csilk_test_ctx_free(c);
    }
}

static void
test_session_concurrent_lru(void)
{
    enum { NTHREADS = 4 };
    csilk_thread_t       threads[NTHREADS];
    session_worker_arg_t args[NTHREADS];
    for (int i = 0; i < NTHREADS; i++) {
        args[i].tid = i;
        assert(csilk_thread_create(&threads[i], session_concurrent_worker, &args[i]) == 0);
    }
    for (int i = 0; i < NTHREADS; i++) {
        assert(csilk_thread_join(&threads[i]) == 0);
    }
    printf("test_session_concurrent_lru passed\n");
}

static void
test_session_new()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_session_t* s = csilk_session_new(c, nullptr);
    assert(s != nullptr);

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_new passed\n");
}

static void
test_session_set_get()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_session_t* s = csilk_session_new(c, nullptr);
    assert(s != nullptr);

    int val = 42;
    csilk_session_set(c, "answer", &val);
    int* retrieved = csilk_session_get(c, "answer");
    assert(retrieved != nullptr);
    assert(*retrieved == 42);

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_set_get passed\n");
}

static void
test_session_get_missing()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_session_t* s = csilk_session_new(c, nullptr);
    assert(s != nullptr);

    void* val = csilk_session_get(c, "nonexistent");
    assert(val == nullptr);

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_get_missing passed\n");
}

static void
test_session_overwrite()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_session_t* s = csilk_session_new(c, nullptr);
    assert(s != nullptr);

    int val1 = 1;
    int val2 = 2;
    csilk_session_set(c, "key", &val1);
    csilk_session_set(c, "key", &val2);

    int* retrieved = csilk_session_get(c, "key");
    assert(retrieved != nullptr);
    assert(*retrieved == 2);

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_overwrite passed\n");
}

static void
test_session_null_safety()
{
    csilk_session_new(nullptr, nullptr);
    csilk_session_set(nullptr, "key", nullptr);
    assert(csilk_session_get(nullptr, "key") == nullptr);
    csilk_session_free(nullptr, nullptr);
    printf("test_session_null_safety passed\n");
}

static void
test_session_free()
{
    csilk_ctx_t*     c = csilk_test_ctx_new();
    csilk_session_t* s = csilk_session_new(c, nullptr);

    int val = 99;
    csilk_session_set(c, "temp", &val);
    assert(*(int*)csilk_session_get(c, "temp") == 99);

    csilk_session_free(c, s);
    assert(csilk_get(c, "_session") == nullptr);

    csilk_test_ctx_free(c);
    printf("test_session_free passed\n");
}

static void
test_session_multiple_keys()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_session_t* s = csilk_session_new(c, nullptr);
    assert(s != nullptr);

    int a = 1, b = 2, c_val = 3;
    csilk_session_set(c, "first", &a);
    csilk_session_set(c, "second", &b);
    csilk_session_set(c, "third", &c_val);

    assert(*(int*)csilk_session_get(c, "first") == 1);
    assert(*(int*)csilk_session_get(c, "second") == 2);
    assert(*(int*)csilk_session_get(c, "third") == 3);

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_multiple_keys passed\n");
}

static void
test_session_without_opts()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_session_t* s = csilk_session_new(c, nullptr);
    assert(s != nullptr);
    int val = 5;
    csilk_session_set(c, "foo", &val);
    assert(*(int*)csilk_session_get(c, "foo") == 5);

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_without_opts passed\n");
}

static void
test_session_get_id_api(void)
{
    printf("Testing csilk_session_get_id API...\n");

    assert(csilk_session_get_id(nullptr) == nullptr);

    csilk_ctx_t* c = csilk_test_ctx_new();
    assert(csilk_session_get_id(c) == nullptr);

    csilk_session_t* s = csilk_session_new(c, nullptr);
    const char*      sid = csilk_session_get_id(c);
    assert(sid != nullptr);
    assert(strlen(sid) == 36); /* UUID format */

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_get_id_api passed\n");
}

static void
test_session_resume_existing_cookie(void)
{
    printf("Testing session resumption from cookie...\n");

    csilk_ctx_t*     c1 = csilk_test_ctx_new();
    csilk_session_t* s1 = csilk_session_new(c1, nullptr);

    int val = 12345;
    csilk_session_set(c1, "user_id", &val);

    const char* sid = csilk_session_get_id(c1);
    assert(sid != nullptr);

    char cookie_hdr[128];
    snprintf(cookie_hdr, sizeof(cookie_hdr), "csilk_session=%s", sid);

    /* Second request carrying the same session cookie */
    csilk_ctx_t* c2 = csilk_test_ctx_new();
    csilk_ctx_set_request_header(c2, "Cookie", cookie_hdr);

    csilk_session_t* s2 = csilk_session_new(c2, nullptr);
    const char*      sid2 = csilk_session_get_id(c2);
    assert(sid2 != nullptr);
    assert(strcmp(sid, sid2) == 0); /* Resumed same session */

    int* retrieved = csilk_session_get(c2, "user_id");
    assert(retrieved != nullptr);
    assert(*retrieved == 12345);

    csilk_session_free(c1, s1);
    csilk_session_free(c2, s2);
    csilk_test_ctx_free(c1);
    csilk_test_ctx_free(c2);
    printf("test_session_resume_existing_cookie passed\n");
}

static void
test_session_opts_bind_client(void)
{
    printf("Testing optional session client fingerprint binding...\n");

    csilk_session_opts_t opts = {.bind_client = 1};

    csilk_ctx_t* c1 = csilk_test_ctx_new();
    csilk_ctx_set_request_header(c1, "User-Agent", "ClientA/1.0");
    csilk_session_t* s1 = csilk_session_new(c1, &opts);
    const char*      sid = csilk_session_get_id(c1);
    assert(sid != nullptr);

    char cookie_hdr[128];
    snprintf(cookie_hdr, sizeof(cookie_hdr), "csilk_session=%s", sid);

    csilk_ctx_t* c_same = csilk_test_ctx_new();
    csilk_ctx_set_request_header(c_same, "Cookie", cookie_hdr);
    csilk_ctx_set_request_header(c_same, "User-Agent", "ClientA/1.0");
    csilk_session_t* s_same = csilk_session_new(c_same, &opts);
    assert(strcmp(sid, csilk_session_get_id(c_same)) == 0);

    csilk_ctx_t* c_diff = csilk_test_ctx_new();
    csilk_ctx_set_request_header(c_diff, "Cookie", cookie_hdr);
    csilk_ctx_set_request_header(c_diff, "User-Agent", "Hijacker/2.0");
    csilk_session_t* s_diff = csilk_session_new(c_diff, &opts);
    assert(strcmp(sid, csilk_session_get_id(c_diff)) != 0);

    csilk_session_free(c1, s1);
    csilk_session_free(c_same, s_same);
    csilk_session_free(c_diff, s_diff);
    csilk_test_ctx_free(c1);
    csilk_test_ctx_free(c_same);
    csilk_test_ctx_free(c_diff);
    printf("test_session_opts_bind_client passed\n");
}

static void
test_session_opts_ttl(void)
{
    printf("Testing session TTL option...\n");

    csilk_session_opts_t opts = {.ttl_sec = 1};

    csilk_ctx_t*     c = csilk_test_ctx_new();
    csilk_session_t* s = csilk_session_new(c, &opts);
    const char*      sid = csilk_session_get_id(c);
    assert(sid != nullptr);

    /* Session should be valid immediately */
    assert(csilk_session_get_id(c) != nullptr);

    csilk_session_free(c, s);
    csilk_test_ctx_free(c);
    printf("test_session_opts_ttl passed\n");
}

int
main()
{
    test_session_new();
    test_session_concurrent_lru();
    test_session_set_get();
    test_session_get_missing();
    test_session_overwrite();
    test_session_null_safety();
    test_session_free();
    test_session_multiple_keys();
    test_session_without_opts();
    test_session_get_id_api();
    test_session_resume_existing_cookie();
    test_session_opts_bind_client();
    test_session_opts_ttl();
    printf("test_session: ALL PASSED\n");
    return 0;
}
