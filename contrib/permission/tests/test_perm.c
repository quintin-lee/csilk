#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/json/json.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/permission/perm.h"
#include "test_perm_loopback.h"

static int driver_eval_called = 0;

static int
mock_eval(csilk_ctx_t* c, const char* perm, const char* res)
{
    driver_eval_called++;
    const char* role = (const char*)csilk_get(c, "role");

    if (role && strcmp(role, "admin") == 0) {
        return 0;
    }
    if (perm && strcmp(perm, "read") == 0 && res && strcmp(res, "public") == 0) {
        return 0;
    }
    return -1;
}

static csilk_perm_driver_t mock_driver = {.name = "mock", .check = mock_eval};

static void
handler_simple_no_role(csilk_ctx_t* c)
{
    csilk_perm_simple_init();
    csilk_perm_set_default("simple");
    csilk_perm_require(c, "read", "users:1");
    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_FORBIDDEN);
}

static void
handler_simple_role_and_jwt(csilk_ctx_t* c)
{
    csilk_perm_simple_clear();
    csilk_perm_simple_init();
    csilk_perm_set_default("simple");

    /* Role from csilk_get + prefix match */
    csilk_set(c, "role", "user");
    csilk_perm_simple_allow("user", "read", "articles:*");
    csilk_perm_require(c, "read", "articles:42");
    assert(csilk_is_aborted(c) == 0);
    assert(csilk_perm_check(c, "write", "articles:42") == -1);
    assert(csilk_perm_check(c, "read", "users:123") == -1);
    assert(csilk_perm_check(c, "delete", "server") == -1);

    /* Exact match */
    csilk_perm_simple_allow("user", "read", "secret");
    assert(csilk_perm_check(c, "read", "secret") == 0);
    assert(csilk_perm_check(c, "read", "secret2") == -1);

    /* Wildcard role */
    csilk_set(c, "role", "guest");
    csilk_perm_simple_allow("*", "view", "landing");
    assert(csilk_perm_check(c, "view", "landing") == 0);

    /* Wildcard permission */
    csilk_set(c, "role", "admin");
    csilk_perm_simple_allow("admin", "*", "*");
    assert(csilk_perm_check(c, "anything", "anywhere") == 0);

    /* Role from jwt_payload */
    csilk_set(c, "role", nullptr);
    csilk_json_t* jwt = csilk_json_object();
    csilk_json_add_string(jwt, "role", "editor");
    csilk_set(c, "jwt_payload", jwt);
    csilk_perm_simple_allow("editor", "edit", "*");
    assert(csilk_perm_check(c, "edit", "any") == 0);
    csilk_json_free(jwt);

    /* Re-init after clear */
    csilk_set(c, "jwt_payload", nullptr);
    csilk_set(c, "role", "user");
    csilk_perm_simple_clear();
    assert(csilk_perm_check(c, "read", "articles:99") == -1);
    csilk_perm_simple_init();
    csilk_perm_simple_allow("user", "write", "orders:*");
    assert(csilk_perm_check(c, "write", "orders:77") == 0);
    assert(csilk_perm_check(c, "read", "articles:99") == -1);

    /* Deny abort on require */
    csilk_perm_require(c, "write", "articles:42");
    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_FORBIDDEN);
}

static void
handler_custom_driver(csilk_ctx_t* c)
{
    csilk_perm_register_driver("mock", &mock_driver);
    csilk_perm_set_default("mock");

    csilk_set(c, "role", "admin");
    driver_eval_called = 0;
    csilk_perm_require(c, "any", "any");
    assert(driver_eval_called == 1);
    assert(csilk_is_aborted(c) == 0);

    csilk_set(c, "role", "guest");
    assert(csilk_perm_check(c, "read", "public") == 0);
    csilk_perm_require(c, "read", "private");
    assert(csilk_is_aborted(c) == 1);
}

static void
handler_route_perm_meta(csilk_ctx_t* c)
{
    assert(strcmp(csilk_ctx_get_handler_perm_required(c), "read") == 0);
    assert(strcmp(csilk_ctx_get_handler_perm_resource(c), "resource") == 0);
    csilk_string(c, 200, "meta-ok");
}

