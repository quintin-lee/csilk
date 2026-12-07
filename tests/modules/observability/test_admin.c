/**
 * @file test_admin.c
 * @brief Tests for the admin dashboard module.
 * @copyright MIT License
 */
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../test_compat.h"
#include "csilk/observability/admin.h"
#include "csilk/app/app.h"
#include "csilk/core/json/json.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "csilk/observability/flamegraph.h"
#ifdef CSILK_HAS_DB
#include "csilk/drivers/db.h"
#endif

static int tests_run = 0;
static int tests_passed = 0;

#define PASS() (tests_run++, tests_passed++)
#define FAIL(msg)                                                                                  \
    do {                                                                                           \
        tests_run++;                                                                               \
        printf("  FAIL: %s\n", msg);                                                               \
    } while (0)

static csilk_ctx_t*
make_ctx(void)
{
    csilk_ctx_t* c = csilk_test_ctx_new();
    return c;
}

static void
free_ctx(csilk_ctx_t* c)
{
    csilk_test_ctx_free(c);
}

static void
test_admin_enable_metrics_collection(void)
{
    csilk_ctx_t* c = make_ctx();
    csilk_set(c, "_admin_metrics_enabled", (void*)(uintptr_t)1);
    void* v = csilk_get(c, "_admin_metrics_enabled");
    if ((int)(uintptr_t)v == 1) {
        PASS();
    } else {
        FAIL("admin metrics flag not set");
    }
    free_ctx(c);
}

static void
test_admin_stats_collection(void)
{
    csilk_ctx_t* c = make_ctx();

    csilk_set(c, "admin_total_requests", (void*)(uintptr_t)42);
    csilk_set(c, "admin_active_connections", (void*)(uintptr_t)7);

    void* reqs = csilk_get(c, "admin_total_requests");
    void* conns = csilk_get(c, "admin_active_connections");

    if ((int)(uintptr_t)reqs == 42 && (int)(uintptr_t)conns == 7) {
        PASS();
    } else {
        FAIL("admin stats values incorrect");
    }
    free_ctx(c);
}

static void
test_admin_ctx_storage_overflow(void)
{
    csilk_ctx_t* c = make_ctx();
    int          ok = 1;

    for (int i = 0; i < CSILK_MAX_STORAGE + 10; i++) {
        char key[16];
        snprintf(key, sizeof(key), "admin_k%d", i);
        csilk_set(c, key, (void*)(uintptr_t)(i + 1));
    }

    for (int i = 0; i < CSILK_MAX_STORAGE; i++) {
        char key[16];
        snprintf(key, sizeof(key), "admin_k%d", i);
        void* val = csilk_get(c, key);
        if (val == nullptr) {
            ok = 0;
            break;
        }
    }

    if (ok) {
        PASS();
    } else {
        FAIL("storage overflow lost keys");
    }
    free_ctx(c);
}

static void
dummy_admin_auth_mw(csilk_ctx_t* c)
{
    csilk_set(c, "admin_authenticated", (void*)(uintptr_t)1);
    csilk_next(c);
}

static void
test_admin_serve_requires_auth(void)
{
    csilk_app_t* app = csilk_app_new(nullptr);
    /* Unauthenticated csilk_admin_serve must refuse to register routes */
    csilk_admin_serve(app, "/admin");

    csilk_ctx_t* c = make_ctx();
    csilk_test_ctx_set_request(c, "GET", "/admin/stats");
    int matched = csilk_router_match_ctx(csilk_app_router(app), c);
    if (matched == 0) {
        PASS();
    } else {
        FAIL("csilk_admin_serve should not register unauthenticated routes");
    }
    free_ctx(c);
    csilk_app_free(app);
}

