#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../test_compat.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/observability/otlp_trace.h"
#include "csilk/test/test.h"
#include "modules/observability/otlp_internal.h"

static int                      g_port = 0;
static _Atomic(csilk_server_t*) g_test_srv = nullptr;
static _Atomic int              g_srv_ready = 0;

static void
trace_route_handler(csilk_ctx_t* c)
{
    const char* tid = csilk_ctx_get_trace_id(c);
    const char* sid = csilk_ctx_get_span_id(c);
    assert(tid != nullptr && strlen(tid) == 32);
    assert(sid != nullptr && strlen(sid) == 16);
    csilk_otlp_span_t* inner = csilk_otlp_tracer_start_span_ctx(c, "db:op");
    assert(inner != nullptr);
    csilk_otlp_tracer_end_span(inner, 1);
    csilk_string(c, 200, tid);
}

static void
trace_err_handler(csilk_ctx_t* c)
{
    csilk_string(c, 404, "missing");
}

static void
otlp_srv_thread(void* arg)
{
    (void)arg;
    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    csilk_server_t* srv = csilk_app_server(app);
    csilk_app_use(app, csilk_trace_middleware);
    csilk_app_get(app, "/v1/trace", trace_route_handler);
    csilk_app_get(app, "/v1/missing", trace_err_handler);
    csilk_otlp_serve_apm_ui(app, "/apm/");
    atomic_store(&g_test_srv, srv);
    atomic_store(&g_srv_ready, 1);
    csilk_app_run(app, g_port);
    atomic_store(&g_test_srv, nullptr);
    csilk_app_free(app);
}

static int
otlp_http_exchange(const char* raw_req, char* resp_buf, size_t resp_cap)
{
    csilk_socket_t fd = CSILK_INVALID_SOCKET;
    for (int tries = 0; tries < 50; tries++) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd == CSILK_INVALID_SOCKET) {
            return -1;
        }
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(g_port);
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            break;
        }
        csilk_close_socket(fd);
        fd = CSILK_INVALID_SOCKET;
        csilk_sleep_ms(20);
    }
    if (fd == CSILK_INVALID_SOCKET) {
        return -1;
    }
    size_t req_len = strlen(raw_req);
    size_t sent = 0;
    while (sent < req_len) {
        ptrdiff_t n = csilk_test_send(fd, raw_req + sent, req_len - sent, 0);
        if (n <= 0) {
            csilk_close_socket(fd);
            return -1;
        }
        sent += (size_t)n;
    }
    size_t total = 0;
    while (total + 1 < resp_cap) {
        ptrdiff_t n = csilk_test_recv(fd, resp_buf + total, resp_cap - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
    }
    resp_buf[total] = '\0';
    csilk_close_socket(fd);
    return (int)total;
}

static void
test_otlp_trace_span_lifecycle(void)
{
    csilk_otlp_span_t* span = csilk_otlp_tracer_start_span("WorkflowNode:step1", nullptr);
    assert(span != nullptr);
    assert(strlen(span->trace_id) == 32);
    assert(strlen(span->span_id) == 16);
    /* Ensure no longer hardcoded demo trace ID */
    assert(strcmp(span->trace_id, "4bf92f3577b34da6a3ce929d0e0e4736") != 0);

    csilk_otlp_tracer_end_span(span, 1);
    printf("test_otlp_trace_span_lifecycle passed\n");
}

static void
test_otlp_trace_child_span_nesting(void)
{
    csilk_otlp_span_t* root = csilk_otlp_tracer_start_span("HTTP:GET /api/v1/orders", nullptr);
    assert(root != nullptr);
    char root_trace[33];
    char root_span[17];
    snprintf(root_trace, sizeof(root_trace), "%s", root->trace_id);
    snprintf(root_span, sizeof(root_span), "%s", root->span_id);

    /* Child span automatically inherits active trace ID and parent span ID */
    csilk_otlp_span_t* child = csilk_otlp_tracer_start_span("DB:SELECT orders", nullptr);
    assert(child != nullptr);
    assert(strcmp(child->trace_id, root_trace) == 0);
    assert(strcmp(child->parent_span_id, root_span) == 0);

    /* Grandchild span automatically nests under child */
    csilk_otlp_span_t* grandchild = csilk_otlp_tracer_start_span("AI:analyze_fraud", nullptr);
    assert(grandchild != nullptr);
    assert(strcmp(grandchild->trace_id, root_trace) == 0);
    assert(strcmp(grandchild->parent_span_id, child->span_id) == 0);

    csilk_otlp_tracer_end_span(grandchild, 1);
    csilk_otlp_tracer_end_span(child, 1);
    csilk_otlp_tracer_end_span(root, 1);

    printf("test_otlp_trace_child_span_nesting passed\n");
}

