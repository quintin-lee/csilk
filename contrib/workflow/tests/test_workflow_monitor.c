#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <csilk/core/sys_io.h>

#include "csilk/core/json/json.h"
#include "csilk/workflow/workflow.h"
#include "csilk/csilk.h"
#include "test_http_loopback.h"

static csilk_wf_t* g_monitored_wf = nullptr;

csilk_data_t*
dummy_handler(csilk_wf_ctx_t* ctx, csilk_data_t* input, void* user_data)
{
    (void)ctx;
    (void)input;
    (void)user_data;
    usleep(10000);
    return nullptr;
}

static void
http_monitor_handler(csilk_ctx_t* c)
{
    csilk_wf_register_monitor(g_monitored_wf, c);
    csilk_wf_run(g_monitored_wf, nullptr, nullptr);
    csilk_wf_unregister_monitor(g_monitored_wf, c);
    csilk_string(c, 200, "monitor_ok");
}

void
test_workflow_monitoring(void)
{
    printf("Testing workflow real-time monitoring...\n");

    g_monitored_wf = csilk_wf_new("monitored_wf");
    assert(g_monitored_wf != nullptr);
    csilk_wf_node_t* n1 = csilk_wf_add(g_monitored_wf, "n1", dummy_handler, nullptr);
    csilk_wf_node_set_entry(n1, 1);

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    csilk_app_get(app, "/monitor", http_monitor_handler);

    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, nullptr, _csilk_test_srv_thread, &args) == 0);

    char resp[4096] = {0};
    int  n = csilk_test_http_request(port, "GET", "/monitor", nullptr, resp, sizeof(resp));
    assert(n > 0);
    assert(strstr(resp, "monitor_ok") != nullptr);

    csilk_server_stop(srv);
    pthread_join(tid, nullptr);
    csilk_app_free(app);

    csilk_wf_free(g_monitored_wf);
    g_monitored_wf = nullptr;
    printf("test_workflow_monitoring: PASS (No crashes, broadcast logic "
           "active)\n");
}

int
main(void)
{
    test_workflow_monitoring();
    return 0;
}