static void
role_and_auto_mw(csilk_ctx_t* c)
{
    const char* role = csilk_ctx_get_header(c, "X-Test-Role");
    if (role) {
        csilk_set(c, "role", (void*)role);
    }
    csilk_perm_auto_middleware(c);
    if (!csilk_is_aborted(c)) {
        csilk_next(c);
    }
}

static void
handler_auto_ok(csilk_ctx_t* c)
{
    csilk_string(c, 200, "auto-ok");
}

static void
perm_init_worker(void* arg)
{
    (void)arg;
    csilk_perm_init();
    assert(csilk_perm_check(nullptr, "read", "doc:1") == -1);
}

static void
test_perm_concurrent_init_check(void)
{
    csilk_thread_t tids[4];
    for (int i = 0; i < 4; i++) {
        assert(csilk_thread_create(&tids[i], perm_init_worker, nullptr) == 0);
    }
    for (int i = 0; i < 4; i++) {
        assert(csilk_thread_join(&tids[i]) == 0);
    }
    printf("test_perm_concurrent_init_check passed\n");
}

int
main(void)
{
    csilk_perm_init();
    test_perm_concurrent_init_check();

    /* Part 1: Direct permission & custom driver assertions inside live request contexts */
    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    csilk_app_get(app, "/no-role", handler_simple_no_role);
    csilk_app_get(app, "/role-jwt", handler_simple_role_and_jwt);
    csilk_app_get(app, "/custom-driver", handler_custom_driver);
    csilk_app_add_route_perm(
        app, "GET", "/route-perm", handler_route_perm_meta, "read", "resource");
    csilk_app_add_route_extended_perm(app,
                                      "GET",
                                      "/route-ext-perm",
                                      handler_route_perm_meta,
                                      nullptr,
                                      nullptr,
                                      nullptr,
                                      nullptr,
                                      "read",
                                      "resource");

    int             port = perm_test_pick_port();
    perm_test_srv_t srv = {.app = app, .port = port};
    csilk_thread_t  th;
    assert(csilk_thread_create(&th, perm_test_srv_thread, &srv) == 0);

    char resp[4096];
    assert(perm_test_http_get(port, "/no-role", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "403") != nullptr);

    assert(perm_test_http_get(port, "/role-jwt", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "403") != nullptr);

    assert(perm_test_http_get(port, "/custom-driver", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "403") != nullptr);

    assert(perm_test_http_get(port, "/route-perm", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200") != nullptr && strstr(resp, "meta-ok") != nullptr);

    assert(perm_test_http_get(port, "/route-ext-perm", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200") != nullptr && strstr(resp, "meta-ok") != nullptr);

    csilk_server_stop(csilk_app_server(app));
    csilk_thread_join(&th);
    csilk_app_free(app);

    /* Part 2: Auto-middleware enforcement via route perm metadata */
    csilk_perm_simple_clear();
    csilk_perm_simple_init();
    csilk_perm_set_default("simple");
    csilk_perm_simple_allow("admin", "write", "articles:*");

    csilk_app_t* auto_app = csilk_app_new(nullptr);
    assert(auto_app != nullptr);
    csilk_app_use(auto_app, role_and_auto_mw);
    csilk_app_add_route_perm(
        auto_app, "GET", "/articles/edit", handler_auto_ok, "write", "articles:42");
    csilk_app_add_route_perm(
        auto_app, "GET", "/users/delete", handler_auto_ok, "delete", "users:1");
    csilk_app_get(auto_app, "/public", handler_auto_ok);

    int             port2 = perm_test_pick_port();
    perm_test_srv_t srv2 = {.app = auto_app, .port = port2};
    assert(csilk_thread_create(&th, perm_test_srv_thread, &srv2) == 0);

    assert(perm_test_http_get(
               port2, "/articles/edit", "X-Test-Role: admin\r\n", resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200") != nullptr && strstr(resp, "auto-ok") != nullptr);

    assert(perm_test_http_get(port2, "/users/delete", "X-Test-Role: user\r\n", resp, sizeof(resp)) >
           0);
    assert(strstr(resp, "403") != nullptr);

    assert(perm_test_http_get(port2, "/public", nullptr, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200") != nullptr && strstr(resp, "auto-ok") != nullptr);

    csilk_server_stop(csilk_app_server(auto_app));
    csilk_thread_join(&th);
    csilk_app_free(auto_app);

    printf("test_perm: ALL PASSED\n");
    return 0;
}
