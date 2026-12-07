#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int
main()
{
    test_otlp_exporter_basic();
    test_otlp_exporter_export_grpc();
    test_otlp_exporter_background_worker();
    printf("All OTLP Exporter tests passed successfully!\n");
    return 0;
}
