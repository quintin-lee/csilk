/**
 * @file test_mcp_sse_ext.c
 * @brief Unit tests for MCP Server & Client SSE (Server-Sent Events) transport,
 * the HTTP SSE handler guard branches, and app-binding.
 *
 * The full JSON-RPC dispatch (initialize / tools/* / resources/* / prompts/*)
 * is exercised end-to-end by test_mcp_stdio.c via the stdio transport; this
 * file adds the SSE-specific surface: client construction guards, app binding,
 * and the handler guard branches (missing / empty / malformed bodies).
 *
 * The added SSE-POST integration block (test_mcp_sse_post_integration) runs a
 * real csilk_app server with a bound MCP endpoint and drives the
 * mcp_sse_post_handler happy path (JSON-RPC parse -> handle_mcp_request
 * dispatch -> serialized response) over a live socket, covering the dispatch
 * branches that the stdio transport runs in a forked child whose gcov data
 * is invisible to the parent.
 */

#include <assert.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <stdatomic.h>

#include "csilk/app/app.h"
#include "csilk/csilk.h"
#include "csilk/protocols/mcp.h"

#define MCP_SSE_TEST_PORT 8217
#define MCP_TEST_TOKEN "test-token"

static char*
mock_tool_fn(const char* args_json, void* user_data)
{
    (void)args_json;
    (void)user_data;
    return strdup("{\"result\":\"ok\"}");
}

static char*
mock_dyn_res_read(const char* uri, void* user_data)
{
    (void)user_data;
    char buf[128];
    snprintf(buf, sizeof(buf), "dyn:%s", uri);
    return strdup(buf);
}

