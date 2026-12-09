#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/wasm/plugin.h"
#include "test_http_loopback.h"

static void
test_wasm_plugin_load_invalid()
{
    printf("Testing invalid WASM plugin loading...\n");
    const uint8_t        invalid_wasm[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
    csilk_wasm_plugin_t* plugin = csilk_wasm_plugin_load(invalid_wasm, sizeof(invalid_wasm));
    assert(plugin == NULL);
    assert(csilk_wasm_plugin_load(NULL, 10) == NULL);
    assert(csilk_wasm_plugin_load(invalid_wasm, 4) == NULL);
    printf("test_wasm_plugin_load_invalid: PASS\n");
}

static void
test_wasm_plugin_load_valid()
{
    printf("Testing valid WASM plugin loading...\n");
    const uint8_t        valid_wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    csilk_wasm_plugin_t* plugin = csilk_wasm_plugin_load(valid_wasm, sizeof(valid_wasm));
    assert(plugin != NULL);
    assert(csilk_wasm_plugin_is_valid(plugin) == 1);

    size_t      sz = 0;
    const void* raw = csilk_wasm_plugin_get_raw_bytes(plugin, &sz);
    assert(raw != NULL);
    assert(sz == 8);

    csilk_wasm_plugin_free(plugin);
    printf("test_wasm_plugin_load_valid: PASS\n");
}

static void
wasm_host_api_handler(csilk_ctx_t* ctx)
{
    int res = csilk_wasm_host_set_header(ctx, "X-WASM-Filter", "PASSED");
    assert(res == 0);
    const char* val = csilk_wasm_host_get_header(ctx, "X-WASM-Filter");
    assert(val != NULL);
    assert(strcmp(val, "PASSED") == 0);

    const char* param = csilk_wasm_host_get_param(ctx, "user");
    assert(param != NULL);
    assert(strcmp(param, "alice") == 0);

    res = csilk_wasm_host_set_status(ctx, 403);
    assert(res == 0);
    assert(csilk_ctx_get_status(ctx) == 403);
    csilk_wasm_host_set_body(ctx, "forbidden", 9);
}

static void
test_wasm_host_api()
{
    printf("Testing WASM Host C-ABI context interaction...\n");

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    csilk_app_get(app, "/test/:user", wasm_host_api_handler);

    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, NULL, _csilk_test_srv_thread, &args) == 0);

    char resp[4096] = {0};
    int  n = csilk_test_http_request(port, "GET", "/test/alice", NULL, resp, sizeof(resp));
    assert(n > 0);
    assert(strstr(resp, "403") != NULL);
    assert(strstr(resp, "X-WASM-Filter: PASSED") != NULL ||
           strstr(resp, "x-wasm-filter: PASSED") != NULL);

    csilk_server_stop(srv);
    pthread_join(tid, NULL);
    csilk_app_free(app);

    printf("test_wasm_host_api: PASS\n");
}

static void
test_wasm_shared_mem()
{
    printf("Testing WASM zero-copy shared memory mapping...\n");

    const uint8_t        valid_wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    csilk_wasm_plugin_t* plugin = csilk_wasm_plugin_load(valid_wasm, sizeof(valid_wasm));
    assert(plugin != NULL);

    char host_buf[256] = "Shared Memory Data";
    assert(csilk_wasm_plugin_map_memory(plugin, host_buf, sizeof(host_buf)) == 0);

    size_t mapped_len = 0;
    void*  mapped_ptr = csilk_wasm_host_get_mapped_buffer(plugin, &mapped_len);
    assert(mapped_ptr == host_buf);
    assert(mapped_len == sizeof(host_buf));
    assert(strcmp((const char*)mapped_ptr, "Shared Memory Data") == 0);

    csilk_wasm_plugin_free(plugin);
    printf("test_wasm_shared_mem: PASS\n");
}

static void
wasm_ext_host_api_handler(csilk_ctx_t* ctx)
{
    assert(strcmp(csilk_wasm_host_get_method(ctx), "POST") == 0);
    assert(strcmp(csilk_wasm_host_get_path(ctx), "/api/v1/wasm-test") == 0);

    size_t      body_len = 0;
    const char* body = csilk_wasm_host_get_body(ctx, &body_len);
    assert(body != NULL);
    assert(body_len == 15);
    assert(strncmp(body, "{\"ping\":\"pong\"}", 15) == 0);

    assert(csilk_wasm_host_set_body(ctx, "{\"ok\":true}", 11) == 0);
    size_t      res_len = 0;
    const char* res_body = csilk_ctx_get_response_body(ctx, &res_len);
    assert(res_body != NULL && res_len == 11);
    assert(strncmp(res_body, "{\"ok\":true}", 11) == 0);

    csilk_wasm_host_log(2, "Test message from WASM plugin");
    csilk_ctx_set_status(ctx, 200);
}