static void
test_admin_serve_secure_and_stats_endpoint(void)
{
    csilk_app_t* app = csilk_app_new(nullptr);
    csilk_admin_serve_secure(app, "/admin", dummy_admin_auth_mw);

    csilk_ctx_t* c = make_ctx();
    csilk_test_ctx_set_request(c, "GET", "/admin/stats");
    int matched = csilk_router_match_ctx(csilk_app_router(app), c);
    if (matched == 1) {
        csilk_next(c);
    }
    if (matched == 1 && csilk_ctx_get_status(c) == 200 &&
        (int)(uintptr_t)csilk_get(c, "admin_authenticated") == 1) {
        size_t        body_len = 0;
        const char*   body = csilk_ctx_get_response_body(c, &body_len);
        csilk_json_t* js = body ? csilk_json_parse_len(body, body_len) : nullptr;
        csilk_json_t* mq_js = js ? csilk_json_get(js, "mq") : nullptr;
        csilk_json_t* ai_js = js ? csilk_json_get(js, "ai") : nullptr;
        csilk_json_t* db_js = js ? csilk_json_get(js, "db") : nullptr;
        if (js && csilk_json_get(js, "total_requests") && mq_js &&
            csilk_json_get(mq_js, "published") && csilk_json_get(mq_js, "delivered") &&
            csilk_json_get(mq_js, "depth") && ai_js && csilk_json_get(ai_js, "requests") &&
            csilk_json_get(ai_js, "tokens") && csilk_json_get(ai_js, "errors") &&
            csilk_json_get(ai_js, "avg_duration") && db_js && csilk_json_get(db_js, "queries") &&
            csilk_json_get(db_js, "execs") && csilk_json_get(db_js, "errors") &&
            csilk_json_get(db_js, "avg_duration") && csilk_json_get(js, "sys") &&
            csilk_json_get(js, "security") && csilk_json_get(js, "process")) {
            PASS();
        } else {
            FAIL("admin /stats response missing expected JSON fields");
        }
        if (js) {
            csilk_json_free(js);
        }
    } else {
        FAIL("admin /stats route did not execute or return 200");
    }
    free_ctx(c);
    csilk_app_free(app);
}

static void
test_admin_stats_reflects_optional_subsystems(void)
{
#ifdef CSILK_HAS_DB
    csilk_db_init();
    csilk_db_pool_t* pool = csilk_db_pool_new("sqlite", ":memory:");
    assert(pool != nullptr);
    assert(csilk_db_exec(pool, "CREATE TABLE admin_t (id INTEGER);") == 0);
    csilk_db_pool_free(pool);
#endif

    csilk_app_t* app = csilk_app_new(nullptr);
    csilk_admin_serve_secure(app, "/admin", dummy_admin_auth_mw);

    csilk_ctx_t* c = make_ctx();
    csilk_test_ctx_set_request(c, "GET", "/admin/stats");
    int matched = csilk_router_match_ctx(csilk_app_router(app), c);
    assert(matched == 1);
    csilk_next(c);
    assert(csilk_ctx_get_status(c) == 200);

    size_t        body_len = 0;
    const char*   body = csilk_ctx_get_response_body(c, &body_len);
    csilk_json_t* js = body ? csilk_json_parse_len(body, body_len) : nullptr;
    assert(js != nullptr);

    int ok = 1;
#ifdef CSILK_HAS_DB
    csilk_json_t* db_js = csilk_json_get(js, "db");
    if (!db_js || csilk_json_get_number(db_js, "execs") < 1.0) {
        ok = 0;
    }
#endif
    if (ok) {
        PASS();
    } else {
        FAIL("admin /stats did not reflect active DB/AI telemetry");
    }

    csilk_json_free(js);
    free_ctx(c);
    csilk_app_free(app);
}

/* Minimal handler registered on the app so the topology collector has
 * non-admin routes to include alongside the admin group routes. */
static void
noop_app_handler(csilk_ctx_t* c)
{
    csilk_string(c, 200, "ok");
}