static void
test_mcp_sse_stream_boundary(void)
{
    printf("Testing MCP SSE stream boundary and malformed inputs...");

    /* 1. csilk_mcp_server_new with NULL name / version (defaults). */
    csilk_mcp_server_t* s = csilk_mcp_server_new(NULL, NULL);
    assert(s != NULL);
    csilk_mcp_server_free(s);

    /* 2. Very long name (allocation edge case). */
    char long_name[1024];
    memset(long_name, 'a', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';
    csilk_mcp_server_t* s2 = csilk_mcp_server_new(long_name, "extreme-length");
    assert(s2 != NULL);
    csilk_mcp_server_free(s2);

    /* 3. SSE client construction guards: NULL URL is rejected, empty URL is
     *    accepted (the handle is created; transport errors surface later). */
    csilk_mcp_client_t* c_null = csilk_mcp_client_connect_sse(NULL);
    assert(c_null == NULL);

    csilk_mcp_client_t* c_empty = csilk_mcp_client_connect_sse("");
    assert(c_empty != NULL);
    csilk_mcp_client_free(c_empty);

    /* 4. bind_app argument intercepts. */
    csilk_mcp_server_t* srv = csilk_mcp_server_new("guard", "1.0");
    assert(srv != NULL);
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    assert(csilk_mcp_server_bind_app(NULL, app, "/mcp") == -1);
    assert(csilk_mcp_server_bind_app(srv, NULL, "/mcp") == -1);
    assert(csilk_mcp_server_bind_app(srv, app, "/sse") == 0);
    assert(csilk_mcp_server_bind_app(srv, app, NULL) == 0); /* default prefix */

    /* 5. Auth configuration guards. */
    assert(csilk_mcp_server_set_auth_token(NULL, "t") == -1);
    assert(csilk_mcp_server_set_auth_token(srv, NULL) == 0);
    char long_token[300];
    memset(long_token, 'x', sizeof(long_token) - 1);
    long_token[sizeof(long_token) - 1] = '\0';
    assert(csilk_mcp_server_set_auth_token(srv, long_token) == -1);
    assert(csilk_mcp_server_set_authorizer(NULL, NULL, NULL) == -1);
    assert(csilk_mcp_server_set_authorizer(srv, NULL, NULL) == 0);
    assert(csilk_mcp_server_set_allow_anonymous(NULL, 1) == -1);
    assert(csilk_mcp_server_set_allow_anonymous(srv, 1) == 0);

    /* 6. start_stdio NULL server intercept. */
    assert(csilk_mcp_server_start_stdio(NULL) == -1);

    csilk_app_free(app);
    csilk_mcp_server_free(srv);

    printf(" passed\n");
}

/* ---- SSE POST integration: drive mcp_sse_post_handler happy path live ---- */

static _Atomic int         sse_server_ready = 0;
static csilk_app_t*        sse_app = NULL;
static csilk_mcp_server_t* sse_mcp_srv = NULL;

static void*
run_sse_server(void* arg)
{
    (void)arg;
    sse_app = csilk_app_new(NULL);
    assert(sse_app != NULL);

    sse_mcp_srv = csilk_mcp_server_new("sse-integ", "1.0.0");
    assert(sse_mcp_srv != NULL);
    csilk_wf_tool_entry_t tool = {
        .name = "echo",
        .description = "echo tool",
        .parameters_json = "{\"type\":\"object\"}",
        .fn = mock_tool_fn,
        .user_data = NULL,
    };
    csilk_wf_tool_entry_t tool_bad_schema = {
        .name = "bad_schema",
        .description = NULL,
        .parameters_json = "{not-json",
        .fn = mock_tool_fn,
        .user_data = NULL,
    };
    csilk_wf_tool_entry_t tool_null_schema = {
        .name = "null_schema",
        .description = "no schema",
        .parameters_json = NULL,
        .fn = mock_tool_fn,
        .user_data = NULL,
    };
    assert(csilk_mcp_server_register_tool(sse_mcp_srv, &tool) == 0);
    assert(csilk_mcp_server_register_tool(sse_mcp_srv, &tool_bad_schema) == 0);
    assert(csilk_mcp_server_register_tool(sse_mcp_srv, &tool_null_schema) == 0);
    assert(csilk_mcp_server_register_resource(
               sse_mcp_srv, "csilk://readme", "Readme", "text/plain", "MCP Docs", NULL, NULL) == 0);
    assert(csilk_mcp_server_register_resource(
               sse_mcp_srv, "csilk://dyn", "Dynamic", NULL, NULL, mock_dyn_res_read, NULL) == 0);
    assert(csilk_mcp_server_register_prompt(sse_mcp_srv, "greeting", "Greeting", "Hi {{name}}") ==
           0);
    /* Bind registers POST /mcp/message, GET /mcp/sse, GET /mcp/ws.  The MCP
     * server is NOT owned by the app (bind_app only stores the pointer in the
     * handler param), so the test thread frees it before returning. */
    assert(csilk_mcp_server_set_auth_token(sse_mcp_srv, MCP_TEST_TOKEN) == 0);
    assert(csilk_mcp_server_bind_app(sse_mcp_srv, sse_app, "/mcp") == 0);

    atomic_thread_fence(memory_order_seq_cst);
    sse_server_ready = 1;
    csilk_app_run(sse_app, MCP_SSE_TEST_PORT);
    /* Server stopped; release both objects the thread owns. */
    csilk_app_free(sse_app);
    sse_app = NULL;
    csilk_mcp_server_free(sse_mcp_srv);
    sse_mcp_srv = NULL;
    return NULL;
}

static int
sse_connect_server(void)
{
    for (int retry = 0; retry < 50; retry++) {
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            return -1;
        }
        struct sockaddr_in addr;
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        addr.sin_port = htons(MCP_SSE_TEST_PORT);
        if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            return sock;
        }
        close(sock);
        usleep(10000);
    }
    return -1;
}