static void
test_wasm_extended_host_api(void)
{
    printf("Testing WASM extended Host APIs (body, method, path, log)...\n");

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    csilk_app_post(app, "/api/v1/wasm-test", wasm_ext_host_api_handler);

    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, NULL, _csilk_test_srv_thread, &args) == 0);

    char resp[4096] = {0};
    int  n = csilk_test_http_request(
        port, "POST", "/api/v1/wasm-test", "{\"ping\":\"pong\"}", resp, sizeof(resp));
    assert(n > 0);
    assert(strstr(resp, "{\"ok\":true}") != NULL);

    csilk_server_stop(srv);
    pthread_join(tid, NULL);
    csilk_app_free(app);

    printf("test_wasm_extended_host_api: PASS\n");
}

static void
test_wasm_section_validation(void)
{
    printf("Testing WASM binary section format validation...\n");

    uint8_t wasm_with_section[14] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x00, 0x04, 't', 'e', 's', 't'};
    csilk_wasm_plugin_t* p1 = csilk_wasm_plugin_load(wasm_with_section, sizeof(wasm_with_section));
    assert(p1 != NULL);
    csilk_wasm_plugin_free(p1);

    uint8_t wasm_invalid_sec[10] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x0f, 0x01};
    csilk_wasm_plugin_t* p2 = csilk_wasm_plugin_load(wasm_invalid_sec, sizeof(wasm_invalid_sec));
    assert(p2 == NULL);

    uint8_t wasm_overflow_sec[10] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x7f};
    csilk_wasm_plugin_t* p3 = csilk_wasm_plugin_load(wasm_overflow_sec, sizeof(wasm_overflow_sec));
    assert(p3 == NULL);
    printf("test_wasm_section_validation: PASS\n");
}

static csilk_handler_t g_test_mw = NULL;
static csilk_handler_t g_test_mw_trap = NULL;

static void
run_filter_handler(csilk_ctx_t* ctx)
{
    g_test_mw(ctx);
    const char* p_hdr = csilk_ctx_get_response_header(ctx, "X-WASM-Plugin");
    assert(p_hdr != NULL);
    assert(strcmp(p_hdr, "custom_filter") == 0);
    csilk_string(ctx, 200, "filter_ok");
}

static void
run_trap_handler(csilk_ctx_t* ctx)
{
    g_test_mw_trap(ctx);
    assert(csilk_is_aborted(ctx) == 1);
    assert(csilk_ctx_get_status(ctx) == 500);
    const char* err_hdr = csilk_ctx_get_response_header(ctx, "X-WASM-Error");
    assert(err_hdr != NULL && strncmp(err_hdr, "CSILK_WASM_TRAP_", 16) == 0);
}

static void
test_wasm_middleware_integration(void)
{
    printf("Testing WASM middleware execution and trap handling...\n");

    static const uint8_t wasm_filter[] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00,
        0x00, 0x03, 0x03, 0x02, 0x00, 0x00, 0x05, 0x03, 0x01, 0x00, 0x01, 0x07, 0x1d,
        0x02, 0x0d, 0x63, 0x75, 0x73, 0x74, 0x6f, 0x6d, 0x5f, 0x66, 0x69, 0x6c, 0x74,
        0x65, 0x72, 0x00, 0x00, 0x09, 0x74, 0x72, 0x61, 0x70, 0x5f, 0x66, 0x75, 0x6e,
        0x63, 0x00, 0x01, 0x0a, 0x08, 0x02, 0x02, 0x00, 0x0b, 0x03, 0x00, 0x00, 0x0b};
    csilk_wasm_plugin_t* plugin = csilk_wasm_plugin_load(wasm_filter, sizeof(wasm_filter));
    assert(plugin != NULL);

    g_test_mw = csilk_wasm_plugin_middleware(plugin, "custom_filter");
    g_test_mw_trap = csilk_wasm_plugin_middleware(plugin, "trap_func");
    assert(g_test_mw != NULL && g_test_mw_trap != NULL);

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    csilk_app_get(app, "/filter-me", run_filter_handler);
    csilk_app_get(app, "/trap", run_trap_handler);

    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, NULL, _csilk_test_srv_thread, &args) == 0);

    char r1[4096] = {0};
    assert(csilk_test_http_request(port, "GET", "/filter-me", NULL, r1, sizeof(r1)) > 0);
    assert(strstr(r1, "filter_ok") != NULL);

    char r2[4096] = {0};
    assert(csilk_test_http_request(port, "GET", "/trap", NULL, r2, sizeof(r2)) > 0);
    assert(strstr(r2, "500") != NULL);

    csilk_server_stop(srv);
    pthread_join(tid, NULL);
    csilk_app_free(app);

    csilk_wasm_plugin_free(plugin);
    assert(csilk_wasm_plugin_middleware(NULL, "on_request") == NULL);
    printf("test_wasm_middleware_integration: PASS\n");
}

