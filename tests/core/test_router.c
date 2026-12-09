#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"

void
mock_handler1(csilk_ctx_t* c)
{
    (void)c;
}
void
mock_handler2(csilk_ctx_t* c)
{
    (void)c;
}

void
test_router_simd()
{
    printf("Testing SIMD routing paths...\n");
    csilk_router_t* r = csilk_router_new();
    csilk_handler_t h1[] = {mock_handler1};

    /* Long segment (>32 chars) for AVX2 */
    const char* long_path = "/this_is_a_very_long_path_segment_that_should_trigger_avx2_matching";
    csilk_router_add(r, "GET", long_path, h1, 1);

    csilk_handler_t* matched = csilk_router_match(r, "GET", long_path);
    assert(matched != nullptr && matched[0] == mock_handler1);

    /* Test with prefix match but different tail */
    assert(csilk_router_match(
               r, "GET", "/this_is_a_very_long_path_segment_that_should_trigger_avx2_matchinx") ==
           nullptr);

    /* Extra long segment (>64 chars) for AVX-512 */
    const char* extra_long_path = "/this_is_an_extremely_long_path_segment_specifically_"
                                  "designed_to_trigger_avx512_vectorized_matching";
    csilk_router_add(r, "GET", extra_long_path, h1, 1);

    matched = csilk_router_match(r, "GET", extra_long_path);
    assert(matched != nullptr && matched[0] == mock_handler1);

    assert(csilk_router_match(r,
                              "GET",
                              "/this_is_an_extremely_long_path_segment_specifically_designed_"
                              "to_trigger_avx512_vectorized_matchinx") == nullptr);

    csilk_router_free(r);
    printf("test_router_simd passed!\n");
}

static void
test_router_many_static_children(void)
{
    csilk_router_t* router = csilk_router_new();
    assert(router != nullptr);
    csilk_handler_t handlers[] = {mock_handler1};
    char            route[64];
    char            path[64];
    for (int i = 0; i < 64; i++) {
        snprintf(route, sizeof(route), "/api/item_%02d/detail", i);
        assert(csilk_router_add(router, "GET", route, handlers, 1) == 0);
    }
    for (int i = 0; i < 64; i++) {
        snprintf(path, sizeof(path), "/api/item_%02d/detail", i);
        assert(csilk_router_match(router, "GET", path) != nullptr);
    }
    assert(csilk_router_match(router, "GET", "/api/item_99/detail") == nullptr);
    csilk_router_free(router);
}

static int g_over32_mw_calls = 0;
static int g_over32_sec_sentinel = 0;
static int g_over32_target_calls = 0;

static void
mw_over32_pass(csilk_ctx_t* c)
{
    g_over32_mw_calls++;
    csilk_next(c);
}

static void
mw_over32_security_sentinel(csilk_ctx_t* c)
{
    g_over32_sec_sentinel++;
    csilk_next(c);
}

static void
handler_over32_target(csilk_ctx_t* c)
{
    (void)c;
    g_over32_target_calls++;
}

static void
test_router_compile_over_32_middlewares(void)
{
    printf("Testing csilk_router_compile with >32 global middlewares...\n");
    csilk_router_t* r = csilk_router_new();
    assert(r != nullptr);

    csilk_handler_t target[] = {handler_over32_target};
    assert(csilk_router_add(r, "GET", "/sec", target, 1) == 0);

    csilk_handler_t mws[40];
    for (int i = 0; i < 39; i++) {
        mws[i] = mw_over32_pass;
    }
    mws[39] = mw_over32_security_sentinel;

    assert(csilk_router_compile(r, mws, 40) == 0);

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    assert(ctx != nullptr);
    csilk_test_ctx_set_request(ctx, "GET", "/sec");
    assert(csilk_router_match_ctx(r, ctx) == 1);

    g_over32_mw_calls = 0;
    g_over32_sec_sentinel = 0;
    g_over32_target_calls = 0;
    csilk_next(ctx);
    assert(g_over32_mw_calls == 39);
    assert(g_over32_sec_sentinel == 1);
    assert(g_over32_target_calls == 1);
    csilk_test_ctx_free(ctx);

    /* Routes added after compile must also inherit all 40 global middlewares. */
    assert(csilk_router_add(r, "GET", "/sec_after", target, 1) == 0);
    ctx = csilk_test_ctx_new();
    assert(ctx != nullptr);
    csilk_test_ctx_set_request(ctx, "GET", "/sec_after");
    assert(csilk_router_match_ctx(r, ctx) == 1);

    g_over32_mw_calls = 0;
    g_over32_sec_sentinel = 0;
    g_over32_target_calls = 0;
    csilk_next(ctx);
    assert(g_over32_mw_calls == 39);
    assert(g_over32_sec_sentinel == 1);
    assert(g_over32_target_calls == 1);
    csilk_test_ctx_free(ctx);

    /* Invalid NULL array with non-zero count must fail and preserve existing middlewares. */
    assert(csilk_router_compile(r, nullptr, 5) == -1);
    csilk_handler_t* preserved = csilk_router_match(r, "GET", "/sec");
    assert(preserved != nullptr && preserved[39] == mw_over32_security_sentinel);

    /* Explicit count=0 clears global middlewares. */
    assert(csilk_router_compile(r, nullptr, 0) == 0);
    csilk_handler_t* cleared = csilk_router_match(r, "GET", "/sec");
    assert(cleared != nullptr && cleared[0] == handler_over32_target && cleared[1] == nullptr);

    csilk_router_free(r);
    printf("test_router_compile_over_32_middlewares passed!\n");
}

int
main()
{
    test_router_many_static_children();
    test_router_simd();
    test_router_compile_over_32_middlewares();
    csilk_router_t* r = csilk_router_new();
    assert(r != nullptr);

    csilk_handler_t h1[] = {mock_handler1};
    csilk_handler_t h2[] = {mock_handler2};

    // Boundary cases for adding routes
    csilk_router_add(nullptr, "GET", "/hello", h1, 1);
    csilk_router_add(r, nullptr, "/hello", h1, 1);
    csilk_router_add(r, "GET", nullptr, h1, 1);
    csilk_router_add(r, "GET", "/hello", nullptr, 1);

    csilk_router_add(r, "GET", "/hello", h1, 1);
    csilk_router_add(r, "POST", "/submit", h2, 1);

    csilk_handler_t* matched;

    // Boundary cases for matching
    matched = csilk_router_match(nullptr, "GET", "/hello");
    assert(matched == nullptr);
    matched = csilk_router_match(r, nullptr, "/hello");
    assert(matched == nullptr);
    matched = csilk_router_match(r, "GET", nullptr);
    assert(matched == nullptr);

    matched = csilk_router_match(r, "GET", "/hello");
    assert(matched != nullptr && matched[0] == mock_handler1);

    matched = csilk_router_match(r, "POST", "/submit");
    assert(matched != nullptr && matched[0] == mock_handler2);

    assert(csilk_router_match(r, "GET", "/notfound") == nullptr);
    assert(csilk_router_match(r, "POST", "/hello") == nullptr);

    // Match root path corner case
    csilk_router_add(r, "GET", "/", h1, 1);
    matched = csilk_router_match(r, "GET", "/");
    assert(matched != nullptr && matched[0] == mock_handler1);

    csilk_router_free(r);

    // Test double free safety
    csilk_router_free(nullptr);

    printf("test_router passed!\n");
    return 0;
}