static void
test_admin_topology_endpoint(void)
{
    csilk_app_t* app = csilk_app_new(nullptr);
    csilk_app_get(app, "/echo", noop_app_handler);
    csilk_app_get(app, "/users/:id", noop_app_handler);
    csilk_admin_serve_secure(app, "/admin", dummy_admin_auth_mw);

    csilk_ctx_t* c = make_ctx();
    csilk_test_ctx_set_request(c, "GET", "/admin/topology");
    int matched = csilk_router_match_ctx(csilk_app_router(app), c);
    int ok = (matched == 1);
    if (ok) {
        csilk_next(c);
    }
    if (ok && csilk_ctx_get_status(c) == 200) {
        size_t        body_len = 0;
        const char*   body = csilk_ctx_get_response_body(c, &body_len);
        csilk_json_t* js = body ? csilk_json_parse_len(body, body_len) : nullptr;
        ok = js && csilk_json_is_array(js) && csilk_json_array_size(js) >= 3;
        /* Both our own app routes and the admin group routes must be present. */
        int found_admin = 0;
        for (size_t i = 0; ok && i < csilk_json_array_size(js); i++) {
            csilk_json_t* entry = csilk_json_array_get(js, i);
            if (!entry || !csilk_json_is_object(entry)) {
                continue;
            }
            const char* path = csilk_json_get_string(entry, "path");
            if (path && strcmp(path, "/admin/stats") == 0) {
                found_admin = 1;
            }
        }
        ok = ok && found_admin;
        if (js) {
            csilk_json_free(js);
        }
    }
    if (ok) {
        PASS();
    } else {
        FAIL("admin /topology response missing route entries or admin routes");
    }
    free_ctx(c);
    csilk_app_free(app);
}

typedef struct {
    csilk_app_t* app;
    int          port;
    atomic_int   ready;
} admin_test_srv_t;

static void
admin_test_srv_thread(void* arg)
{
    admin_test_srv_t* srv = (admin_test_srv_t*)arg;
    atomic_store(&srv->ready, 1);
    csilk_app_run(srv->app, srv->port);
}

static int
admin_pick_ephemeral_port(void)
{
    csilk_socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == CSILK_INVALID_SOCKET) {
        return -1;
    }
    csilk_test_set_sock_reuseaddr(sock);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    int port = -1;
    if (bind(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (getsockname(sock, (struct sockaddr*)&addr, &len) == 0) {
            port = ntohs(addr.sin_port);
        }
    }
    csilk_close_socket(sock);
    return port;
}

static csilk_socket_t
admin_connect_localhost(int port)
{
    for (int attempt = 0; attempt < 50; attempt++) {
        csilk_socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock == CSILK_INVALID_SOCKET) {
            return CSILK_INVALID_SOCKET;
        }
        struct sockaddr_in addr = {0};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons((uint16_t)port);
        if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            return sock;
        }
        csilk_close_socket(sock);
        csilk_sleep_ms(10);
    }
    return CSILK_INVALID_SOCKET;
}