static void
test_otlp_apm_spans_json_handler(void)
{
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    assert(ctx != nullptr);
    csilk_test_ctx_set_request(ctx, "GET", "/admin/apm/spans");

    csilk_otlp_apm_spans_handler(ctx);

    assert(csilk_ctx_get_status(ctx) == 200);
    const char* ct = csilk_ctx_get_response_header(ctx, "Content-Type");
    assert(ct != nullptr && strstr(ct, "application/json") != nullptr);

    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(ctx, &body_len);
    assert(body != nullptr && body_len > 0);
    assert(body[0] == '[');
    assert(strstr(body, "traceId") != nullptr);
    assert(strstr(body, "HTTP:GET /api/v1/orders") != nullptr);

    csilk_test_ctx_free(ctx);
    printf("test_otlp_apm_spans_json_handler passed\n");
}

static void
test_otlp_cross_module_span_chaining(void)
{
    printf("Testing cross-module sub-span chaining (HTTP -> DB -> AI -> MQ)...\n");

    /* Simulate a full cross-module request: HTTP handler -> DB query -> AI inference -> MQ publish */
    csilk_otlp_span_t* http_span =
        csilk_otlp_tracer_start_span("HTTP:POST /api/v1/predict", nullptr);
    assert(http_span != nullptr);

    /* DB sub-span inherits HTTP trace context */
    csilk_otlp_span_t* db_span = csilk_otlp_tracer_start_span("DB:SELECT features", nullptr);
    assert(db_span != nullptr);
    assert(strcmp(db_span->trace_id, http_span->trace_id) == 0);
    assert(strcmp(db_span->parent_span_id, http_span->span_id) == 0);
    csilk_otlp_tracer_end_span(db_span, 1);

    /* AI sub-span inherits HTTP trace context */
    csilk_otlp_span_t* ai_span = csilk_otlp_tracer_start_span("AI:inference:resnet50", nullptr);
    assert(ai_span != nullptr);
    assert(strcmp(ai_span->trace_id, http_span->trace_id) == 0);
    assert(strcmp(ai_span->parent_span_id, http_span->span_id) == 0);

    /* MQ sub-span under AI (nested) */
    csilk_otlp_span_t* mq_span = csilk_otlp_tracer_start_span("MQ:publish:prediction", nullptr);
    assert(mq_span != nullptr);
    assert(strcmp(mq_span->trace_id, http_span->trace_id) == 0);
    assert(strcmp(mq_span->parent_span_id, ai_span->span_id) == 0);
    csilk_otlp_tracer_end_span(mq_span, 1);
    csilk_otlp_tracer_end_span(ai_span, 1);
    csilk_otlp_tracer_end_span(http_span, 1);

    /* Verify all spans are in the global buffer */
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    assert(ctx != nullptr);
    csilk_test_ctx_set_request(ctx, "GET", "/admin/apm/spans");
    csilk_otlp_apm_spans_handler(ctx);
    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(ctx, &body_len);
    assert(body != nullptr && body_len > 0);
    assert(strstr(body, "HTTP:POST /api/v1/predict") != nullptr);
    assert(strstr(body, "DB:SELECT features") != nullptr);
    assert(strstr(body, "AI:inference:resnet50") != nullptr);
    assert(strstr(body, "MQ:publish:prediction") != nullptr);
    csilk_test_ctx_free(ctx);

    printf("test_otlp_cross_module_span_chaining passed\n");
}

