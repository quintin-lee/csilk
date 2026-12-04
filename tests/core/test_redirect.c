#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "internal/internal.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

static void
test_redirect_basic()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_redirect(c, CSILK_STATUS_FOUND, "/new-location");

    assert(csilk_ctx_get_status(c) == CSILK_STATUS_FOUND);
    assert(csilk_is_aborted(c) == 1);

    const char* loc = csilk_ctx_get_response_header(c, "Location");
    assert(loc != nullptr);
    assert(strcmp(loc, "/new-location") == 0);

    csilk_test_ctx_free(c);
    printf("test_redirect_basic passed\n");
}

static void
test_redirect_simple()
{
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_redirect_simple(c, "/redirect-simple");

    assert(csilk_ctx_get_status(c) == CSILK_STATUS_FOUND);
    assert(csilk_is_aborted(c) == 1);

    const char* loc = csilk_ctx_get_response_header(c, "Location");
    assert(loc != nullptr);
    assert(strcmp(loc, "/redirect-simple") == 0);

    csilk_test_ctx_free(c);
    printf("test_redirect_simple passed\n");
}

static void
test_redirect_status_codes()
{
    int codes[] = {
        CSILK_STATUS_MOVED_PERMANENTLY,
        CSILK_STATUS_FOUND,
        CSILK_STATUS_TEMPORARY_REDIRECT,
    };

    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        csilk_ctx_t* c = csilk_test_ctx_new();

        csilk_redirect(c, codes[i], "/target");

        assert(csilk_ctx_get_status(c) == codes[i]);
        assert(csilk_is_aborted(c) == 1);

        const char* loc = csilk_ctx_get_response_header(c, "Location");
        assert(loc != nullptr);
        assert(strcmp(loc, "/target") == 0);

        csilk_test_ctx_free(c);
    }
    printf("test_redirect_status_codes passed\n");
}

static void
test_redirect_null_safety()
{
    csilk_redirect(nullptr, CSILK_STATUS_FOUND, "/nowhere");
    csilk_redirect_simple(nullptr, "/nowhere");

    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_redirect(c, CSILK_STATUS_FOUND, nullptr);
    assert(csilk_is_aborted(c) == 0);
    assert(csilk_ctx_get_status(c) == 0);

    csilk_test_ctx_free(c);
    printf("test_redirect_null_safety passed\n");
}

static void
test_redirect_control_char_bypass_blocked(void)
{
    const char* bypasses[] = {
        "ht\ttp://evil.com",
        "\x01//evil.com",
        "j\navascript:alert(1)",
        "  \\//evil.com",
        "da\x07ta:text/html,hi",
    };
    for (size_t i = 0; i < sizeof(bypasses) / sizeof(bypasses[0]); i++) {
        csilk_ctx_t* c = csilk_test_ctx_new();
        csilk_redirect(c, CSILK_STATUS_FOUND, bypasses[i]);
        assert(csilk_ctx_get_status(c) == 400);
        assert(csilk_ctx_get_response_header(c, "Location") == nullptr);
        csilk_test_ctx_free(c);
    }
    printf("test_redirect_control_char_bypass_blocked passed\n");
}

int
main()
{
    test_redirect_basic();
    test_redirect_simple();
    test_redirect_status_codes();
    test_redirect_null_safety();
    test_redirect_control_char_bypass_blocked();
    printf("test_redirect: ALL PASSED\n");
    return 0;
}