static void
test_admin_profile_async_response(void)
{
    int port = admin_pick_ephemeral_port();
    assert(port > 0);

    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    csilk_config_t*       full_cfg = csilk_app_config(app);
    csilk_server_config_t cfg = full_cfg->server;
    free(full_cfg);
    /* Keep single worker for lightweight unit test */
    cfg.worker_threads = 1;
    csilk_app_set_server_config(app, cfg);
    csilk_admin_serve_secure(app, "/admin", dummy_admin_auth_mw);

    admin_test_srv_t srv = {app, port, 0};
    csilk_thread_t   tid;
    assert(csilk_thread_create(&tid, admin_test_srv_thread, &srv) == 0);
    while (!atomic_load(&srv.ready)) {
        csilk_thread_yield();
    }

    csilk_socket_t sock = admin_connect_localhost(port);
    if (sock == CSILK_INVALID_SOCKET) {
        csilk_server_stop(csilk_app_server(app));
        csilk_thread_join(&tid);
        csilk_app_free(app);
        FAIL("could not connect to admin test server");
        return;
    }

    const char* req = "GET /admin/profile HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    ptrdiff_t   sent = csilk_test_send(sock, req, strlen(req), 0);
    assert(sent == (ptrdiff_t)strlen(req));

    csilk_test_set_sock_timeout_ms(sock, 3000);

    char   buf[4096];
    size_t total = 0;
    buf[0] = '\0';
    while (total < sizeof(buf) - 1) {
        ptrdiff_t n = csilk_test_recv(sock, buf + total, sizeof(buf) - 1 - total, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
        buf[total] = '\0';
        if (strstr(buf, "\r\n\r\n") && (strstr(buf, "</svg>") || strstr(buf, "No samples"))) {
            break;
        }
    }
    buf[total] = '\0';
    csilk_close_socket(sock);

    csilk_server_stop(csilk_app_server(app));
    csilk_thread_join(&tid);
    csilk_app_free(app);

    if (total > 0 && (strstr(buf, "HTTP/1.1 200") != nullptr ||
                      strstr(buf, "No samples collected") != nullptr)) {
        PASS();
    } else {
        FAIL("admin /profile async response missing or timed out");
    }
}

static void
test_admin_profile_disconnect_before_complete_no_uaf(void)
{
    int port = admin_pick_ephemeral_port();
    assert(port > 0);

    csilk_app_t*          app = csilk_app_new(nullptr);
    csilk_config_t*       full_cfg = csilk_app_config(app);
    csilk_server_config_t cfg = full_cfg->server;
    free(full_cfg);
    cfg.worker_threads = 1;
    /* Short request timeout forces on_close() BEFORE 150ms sampler finishes */
    cfg.read_timeout_ms = 30;
    cfg.request_timeout_ms = 30;
    csilk_app_set_server_config(app, cfg);
    csilk_admin_serve_secure(app, "/admin", dummy_admin_auth_mw);

    admin_test_srv_t srv = {app, port, 0};
    csilk_thread_t   tid;
    assert(csilk_thread_create(&tid, admin_test_srv_thread, &srv) == 0);
    while (!atomic_load(&srv.ready)) {
        csilk_thread_yield();
    }

    csilk_socket_t sock = admin_connect_localhost(port);
    assert(sock != CSILK_INVALID_SOCKET);

    const char* req = "GET /admin/profile HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    ptrdiff_t   sent = csilk_test_send(sock, req, strlen(req), 0);
    assert(sent == (ptrdiff_t)strlen(req));

    /* Close client socket immediately and wait for timeout + sampler completion */
    csilk_close_socket(sock);
    csilk_sleep_ms(220);

    csilk_server_stop(csilk_app_server(app));
    csilk_thread_join(&tid);
    csilk_app_free(app);
    PASS();
}

static void
test_admin_flamegraph_server_stop_cancels_sampler(void)
{
    int port = admin_pick_ephemeral_port();
    assert(port > 0);

    csilk_app_t*          app = csilk_app_new(nullptr);
    csilk_config_t*       full_cfg = csilk_app_config(app);
    csilk_server_config_t cfg = full_cfg->server;
    free(full_cfg);
    cfg.worker_threads = 1;
    csilk_app_set_server_config(app, cfg);
    csilk_admin_serve_secure(app, "/admin", dummy_admin_auth_mw);

    admin_test_srv_t srv = {app, port, 0};
    csilk_thread_t   tid;
    assert(csilk_thread_create(&tid, admin_test_srv_thread, &srv) == 0);
    while (!atomic_load(&srv.ready)) {
        csilk_thread_yield();
    }

    csilk_socket_t sock = admin_connect_localhost(port);
    assert(sock != CSILK_INVALID_SOCKET);

    /* /admin/flamegraph starts a 5-second profiler; stopping the server mid-flight
     * must cancel and join the sampler cleanly without waiting 5s or triggering UAF. */
    const char* req =
        "GET /admin/flamegraph HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    ptrdiff_t sent = csilk_test_send(sock, req, strlen(req), 0);
    assert(sent == (ptrdiff_t)strlen(req));
    csilk_sleep_ms(40);
    csilk_close_socket(sock);

    csilk_server_stop(csilk_app_server(app));
    csilk_thread_join(&tid);
    csilk_app_free(app);
    assert(csilk_flamegraph_is_running() == 0);
    PASS();
}

int
main(void)
{
    assert(csilk_winsock_init() == 0);
    csilk_test_ignore_sigpipe();
    printf("=== Admin Module Tests ===\n\n");

    test_admin_enable_metrics_collection();
    test_admin_stats_collection();
    test_admin_ctx_storage_overflow();
    test_admin_serve_requires_auth();
    test_admin_serve_secure_and_stats_endpoint();
    test_admin_stats_reflects_optional_subsystems();
    test_admin_profile_async_response();
    test_admin_profile_disconnect_before_complete_no_uaf();
    test_admin_flamegraph_server_stop_cancels_sampler();
    test_admin_topology_endpoint();

    printf("\n=== Results: %d passed, %d failed ===\n", tests_passed, tests_run - tests_passed);
    return (tests_passed == tests_run) ? EXIT_SUCCESS : EXIT_FAILURE;
}