static void
test_otlp_batch_exporter_lifecycle(void)
{
    printf("Testing OTLP batch exporter async export + backpressure...\n");

    int         flush_count = 0;
    static char last_flush_json[4096];

    /* Use a small batch size to trigger flush quickly */
    csilk_otlp_exporter_t* exp = csilk_otlp_exporter_new("http://localhost:4318/v1/traces", 4);
    assert(exp != nullptr);

    /* Record 10 spans — should trigger 2+ flushes (batch=4) */
    csilk_otlp_span_t span;
    memset(&span, 0, sizeof(span));
    for (int i = 0; i < 10; i++) {
        snprintf(span.name, sizeof(span.name), "Span-%d", i);
        snprintf(span.trace_id, sizeof(span.trace_id), "%032x", (unsigned)(0xABCDEF + i));
        snprintf(span.span_id, sizeof(span.span_id), "%016x", (unsigned)i);
        csilk_otlp_exporter_record_span(exp, &span);
    }

    /* Export JSON */
    char out_buf[8192];
    int  exported = _csilk_otlp_exporter_export_json(exp, out_buf, sizeof(out_buf));
    assert(exported >= 0);

    /* Record more spans, then gRPC frame export */
    for (int i = 0; i < 4; i++) {
        snprintf(span.name, sizeof(span.name), "GRPC-Span-%d", i);
        csilk_otlp_exporter_record_span(exp, &span);
    }
    uint8_t grpc_buf[8192];
    int     grpc_len = csilk_otlp_exporter_export_grpc(exp, grpc_buf, sizeof(grpc_buf));
    assert(grpc_len >= 0);
    if (grpc_len > 5) {
        assert(grpc_buf[0] == 0); /* compression flag */
    }

    /* Start/stop async worker */
    int rc = csilk_otlp_exporter_start(exp, 100);
    assert(rc == 0);
    /* Give the worker a moment to process */
    csilk_sleep_ms(200); /* 200ms */
    csilk_otlp_exporter_stop(exp);

    csilk_otlp_exporter_free(exp);

    printf("test_otlp_batch_exporter_lifecycle passed\n");
}

