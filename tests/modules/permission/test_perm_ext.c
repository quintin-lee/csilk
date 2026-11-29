#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/permission/perm.h"
#include "csilk/test/test.h"

static int driver_eval_called = 0;

static int
mock_eval(csilk_ctx_t* c, const char* perm, const char* res)
{
    (void)c;
    (void)res;
    driver_eval_called++;
    if (perm && strcmp(perm, "allow") == 0) {
        return 0;
    }
    return -1;
}

static csilk_perm_driver_t mock_driver = {.name = "ext_mock", .check = mock_eval};
static csilk_perm_driver_t null_check_driver = {.name = "null_check", .check = NULL};
static csilk_perm_driver_t extra_drivers[20];

static void
test_perm_require_allowed(void)
{
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_perm_register_driver("ext_mock", &mock_driver);
    csilk_perm_set_default("ext_mock");

    driver_eval_called = 0;
    csilk_perm_require(ctx, "allow", "any");
    assert(driver_eval_called == 1);
    assert(csilk_is_aborted(ctx) == 0);

    csilk_test_ctx_free(ctx);
}

static void
test_perm_require_forbidden(void)
{
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_perm_register_driver("ext_mock", &mock_driver);
    csilk_perm_set_default("ext_mock");

    driver_eval_called = 0;
    csilk_perm_require(ctx, "deny", NULL);
    assert(driver_eval_called == 1);
    assert(csilk_is_aborted(ctx) == 1);
    assert(csilk_get_status(ctx) == CSILK_STATUS_FORBIDDEN);

    csilk_test_ctx_free(ctx);
}

static void
test_perm_auto_middleware_null(void)
{
    csilk_perm_auto_middleware(nullptr);

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_perm_auto_middleware(ctx);
    assert(csilk_is_aborted(ctx) == 0);
    csilk_test_ctx_free(ctx);
}

static void
test_perm_registry_and_simple_edges(void)
{
    /* Invalid driver registration & lookup */
    assert(csilk_perm_register_driver(NULL, &mock_driver) == -1);
    assert(csilk_perm_register_driver("bad", NULL) == -1);
    assert(csilk_perm_get_driver(NULL) == NULL);
    assert(csilk_perm_get_driver("nonexistent_driver") == NULL);
    assert(csilk_perm_set_default("nonexistent_driver") == -1);
    assert(csilk_perm_get_driver("ext_mock") == &mock_driver);

    /* Driver with NULL check fails closed */
    assert(csilk_perm_register_driver("null_check", &null_check_driver) == 0);
    assert(csilk_perm_set_default("null_check") == 0);
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    assert(csilk_perm_check(ctx, "read", "doc:1") == -1);

    /* Simple driver validation edges */
    csilk_perm_simple_clear();
    assert(csilk_perm_simple_allow(NULL, "r", "x") == -1);
    assert(csilk_perm_simple_allow("u", NULL, "x") == -1);
    assert(csilk_perm_simple_allow("u", "r", NULL) == -1);

    assert(csilk_perm_set_default("simple") == 0);
    /* Non-prefix wildcard ending in '*' without ':' must only match literal */
    assert(csilk_perm_simple_allow("user", "read", "item*") == 0);
    csilk_set(ctx, "role", "user");
    assert(csilk_perm_check(ctx, "read", "item123") == -1);
    assert(csilk_perm_check(ctx, "read", "item*") == 0);

    /* Fill remaining simple rules up to MAX_RULES (128) */
    for (int i = 1; i < 128; i++) {
        assert(csilk_perm_simple_allow("user", "read", "r") == 0);
    }
    assert(csilk_perm_simple_allow("user", "read", "overflow") == -1);
    csilk_perm_simple_clear();
    csilk_test_ctx_free(ctx);

    /* Fill driver registry up to capacity (16) */
    char names[20][16];
    int  overflow_hit = 0;
    for (int i = 0; i < 20; i++) {
        snprintf(names[i], sizeof(names[i]), "extra_%d", i);
        extra_drivers[i].name = names[i];
        extra_drivers[i].check = mock_eval;
        if (csilk_perm_register_driver(names[i], &extra_drivers[i]) == -1) {
            overflow_hit = 1;
            break;
        }
    }
    assert(overflow_hit == 1);
}

int
main(void)
{
    csilk_perm_init();
    test_perm_require_allowed();
    test_perm_require_forbidden();
    test_perm_auto_middleware_null();
    test_perm_registry_and_simple_edges();
    printf("test_perm_ext: ALL PASSED\n");
    return 0;
}
