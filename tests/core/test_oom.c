/**
 * @file test_oom.c
 * @brief OOM (Out Of Memory) simulation tests.
 * @copyright MIT License
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"

#ifndef TEST_OOM
#error "TEST_OOM must be defined for this test"
#endif

extern void _csilk_arena_flush_free_list(void);

void
test_oom_arena()
{
    printf("Testing Arena OOM...\n");
    _csilk_arena_flush_free_list();
    csilk_test_oom_enable(0); /* Fail on first malloc */

    csilk_arena_t* arena = csilk_arena_new(1024);
    assert(arena == nullptr);

    csilk_test_oom_enable(1); /* Succeed on arena struct, fail on first chunk */
    arena = csilk_arena_new(1024);
    assert(arena != nullptr);
    void* ptr = csilk_arena_alloc(arena, 10);
    assert(ptr == nullptr);
    csilk_arena_free(arena);

    csilk_test_oom_reset(); /* Disable OOM and reset counter */
}

void
test_oom_state_isolation()
{
    printf("Testing OOM state isolation across disabled/enabled phases...\n");
    csilk_test_oom_reset();
    _csilk_arena_flush_free_list();
    assert(g_oom_count == 0);

    /* Normal allocations while OOM is disabled must NOT advance g_oom_count. */
    csilk_arena_t* normal = csilk_arena_new(1024);
    assert(normal != nullptr);
    assert(csilk_arena_alloc(normal, 64) != nullptr);
    csilk_arena_free(normal);
    _csilk_arena_flush_free_list();
    void* p = malloc(32);
    assert(p != nullptr);
    free(p);
    assert(g_oom_count == 0);

    /* Even setting g_oom_fail_after directly without manually zeroing g_oom_count
     * must behave deterministically because disabled allocations left it at 0. */
    g_oom_fail_after = 1;
    csilk_arena_t* a2 = csilk_arena_new(1024);
    assert(a2 != nullptr);
    assert(csilk_arena_alloc(a2, 64) == nullptr);
    assert(g_oom_count == 1);
    csilk_arena_free(a2);

    csilk_test_oom_reset();
    assert(g_oom_fail_after == -1);
    assert(g_oom_count == 0);
}

void
test_oom_context()
{
    printf("Testing Context storage OOM...\n");
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_test_oom_enable(0);
    csilk_set(c, "test", (void*)0x1);
    assert(csilk_get(c, "test") == nullptr);

    csilk_test_oom_reset();
    csilk_test_ctx_free(c);
}

void
test_oom_header_map()
{
    printf("Testing Header Map OOM...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_test_oom_enable(1); /* Struct allocated, but header entry fails */
    csilk_ctx_set_header(ctx, "Key", "Value");
    assert(csilk_ctx_get_header(ctx, "Key") == nullptr);

    csilk_test_oom_reset();
    csilk_test_ctx_free(ctx);
}

void
test_oom_ws_send()
{
    printf("Testing WS send OOM...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_io_loop_t* loop = csilk_io_default_loop();
    uv_tcp_t         client;
    uv_tcp_init(loop, &client);
    _csilk_set_internal_client(ctx, &client);

    csilk_test_oom_enable(0);
    csilk_ws_send(ctx, (uint8_t*)"payload", 7, 1);
    /* Should not crash */

    csilk_test_oom_reset();
    csilk_test_ctx_free(ctx);
}

int
main()
{
    test_oom_arena();
    test_oom_state_isolation();
    test_oom_context();
    test_oom_header_map();
    test_oom_ws_send();
    printf("All OOM tests passed!\n");
    return 0;
}