static void
test_otlp_trace_context_and_middleware(void)
{
    char tid[33] = {0};
    char sid[17] = {0};
    assert(csilk_otlp_get_current_trace_context(tid, sizeof(tid), sid, sizeof(sid)) == -1);
    csilk_otlp_pop_trace_context();

    csilk_otlp_push_trace_context(nullptr, nullptr);
    csilk_otlp_pop_trace_context();
    csilk_otlp_push_trace_context("0123456789abcdef0123456789abcdef", "fedcba9876543210");
    assert(csilk_otlp_get_current_trace_context(tid, sizeof(tid), sid, sizeof(sid)) == 0);
    assert(strcmp(tid, "0123456789abcdef0123456789abcdef") == 0);
    assert(strcmp(sid, "fedcba9876543210") == 0);
    csilk_otlp_pop_trace_context();

    csilk_trace_middleware(nullptr);
    assert(csilk_ctx_get_trace_id(nullptr) == nullptr);
    assert(csilk_ctx_get_span_id(nullptr) == nullptr);

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    assert(ctx != nullptr);
    csilk_test_ctx_set_request(ctx, "GET", "/v1/trace");
    csilk_trace_middleware(ctx);
    csilk_otlp_span_t* s_null = csilk_otlp_tracer_start_span_ctx(nullptr, "anon:op");
    assert(s_null != nullptr);
    csilk_otlp_tracer_end_span(s_null, 1);
    csilk_otlp_span_t* s_plain = csilk_otlp_tracer_start_span_ctx(ctx, "plain:op");
    assert(s_plain != nullptr);
    csilk_otlp_tracer_end_span(s_plain, 1);
    csilk_test_ctx_free(ctx);

    atomic_store(&g_srv_ready, 0);
    csilk_thread_t srv_thr;
    assert(csilk_thread_create(&srv_thr, otlp_srv_thread, nullptr) == 0);
    while (!atomic_load(&g_srv_ready)) {
        csilk_sleep_ms(5);
    }

    char        resp[8192];
    const char* req_valid =
        "GET /v1/trace HTTP/1.1\r\nHost: localhost\r\n"
        "traceparent: 00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01\r\n"
        "Connection: close\r\n\r\n";
    assert(otlp_http_exchange(req_valid, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "4bf92f3577b34da6a3ce929d0e0e4736") != nullptr);

    const char* req_bad = "GET /v1/trace HTTP/1.1\r\nHost: localhost\r\n"
                          "traceparent: 00-zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz-00f067aa0ba902b7-01\r\n"
                          "Connection: close\r\n\r\n";
    assert(otlp_http_exchange(req_bad, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200 OK") != nullptr);

    const char* req_err =
        "GET /v1/missing HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    assert(otlp_http_exchange(req_err, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "404") != nullptr);

    const char* req_spans =
        "GET /apm/spans HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    assert(otlp_http_exchange(req_spans, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "200 OK") != nullptr);
    assert(strstr(resp, "[") != nullptr);

    const char* req_ui = "GET /apm/ HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    assert(otlp_http_exchange(req_ui, resp, sizeof(resp)) > 0);
    assert(strstr(resp, "csilk APM") != nullptr);

    csilk_server_t* srv = atomic_load(&g_test_srv);
    if (srv != nullptr) {
        csilk_server_stop(srv);
    }
    csilk_thread_join(&srv_thr);
    printf("test_otlp_trace_context_and_middleware passed\n");
}

static void
test_otlp_export_ui_and_sampling(void)
{
    csilk_otlp_tracer_set_buffer_size(64);
    csilk_otlp_tracer_end_span(nullptr, 0);

    csilk_otlp_span_t* root = csilk_otlp_tracer_start_span("root:export", nullptr);
    csilk_otlp_span_t* child = csilk_otlp_tracer_start_span("child:export", root->span_id);
    assert(child != nullptr);

    char   small[8];
    size_t out_len = 0;
    assert(_csilk_otlp_export_span_json(nullptr, small, sizeof(small), &out_len) == -1);
    assert(_csilk_otlp_export_span_json(child, small, sizeof(small), &out_len) == -1);

    char json_buf[2048];
    assert(_csilk_otlp_export_span_json(child, json_buf, sizeof(json_buf), &out_len) == 0);
    assert(out_len > 0);
    assert(strstr(json_buf, "parentSpanId") != nullptr);
    assert(strstr(json_buf, "durationMs") != nullptr);
    csilk_otlp_tracer_end_span(child, 1);
    csilk_otlp_tracer_end_span(root, 1);

    csilk_ctx_t* ui_ctx = csilk_test_ctx_new();
    assert(ui_ctx != nullptr);
    csilk_test_ctx_set_request(ui_ctx, "GET", "/apm");
    csilk_otlp_apm_ui_handler(ui_ctx);
    assert(csilk_ctx_get_status(ui_ctx) == 200);
    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(ui_ctx, &body_len);
    assert(body != nullptr && strstr(body, "csilk APM") != nullptr);
    csilk_test_ctx_free(ui_ctx);

    csilk_otlp_serve_apm_ui(nullptr, nullptr);
    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    csilk_otlp_serve_apm_ui(app, "/apm/");
    csilk_app_free(app);

    csilk_otlp_tracer_set_sample_rate(2);
    for (int i = 0; i < 2050; i++) {
        csilk_otlp_span_t* s = csilk_otlp_tracer_start_span("bulk", nullptr);
        assert(s != nullptr);
        csilk_otlp_tracer_end_span(s, 1);
    }
    printf("test_otlp_export_ui_and_sampling passed\n");
}

int
main(void)
{
    assert(csilk_winsock_init() == 0);
    g_port = csilk_test_pick_localhost_port();
    if (g_port < 0) {
        fprintf(stderr, "Error: failed to allocate a free loopback port\n");
        return 1;
    }
    test_otlp_trace_span_lifecycle();
    test_otlp_trace_child_span_nesting();
    test_otlp_apm_spans_json_handler();
    test_otlp_cross_module_span_chaining();
    test_otlp_batch_exporter_lifecycle();
    test_otlp_trace_context_and_middleware();
    test_otlp_export_ui_and_sampling();
    printf("All test_otlp_trace_span tests passed successfully!\n");
    return 0;
}
