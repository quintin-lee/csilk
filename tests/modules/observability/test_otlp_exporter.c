#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../test_compat.h"
#include "csilk/core/platform.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "modules/observability/otlp_internal.h"

static int
bytes_contain(const uint8_t* hay, size_t hay_len, const uint8_t* needle, size_t needle_len)
{
    if (needle_len == 0 || needle_len > hay_len) {
        return 0;
    }
    for (size_t i = 0; i + needle_len <= hay_len; i++) {
        if (memcmp(hay + i, needle, needle_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static void
test_otlp_exporter_basic()
{
    printf("Testing OpenTelemetry OTLP Exporter...\n");

    csilk_otlp_exporter_t* exp = csilk_otlp_exporter_new("http://localhost:4318/v1/traces", 10);
    assert(exp != NULL);

    csilk_otlp_span_t span1 = {.trace_id = "4bf92f3577b34da6a3ce929d0e0e4736",
                               .span_id = "00f067aa0ba902b7",
                               .parent_span_id = "",
                               .name = "GET /api/v1/users",
                               .start_time_ns = 1700000000000000000ULL,
                               .end_time_ns = 1700000000050000000ULL,
                               .status_code = 200};

    csilk_otlp_exporter_record_span(exp, &span1);

    char json_buf[1024] = {0};
    int  count = _csilk_otlp_exporter_export_json(exp, json_buf, sizeof(json_buf));

    assert(count == 1);
    assert(strstr(json_buf, "resourceSpans") != NULL);
    assert(strstr(json_buf, "4bf92f3577b34da6a3ce929d0e0e4736") != NULL);
    assert(strstr(json_buf, "GET /api/v1/users") != NULL);

    printf("[OTLP Exporter JSON] %s\n", json_buf);
    csilk_otlp_exporter_free(exp);

    printf("test_otlp_exporter_basic: PASS\n");
}

static void
test_otlp_exporter_export_grpc()
{
    printf("Testing OpenTelemetry OTLP/gRPC Exporter...\n");

    csilk_otlp_exporter_t* exp = csilk_otlp_exporter_new("http://localhost:4317", 10);
    assert(exp != NULL);

    csilk_otlp_span_t span1 = {.trace_id = "4bf92f3577b34da6a3ce929d0e0e4736",
                               .span_id = "00f067aa0ba902b7",
                               .parent_span_id = "",
                               .name = "POST /api/v1/grpc",
                               .start_time_ns = 1700000000000000000ULL,
                               .end_time_ns = 1700000000050000000ULL,
                               .status_code = 200};

    csilk_otlp_exporter_record_span(exp, &span1);

    uint8_t grpc_buf[2048] = {0};
    int     frame_len = csilk_otlp_exporter_export_grpc(exp, grpc_buf, sizeof(grpc_buf));

    assert(frame_len > 5);
    const uint8_t* payload = grpc_buf + 5;
    size_t         payload_len = (size_t)frame_len - 5;

    /* gRPC envelope: uncompressed flag + 4-byte big-endian length must match. */
    assert(grpc_buf[0] == 0x00);
    uint32_t be_len = ((uint32_t)grpc_buf[1] << 24) | ((uint32_t)grpc_buf[2] << 16) |
                      ((uint32_t)grpc_buf[3] << 8) | (uint32_t)grpc_buf[4];
    assert(be_len == payload_len);

    /* The payload must be genuine protobuf: trace_id is emitted as 16 raw bytes
     * (field 1), not as its ASCII hex string. */
    const uint8_t trace_id_bytes[16] = {0x4b,
                                        0xf9,
                                        0x2f,
                                        0x35,
                                        0x77,
                                        0xb3,
                                        0x4d,
                                        0xa6,
                                        0xa3,
                                        0xce,
                                        0x92,
                                        0x9d,
                                        0x0e,
                                        0x0e,
                                        0x47,
                                        0x36};
    assert(bytes_contain(payload, payload_len, trace_id_bytes, sizeof(trace_id_bytes)));

    /* Span name is a length-delimited string (field 5). */
    assert(bytes_contain(
        payload, payload_len, (const uint8_t*)"POST /api/v1/grpc", strlen("POST /api/v1/grpc")));

    /* status_code=200 maps to OTLP StatusCode OK=1, encoded as the Status
     * submessage at field 15 (tag 0x7A, len=2, code field 1 = 1) -> 0x7A 0x02 0x08 0x01. */
    const uint8_t status_bytes[4] = {0x7A, 0x02, 0x08, 0x01};
    assert(bytes_contain(payload, payload_len, status_bytes, sizeof(status_bytes)));

    /* The ASCII hex trace string must NOT be present (that would indicate JSON). */
    assert(bytes_contain(payload, payload_len, (const uint8_t*)"4bf92f3577b34da6", 16) == 0);

    /* Verify protobuf Resource contains service.name="csilk" */
    assert(bytes_contain(payload, payload_len, (const uint8_t*)"service.name", 12));
    assert(bytes_contain(payload, payload_len, (const uint8_t*)"csilk", 5));

    csilk_otlp_exporter_free(exp);
    printf("test_otlp_exporter_export_grpc: PASS\n");
}

static void
_test_flush_collector(const char* json, void* user_data)
{
    atomic_int* flush_count = (atomic_int*)user_data;
    if (json && strstr(json, "resourceSpans")) {
        atomic_fetch_add(flush_count, 1);
    }
}

static void
test_otlp_exporter_background_worker(void)
{
    printf("Testing OpenTelemetry OTLP Exporter Background Worker...\n");

    csilk_otlp_exporter_t* exp = csilk_otlp_exporter_new("http://localhost:4318/v1/traces", 5);
    assert(exp != NULL);

    atomic_int flush_count = 0;
    csilk_otlp_exporter_set_flush_cb(exp, _test_flush_collector, &flush_count);

    int rc = csilk_otlp_exporter_start(exp, 50); /* 50ms flush interval */
    assert(rc == 0);

    csilk_otlp_span_t span = {.trace_id = "11112222333344445555666677778888",
                              .span_id = "1234567890abcdef",
                              .name = "WorkerTask",
                              .start_time_ns = 1000,
                              .end_time_ns = 2000,
                              .status_code = 1};
    csilk_otlp_exporter_record_span(exp, &span);

    /* Poll up to ~500 ms for the background worker to flush; a single fixed
     * sleep is timing-sensitive and flakes on slower/scheduler-starved CI.
     * The first flush at the 50 ms interval usually lands well within this
     * budget, but Windows CI occasionally needs more headroom. */
    for (int attempt = 0; attempt < 10 && atomic_load(&flush_count) < 1; attempt++) {
        csilk_io_sleep(50);
    }
    assert(atomic_load(&flush_count) >= 1);

    csilk_otlp_exporter_stop(exp);
    csilk_otlp_exporter_free(exp);
    printf("test_otlp_exporter_background_worker: PASS\n");
}

typedef struct {
    csilk_socket_t listen_fd;
    atomic_int     received;
    atomic_int     attempts;
    int            fail_first_n;
    char           req_buf[4096];
} mock_otlp_srv_t;

static void
_mock_otlp_srv_fn(void* arg)
{
    mock_otlp_srv_t* srv = (mock_otlp_srv_t*)arg;
    for (;;) {
        csilk_socket_t cli = accept(srv->listen_fd, NULL, NULL);
        if (cli == CSILK_INVALID_SOCKET) {
            break;
        }
        int    att = atomic_fetch_add(&srv->attempts, 1) + 1;
        size_t total = 0;
        for (int i = 0; i < 8 && total + 1 < sizeof(srv->req_buf); i++) {
            ptrdiff_t n =
                csilk_test_recv(cli, srv->req_buf + total, sizeof(srv->req_buf) - 1 - total, 0);
            if (n <= 0) {
                break;
            }
            total += (size_t)n;
            srv->req_buf[total] = '\0';
            if (strstr(srv->req_buf, "\r\n\r\n") != NULL &&
                strstr(srv->req_buf, "resourceSpans") != NULL) {
                break;
            }
        }
        if (att <= srv->fail_first_n) {
            const char* err_resp = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: "
                                   "0\r\nConnection: close\r\n\r\n";
            (void)csilk_test_send(cli, err_resp, strlen(err_resp), 0);
            csilk_close_socket(cli);
            continue;
        }
        const char* ok_resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
        (void)csilk_test_send(cli, ok_resp, strlen(ok_resp), 0);
        csilk_close_socket(cli);
        atomic_store(&srv->received, 1);
        break;
    }
}

static csilk_socket_t
bind_loopback_listener(int* out_port)
{
    csilk_socket_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd != CSILK_INVALID_SOCKET);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) == 0);
    assert(listen(lfd, 8) == 0);
    socklen_t alen = sizeof(addr);
    assert(getsockname(lfd, (struct sockaddr*)&addr, &alen) == 0);
    *out_port = ntohs(addr.sin_port);
    return lfd;
}

static void
test_otlp_exporter_native_http_post(void)
{
    printf("Testing OpenTelemetry OTLP Exporter Native HTTP POST...\n");

    int            port = 0;
    csilk_socket_t lfd = bind_loopback_listener(&port);

    mock_otlp_srv_t srv = {.listen_fd = lfd, .received = 0, .attempts = 0, .fail_first_n = 0};
    csilk_thread_t  srv_th;
    assert(csilk_thread_create(&srv_th, _mock_otlp_srv_fn, &srv) == 0);

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/traces", port);
    csilk_otlp_exporter_t* exp = csilk_otlp_exporter_new(url, 4);
    assert(exp != NULL);
    assert(csilk_otlp_exporter_start(exp, 30) == 0);

    csilk_otlp_span_t span = {.trace_id = "11112222333344445555666677778888",
                              .span_id = "abcdef1234567890",
                              .name = "NativeHttpSpan",
                              .start_time_ns = 1000,
                              .end_time_ns = 2000,
                              .status_code = 200};
    csilk_otlp_exporter_record_span(exp, &span);

    for (int i = 0; i < 40 && atomic_load(&srv.received) == 0; i++) {
        csilk_sleep_ms(25);
    }
    assert(atomic_load(&srv.received) == 1);
    assert(strstr(srv.req_buf, "POST /v1/traces HTTP/1.1") != NULL);
    assert(strstr(srv.req_buf, "Content-Type: application/json") != NULL);
    assert(strstr(srv.req_buf, "\"service.name\"") != NULL);
    assert(strstr(srv.req_buf, "\"csilk\"") != NULL);
    assert(strstr(srv.req_buf, "NativeHttpSpan") != NULL);

    csilk_otlp_exporter_stop(exp);
    csilk_otlp_exporter_free(exp);
    csilk_thread_join(&srv_th);
    csilk_close_socket(lfd);
    printf("test_otlp_exporter_native_http_post: PASS\n");
}

static void
test_otlp_exporter_http_retry_and_drain(void)
{
    printf("Testing OpenTelemetry OTLP Exporter HTTP 503 retry and stop drain...\n");

    int            port = 0;
    csilk_socket_t lfd = bind_loopback_listener(&port);

    mock_otlp_srv_t srv = {.listen_fd = lfd, .received = 0, .attempts = 0, .fail_first_n = 1};
    csilk_thread_t  srv_th;
    assert(csilk_thread_create(&srv_th, _mock_otlp_srv_fn, &srv) == 0);

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/custom/otlp", port);
    csilk_otlp_exporter_t* exp = csilk_otlp_exporter_new(url, 2);
    assert(exp != NULL);
    assert(csilk_otlp_exporter_start(exp, 50) == 0);

    csilk_otlp_span_t span = {.trace_id = "11112222333344445555666677778888",
                              .span_id = "abcdef1234567890",
                              .name = "RetryHttpSpan",
                              .start_time_ns = 1000,
                              .end_time_ns = 2000,
                              .status_code = 500};
    csilk_otlp_exporter_record_span(exp, &span);

    for (int i = 0; i < 60 && atomic_load(&srv.received) == 0; i++) {
        csilk_sleep_ms(25);
    }
    assert(atomic_load(&srv.received) == 1);
    assert(atomic_load(&srv.attempts) == 2);
    assert(strstr(srv.req_buf, "POST /custom/otlp HTTP/1.1") != NULL);
    assert(strstr(srv.req_buf, "RetryHttpSpan") != NULL);

    csilk_otlp_exporter_stop(exp);
    csilk_otlp_exporter_free(exp);
    csilk_thread_join(&srv_th);
    csilk_close_socket(lfd);
    printf("test_otlp_exporter_http_retry_and_drain: PASS\n");
}

static void
test_otlp_exporter_bad_url_safe(void)
{
    printf("Testing OpenTelemetry OTLP Exporter Bad URL Safety...\n");
    const char* bad_urls[] = {
        "file:///etc/passwd",
        "http://127.0.0.1\r\nInjected: 1/v1/traces",
        "http://[::1/v1/traces",
        "http://127.0.0.1:notaport/v1/traces",
    };
    for (size_t i = 0; i < sizeof(bad_urls) / sizeof(bad_urls[0]); i++) {
        csilk_otlp_exporter_t* exp = csilk_otlp_exporter_new(bad_urls[i], 4);
        assert(exp != NULL);
        assert(csilk_otlp_exporter_start(exp, 20) == 0);
        csilk_otlp_span_t span = {.trace_id = "11112222333344445555666677778888",
                                  .span_id = "abcdef1234567890",
                                  .name = "BadUrlSpan",
                                  .start_time_ns = 1000,
                                  .end_time_ns = 2000,
                                  .status_code = 200};
        csilk_otlp_exporter_record_span(exp, &span);
        csilk_sleep_ms(30);
        csilk_otlp_exporter_stop(exp);
        csilk_otlp_exporter_free(exp);
    }
    printf("test_otlp_exporter_bad_url_safe: PASS\n");
}

int
main()
{
    (void)csilk_winsock_init();
    test_otlp_exporter_basic();
    test_otlp_exporter_export_grpc();
    test_otlp_exporter_background_worker();
    test_otlp_exporter_native_http_post();
    test_otlp_exporter_http_retry_and_drain();
    test_otlp_exporter_bad_url_safe();
    printf("All OTLP Exporter tests passed successfully!\n");
    return 0;
}