static csilk_handler_t g_multi_mws[4] = {NULL};

static void
multi_mw_handler(csilk_ctx_t* ctx)
{
    const char* expected[] = {"mw_alpha", "mw_beta", "mw_gamma", "on_request"};
    for (int i = 3; i >= 0; i--) {
        g_multi_mws[i](ctx);
        const char* hdr = csilk_ctx_get_response_header(ctx, "X-WASM-Plugin");
        assert(hdr != NULL && strcmp(hdr, expected[i]) == 0);
    }
    csilk_string(ctx, 200, "multi_ok");
}

static void
test_wasm_multi_middleware_isolation(void)
{
    printf("Testing WASM multi-middleware isolation (no overwrite)...\n");

    static const uint8_t wasm_multi[] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x03,
        0x05, 0x04, 0x00, 0x00, 0x00, 0x00, 0x05, 0x03, 0x01, 0x00, 0x01, 0x07, 0x2e, 0x04, 0x08,
        0x6d, 0x77, 0x5f, 0x61, 0x6c, 0x70, 0x68, 0x61, 0x00, 0x00, 0x07, 0x6d, 0x77, 0x5f, 0x62,
        0x65, 0x74, 0x61, 0x00, 0x01, 0x08, 0x6d, 0x77, 0x5f, 0x67, 0x61, 0x6d, 0x6d, 0x61, 0x00,
        0x02, 0x0a, 0x6f, 0x6e, 0x5f, 0x72, 0x65, 0x71, 0x75, 0x65, 0x73, 0x74, 0x00, 0x03, 0x0a,
        0x0d, 0x04, 0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b};
    csilk_wasm_plugin_t* p1 = csilk_wasm_plugin_load(wasm_multi, sizeof(wasm_multi));
    csilk_wasm_plugin_t* p2 = csilk_wasm_plugin_load(wasm_multi, sizeof(wasm_multi));
    assert(p1 != NULL && p2 != NULL);

    g_multi_mws[0] = csilk_wasm_plugin_middleware(p1, "mw_alpha");
    g_multi_mws[1] = csilk_wasm_plugin_middleware(p1, "mw_beta");
    g_multi_mws[2] = csilk_wasm_plugin_middleware(p2, "mw_gamma");
    g_multi_mws[3] = csilk_wasm_plugin_middleware(p2, NULL);

    assert(g_multi_mws[0] != NULL && g_multi_mws[1] != NULL && g_multi_mws[2] != NULL &&
           g_multi_mws[3] != NULL);
    assert(g_multi_mws[0] != g_multi_mws[1] && g_multi_mws[0] != g_multi_mws[2] &&
           g_multi_mws[0] != g_multi_mws[3]);

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    csilk_app_get(app, "/multi", multi_mw_handler);

    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, NULL, _csilk_test_srv_thread, &args) == 0);

    char resp[4096] = {0};
    assert(csilk_test_http_request(port, "GET", "/multi", NULL, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "multi_ok") != NULL);

    csilk_server_stop(srv);
    pthread_join(tid, NULL);
    csilk_app_free(app);

    csilk_wasm_plugin_free(p1);
    csilk_wasm_plugin_free(p2);
    printf("test_wasm_multi_middleware_isolation: PASS\n");
}

static csilk_handler_t g_stale_mw = NULL;
static csilk_handler_t g_reclaimed_mws[4] = {NULL};