static int
sse_send_with_auth(const char* post_body, const char* auth, char* out_buf, size_t out_size)
{
    int sock = sse_connect_server();
    if (sock < 0) {
        return -1;
    }
    char auth_hdr[300] = "";
    if (auth != NULL) {
        snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s\r\n", auth);
    }
    char req[4096];
    snprintf(req,
             sizeof(req),
             "POST /mcp/message HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nContent-Length: %zu\r\n"
             "%sConnection: close\r\n\r\n%s",
             MCP_SSE_TEST_PORT,
             strlen(post_body),
             auth_hdr,
             post_body);
    if (send(sock, req, strlen(req), 0) < 0) {
        close(sock);
        return -1;
    }

    /* Content-Length-aware read: stop once the full HTTP response (headers +
     * body of the declared length) has been received.  Mirrors the reader in
     * test_app_integration.c. */
    size_t         total = 0;
    long           want = -1;
    struct timeval tv = {5, 0};
    for (;;) {
        if (total >= out_size - 1) {
            break;
        }
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        int ret = select(sock + 1, &fds, NULL, NULL, &tv);
        if (ret <= 0) {
            break;
        }
        char chunk[8192];
        int  n = (int)recv(sock, chunk, sizeof(chunk), 0);
        if (n <= 0) {
            break;
        }
        memcpy(out_buf + total, chunk, (size_t)n);
        total += (size_t)n;
        out_buf[total] = '\0';

        if (want < 0) {
            const char* hdr_end = strstr(out_buf, "\r\n\r\n");
            if (hdr_end) {
                const char* cl = strstr(out_buf, "Content-Length: ");
                if (!cl) {
                    cl = strstr(out_buf, "content-length: ");
                }
                if (cl) {
                    long body_len = strtol(cl + 16, NULL, 10);
                    want = (long)(hdr_end - out_buf + 4 + body_len);
                }
            }
        }
        if (want > 0 && (long)total >= want) {
            break;
        }
    }
    out_buf[total] = '\0';
    close(sock);
    return (int)total;
}

static int
sse_send_and_read(const char* post_body, char* out_buf, size_t out_size)
{
    return sse_send_with_auth(post_body, MCP_TEST_TOKEN, out_buf, out_size);
}

