#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/drivers/ai.h"
#include "test_http_loopback.h"

static csilk_ai_t* g_test_ai = NULL;

static void*
mock_init(const char* api_key, const char* base_url)
{
    (void)api_key;
    (void)base_url;
    return (void*)0x1;
}

static int
mock_chat(void* state, const csilk_ai_chat_request_t* req, csilk_ai_chat_response_t* res)
{
    (void)state;
    (void)req;
    res->content = strdup("mock reply from ctx");
    res->prompt_tokens = 10;
    res->completion_tokens = 20;
    res->total_tokens = 30;
    return 0;
}

static void
mock_free(void* state)
{
    (void)state;
}

static const csilk_ai_driver_t s_ctx_mock_driver = {
    .name = "ctx_mock",
    .init = mock_init,
    .chat = mock_chat,
    .embeddings = NULL,
    .free = mock_free,
};

static void
ai_ctx_trace_handler(csilk_ctx_t* ctx)
{
    csilk_ai_chat_request_t req = {
        .model = "mock-gpt",
        .user = "test",
    };
    csilk_ai_chat_response_t res = {0};

    /* 1. Context-aware call with real HTTP ctx */
    int rc = csilk_ai_chat_ctx(g_test_ai, ctx, &req, &res);
    assert(rc == 0);
    assert(res.content != NULL);
    assert(strcmp(res.content, "mock reply from ctx") == 0);

    /* Verify trace was attached to ctx */
    const csilk_ai_trace_t* trace = (const csilk_ai_trace_t*)csilk_get(ctx, "ai_trace");
    assert(trace != NULL);
    assert(trace->prompt_tokens == 10);
    assert(trace->completion_tokens == 20);
    assert(trace->total_tokens == 30);

    csilk_ai_chat_response_free(&res);

    /* Null argument checks with valid ctx */
    assert(csilk_ai_chat_ctx(NULL, ctx, &req, &res) == -1);
    assert(csilk_ai_chat_ctx(g_test_ai, ctx, NULL, &res) == -1);
    assert(csilk_ai_chat_ctx(g_test_ai, ctx, &req, NULL) == -1);

    csilk_string(ctx, 200, "ctx_trace_ok");
}

int
main(void)
{
    csilk_ai_register_driver(&s_ctx_mock_driver);

    g_test_ai = csilk_ai_new("ctx_mock", "key", "http://localhost");
    assert(g_test_ai != NULL);

    int port = csilk_test_pick_port();
    assert(port > 0);
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    csilk_app_get(app, "/ai-ctx-trace", ai_ctx_trace_handler);

    csilk_server_t*      srv = csilk_app_server(app);
    csilk_loopback_srv_t args = {.app = app, .port = port};
    pthread_t            tid;
    assert(pthread_create(&tid, NULL, _csilk_test_srv_thread, &args) == 0);

    char resp[4096] = {0};
    int  n = csilk_test_http_request(port, "GET", "/ai-ctx-trace", NULL, resp, sizeof(resp));
    assert(n > 0);
    assert(strstr(resp, "200 OK") != NULL);
    assert(strstr(resp, "ctx_trace_ok") != NULL);

    csilk_server_stop(srv);
    pthread_join(tid, NULL);
    csilk_app_free(app);

    /* 2. Null context call */
    csilk_ai_chat_request_t req = {
        .model = "mock-gpt",
        .user = "test",
    };
    csilk_ai_chat_response_t res = {0};
    int                      rc = csilk_ai_chat_ctx(g_test_ai, NULL, &req, &res);
    assert(rc == 0);
    assert(res.content != NULL);
    csilk_ai_chat_response_free(&res);

    csilk_ai_free(g_test_ai);
    g_test_ai = NULL;

    printf("test_ai_ctx_trace passed successfully!\n");
    return 0;
}
