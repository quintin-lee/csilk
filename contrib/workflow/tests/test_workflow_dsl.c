#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/app/app.h"
#include "csilk/workflow/dsl.h"
#include "test_http_loopback.h"

static void
test_dsl_json_parsing(void)
{
    const char* dsl_json =
        "{\n"
        "  \"name\": \"test_pipeline\",\n"
        "  \"budget\": {\"max_tokens\": 4096},\n"
        "  \"nodes\": [\n"
        "    {\"id\": \"node1\", \"type\": \"ai_chat\", \"config\": {\"model\": "
        "\"gpt-4o-mini\"}},\n"
        "    {\"id\": \"node2\", \"type\": \"agent_react\", \"depends_on\": [\"node1\"]}\n"
        "  ]\n"
        "}";

    char        err_buf[256] = {0};
    csilk_wf_t* wf = csilk_wf_from_json_ext(dsl_json, err_buf, sizeof(err_buf));
    assert(wf != nullptr);

    char* exported = csilk_wf_to_json(wf);
    assert(exported != nullptr);
    assert(strstr(exported, "test_pipeline") != nullptr);

    free(exported);
    csilk_wf_free(wf);
    printf("test_dsl_json_parsing passed\n");
}

static void
test_obs_route_mounting(void)
{
    csilk_wf_manager_t* mgr = csilk_wf_manager_new();
    assert(mgr != nullptr);

    csilk_wf_t* wf = csilk_wf_new("obs_mount_test");
    assert(wf != nullptr);

    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    assert(csilk_app_mount_route(app, "workflow_ui", "/ui") == 0);
    assert(csilk_app_mount_route(app, "workflow_debug", nullptr) == 0);
    assert(csilk_app_mount_route(app, "nonexistent_route", nullptr) == -1);

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, NULL, _csilk_test_srv_thread, &args) == 0);

    char ui_resp[16384] = {0};
    int  n1 = csilk_test_http_request(port, "GET", "/ui", nullptr, ui_resp, sizeof(ui_resp));
    assert(n1 > 0);
    assert(strstr(ui_resp, "200 OK") != nullptr);
    assert(strstr(ui_resp, "Workflow") != nullptr);

    char dbg_resp[4096] = {0};
    int  n2 = csilk_test_http_request(
        port, "GET", "/api/v1/workflows/debug", nullptr, dbg_resp, sizeof(dbg_resp));
    assert(n2 > 0);
    assert(strstr(dbg_resp, "200 OK") != nullptr);
    assert(strstr(dbg_resp, "debug_ws_connected") != nullptr);

    csilk_server_stop(srv);
    pthread_join(tid, nullptr);

    csilk_app_free(app);
    csilk_wf_free(wf);
    csilk_wf_manager_free(mgr);
    printf("test_obs_route_mounting passed\n");
}

int
main(void)
{
    test_dsl_json_parsing();
    test_obs_route_mounting();
    printf("All test_workflow_dsl tests passed!\n");
    return 0;
}