static void
test_mcp_sse_post_integration(void)
{
    printf("Testing MCP SSE POST happy path (live server + JSON-RPC dispatch)...");

    pthread_t tid;
    assert(pthread_create(&tid, NULL, run_sse_server, NULL) == 0);
    while (!sse_server_ready) {
        usleep(1000);
    }
    /* The server thread now owns a running csilk_server; capture it so the
     * main thread can stop it deterministically before joining. */
    csilk_server_t* srv = csilk_app_server(sse_app);

    /* Auth is enforced: missing and wrong bearer tokens both get 401. */
    {
        const char* body = "{\"jsonrpc\":\"2.0\",\"id\":0,\"method\":\"ping\"}";
        char        buf[4096] = {0};
        int         n = sse_send_with_auth(body, NULL, buf, sizeof(buf));
        assert(n > 0);
        assert(strstr(buf, "401") != NULL);

        memset(buf, 0, sizeof(buf));
        n = sse_send_with_auth(body, "wrong-token", buf, sizeof(buf));
        assert(n > 0);
        assert(strstr(buf, "401") != NULL);
    }
    /* initialize -> protocolVersion in the result. */
    {
        const char* body = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
        char        buf[8192] = {0};
        int         n = sse_send_and_read(body, buf, sizeof(buf));
        assert(n > 0);
        assert(strstr(buf, "protocolVersion") != NULL);
    }
    /* tools/call echo -> tool result "ok". */
    {
        const char* body = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":"
                           "{\"name\":\"echo\",\"arguments\":{}}}";
        char        buf[8192] = {0};
        int         n = sse_send_and_read(body, buf, sizeof(buf));
        assert(n > 0);
        assert(strstr(buf, "ok") != NULL);
        assert(strstr(buf, "tools") != NULL || strstr(buf, "content") != NULL);
    }
    /* resources/read -> "MCP Docs". */
    {
        const char* body = "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"resources/read\",\"params\":"
                           "{\"uri\":\"csilk://readme\"}}";
        char        buf[8192] = {0};
        int         n = sse_send_and_read(body, buf, sizeof(buf));
        assert(n > 0);
        assert(strstr(buf, "MCP Docs") != NULL);
    }
    /* prompts/get -> template. */
    {
        const char* body = "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"prompts/get\",\"params\":"
                           "{\"name\":\"greeting\"}}";
        char        buf[8192] = {0};
        int         n = sse_send_and_read(body, buf, sizeof(buf));
        assert(n > 0);
        assert(strstr(buf, "Hi {{name}}") != NULL);
    }
    /* ping, tools/list, resources/list, prompts/list, resources/read dynamic */
    {
        const char* cases[] = {
            "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"ping\"}",
            "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/list\"}",
            "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"resources/list\"}",
            "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"prompts/list\"}",
            "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"resources/"
            "read\",\"params\":{\"uri\":\"csilk://dyn\"}}",
        };
        const char* expect[] = {
            "\"id\":5", "null_schema", "csilk://dyn", "greeting", "dyn:csilk://dyn"};
        for (size_t i = 0; i < 5; i++) {
            char buf[8192] = {0};
            int  n = sse_send_and_read(cases[i], buf, sizeof(buf));
            assert(n > 0);
            assert(strstr(buf, expect[i]) != NULL);
        }
    }
    /* Error & edge dispatch branches: missing params, missing names/uris, unknown targets, bad JSON */
    {
        const char* err_cases[] = {
            "{\"jsonrpc\":\"2.0\",\"id\":10}",
            "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"tools/call\"}",
            "{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"tools/call\",\"params\":{}}",
            "{\"jsonrpc\":\"2.0\",\"id\":13,\"method\":\"tools/"
            "call\",\"params\":{\"name\":\"missing\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":14,\"method\":\"resources/read\"}",
            "{\"jsonrpc\":\"2.0\",\"id\":15,\"method\":\"resources/read\",\"params\":{}}",
            "{\"jsonrpc\":\"2.0\",\"id\":16,\"method\":\"resources/"
            "read\",\"params\":{\"uri\":\"csilk://missing\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":17,\"method\":\"prompts/get\"}",
            "{\"jsonrpc\":\"2.0\",\"id\":18,\"method\":\"prompts/get\",\"params\":{}}",
            "{\"jsonrpc\":\"2.0\",\"id\":19,\"method\":\"prompts/"
            "get\",\"params\":{\"name\":\"missing\"}}",
            "{\"jsonrpc\":\"2.0\",\"id\":20,\"method\":\"no/such/method\"}",
            "{invalid json body",
            "",
        };
        for (size_t i = 0; i < sizeof(err_cases) / sizeof(err_cases[0]); i++) {
            char buf[8192] = {0};
            int  n = sse_send_and_read(err_cases[i], buf, sizeof(buf));
            assert(n > 0);
            assert(strstr(buf, "error") != NULL);
        }
    }
    /* GET /mcp/sse endpoint event */
    {
        int sock = sse_connect_server();
        assert(sock >= 0);
        char req[256];
        snprintf(req,
                 sizeof(req),
                 "GET /mcp/sse HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n"
                 "Authorization: Bearer " MCP_TEST_TOKEN "\r\nConnection: close\r\n\r\n",
                 MCP_SSE_TEST_PORT);
        assert(send(sock, req, strlen(req), 0) > 0);
        char    buf[4096] = {0};
        ssize_t n = recv(sock, buf, sizeof(buf) - 1, 0);
        assert(n > 0);
        buf[n] = '\0';
        assert(strstr(buf, "event: endpoint") != NULL || strstr(buf, "text/event-stream") != NULL);
        close(sock);
    }

    /* Stop the server so the run thread's csilk_app_run returns, then join.
     * The thread frees app + mcp server on its return path. */
    if (srv) {
        csilk_server_stop(srv);
    }
    pthread_join(tid, NULL);
    sse_app = NULL;
    printf(" passed\n");
}

int
main(void)
{
    test_mcp_sse_stream_boundary();
    test_mcp_sse_post_integration();
    printf("test_mcp_sse_ext: ALL PASSED\n");
    return 0;
}