static void
stale_handler(csilk_ctx_t* ctx)
{
    g_stale_mw(ctx);
    assert(csilk_ctx_get_response_header(ctx, "X-WASM-Plugin") == NULL);
    csilk_string(ctx, 200, "stale_ok");
}

static void
reclaimed_handler(csilk_ctx_t* ctx)
{
    for (int k = 0; k < 4; k++) {
        char fname[16];
        snprintf(fname, sizeof(fname), "fn%d", k);
        g_reclaimed_mws[k](ctx);
        const char* hdr = csilk_ctx_get_response_header(ctx, "X-WASM-Plugin");
        assert(hdr != NULL && strcmp(hdr, fname) == 0);
    }
    csilk_string(ctx, 200, "reclaimed_ok");
}

static void
test_wasm_middleware_saturation_and_reclamation(void)
{
    printf("Testing WASM 16-slot thunk saturation, reclamation on free, and post-free safety...\n");

    static const uint8_t wasm_slot[] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00,
        0x03, 0x05, 0x04, 0x00, 0x00, 0x00, 0x00, 0x05, 0x03, 0x01, 0x00, 0x01, 0x07, 0x19,
        0x04, 0x03, 0x66, 0x6e, 0x30, 0x00, 0x00, 0x03, 0x66, 0x6e, 0x31, 0x00, 0x01, 0x03,
        0x66, 0x6e, 0x32, 0x00, 0x02, 0x03, 0x66, 0x6e, 0x33, 0x00, 0x03, 0x0a, 0x0d, 0x04,
        0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b};
    csilk_wasm_plugin_t* plugins[4] = {NULL};
    csilk_handler_t      slots[16] = {NULL};

    for (int p = 0; p < 4; p++) {
        plugins[p] = csilk_wasm_plugin_load(wasm_slot, sizeof(wasm_slot));
        assert(plugins[p] != NULL);
        for (int k = 0; k < 4; k++) {
            char fname[16];
            snprintf(fname, sizeof(fname), "fn%d", k);
            int idx = p * 4 + k;
            slots[idx] = csilk_wasm_plugin_middleware(plugins[p], fname);
            assert(slots[idx] != NULL);
        }
    }

    assert(csilk_wasm_plugin_middleware(plugins[0], "fn0") == NULL);

    g_stale_mw = slots[5];
    csilk_wasm_plugin_free(plugins[1]);
    plugins[1] = NULL;

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    csilk_app_get(app, "/stale", stale_handler);
    csilk_app_get(app, "/reclaimed", reclaimed_handler);

    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, NULL, _csilk_test_srv_thread, &args) == 0);

    char r1[4096] = {0};
    assert(csilk_test_http_request(port, "GET", "/stale", NULL, r1, sizeof(r1)) > 0);
    assert(strstr(r1, "stale_ok") != NULL);

    csilk_wasm_plugin_t* p_new = csilk_wasm_plugin_load(wasm_slot, sizeof(wasm_slot));
    assert(p_new != NULL);
    for (int k = 0; k < 4; k++) {
        char fname[16];
        snprintf(fname, sizeof(fname), "fn%d", k);
        g_reclaimed_mws[k] = csilk_wasm_plugin_middleware(p_new, fname);
        assert(g_reclaimed_mws[k] != NULL);
    }
    assert(csilk_wasm_plugin_middleware(p_new, "fn0") == NULL);

    char r2[4096] = {0};
    assert(csilk_test_http_request(port, "GET", "/reclaimed", NULL, r2, sizeof(r2)) > 0);
    assert(strstr(r2, "reclaimed_ok") != NULL);

    csilk_server_stop(srv);
    pthread_join(tid, NULL);
    csilk_app_free(app);

    csilk_wasm_plugin_free(p_new);
    csilk_wasm_plugin_free(plugins[0]);
    csilk_wasm_plugin_free(plugins[2]);
    csilk_wasm_plugin_free(plugins[3]);
    printf("test_wasm_middleware_saturation_and_reclamation: PASS\n");
}

int
main()
{
    test_wasm_plugin_load_invalid();
    test_wasm_plugin_load_valid();
    test_wasm_host_api();
    test_wasm_shared_mem();
    test_wasm_extended_host_api();
    test_wasm_section_validation();
    test_wasm_middleware_integration();
    test_wasm_multi_middleware_isolation();
    test_wasm_middleware_saturation_and_reclamation();
    printf("All WASM Plugin tests passed successfully!\n");
    return 0;
}
