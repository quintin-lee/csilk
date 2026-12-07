#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/permission/perm.h"
#include "test_perm_loopback.h"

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
static csilk_perm_driver_t null_check_driver = {.name = "null_check", .check = nullptr};
static csilk_perm_driver_t extra_drivers[20];

static void
handler_require_allowed(csilk_ctx_t* c)
{
    driver_eval_called = 0;
    csilk_perm_require(c, "allow", "any");
    assert(driver_eval_called == 1);
    assert(csilk_is_aborted(c) == 0);
    csilk_string(c, 200, "allowed");
}

static void
handler_require_forbidden(csilk_ctx_t* c)
{
    driver_eval_called = 0;
    csilk_perm_require(c, "deny", nullptr);
    assert(driver_eval_called == 1);
    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_FORBIDDEN);
}

static void
handler_auto_noop_and_edges(csilk_ctx_t* c)
{
    csilk_perm_auto_middleware(nullptr);
    csilk_perm_auto_middleware(c);
    assert(csilk_is_aborted(c) == 0);

    assert(csilk_perm_register_driver("null_check", &null_check_driver) == 0);
    assert(csilk_perm_set_default("null_check") == 0);
    assert(csilk_perm_check(c, "read", "doc:1") == -1);

    assert(csilk_perm_set_default("simple") == 0);
    assert(csilk_perm_simple_allow("user", "read", "item*") == 0);
    csilk_set(c, "role", "user");
    assert(csilk_perm_check(c, "read", "item123") == -1);
    assert(csilk_perm_check(c, "read", "item*") == 0);

    csilk_string(c, 200, "edges-ok");
}

static void
test_perm_registry_and_simple_edges(void)
{
    assert(csilk_perm_register_driver(nullptr, &mock_driver) == -1);
    assert(csilk_perm_register_driver("bad", nullptr) == -1);
    assert(csilk_perm_get_driver(nullptr) == nullptr);
    assert(csilk_perm_get_driver("nonexistent_driver") == nullptr);
    assert(csilk_perm_set_default("nonexistent_driver") == -1);
    assert(csilk_perm_get_driver("ext_mock") == &mock_driver);

    csilk_perm_simple_clear();
    assert(csilk_perm_simple_allow(nullptr, "r", "x") == -1);
    assert(csilk_perm_simple_allow("u", nullptr, "x") == -1);
    assert(csilk_perm_simple_allow("u", "r", nullptr) == -1);

    for (int i = 0; i < 128; i++) {
        assert(csilk_perm_simple_allow("user", "read", "r") == 0);
    }
    assert(csilk_perm_simple_allow("user", "read", "overflow") == -1);
    csilk_perm_simple_clear();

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
    assert(csilk_perm_register_driver("ext_mock", &mock_driver) == 0);
    assert(csilk_perm_set_default("ext_mock") == 0);

    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    csilk_app_get(app, "/allow", handler_require_allowed);
    csilk_app_get(app, "/deny", handler_require_forbidden);
    csilk_app_get(app, "/edges", handler_auto_noop_and_edges);

    int             port = perm_test_pick_port();
    perm_test_srv_t srv = {.app = app, .port = port};
    csilk_thread_t  th;
    assert(csilk_thread_create(&th, perm_test_srv_thread, &srv) == 0);

    char resp[4096];
    assert(perm_test_http_get(port, "/allow", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200") != nullptr && strstr(resp, "allowed") != nullptr);

    assert(perm_test_http_get(port, "/deny", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "403") != nullptr);

    assert(perm_test_http_get(port, "/edges", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200") != nullptr && strstr(resp, "edges-ok") != nullptr);

    csilk_server_stop(csilk_app_server(app));
    csilk_thread_join(&th);
    csilk_app_free(app);

    test_perm_registry_and_simple_edges();
    printf("test_perm_ext: ALL PASSED\n");
    return 0;
}
