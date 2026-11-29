#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"

static int g_stream_msgs = 0;

static void
on_gw_stream_msg(csilk_grpc_stream_t* stream, const uint8_t* data, size_t len, void* user_data)
{
    (void)stream;
    (void)data;
    (void)len;
    (void)user_data;
    g_stream_msgs++;
}

static void
test_grpc_frame_encode(void)
{
    printf("Testing gRPC 5-byte Frame Encoding...\n");

    const uint8_t payload[] = {0x08, 0x2a, 0x12, 0x05, 'c', 's', 'i', 'l', 'k'};
    uint8_t       frame_buf[32] = {0};

    int frame_len = csilk_grpc_frame_encode(payload, sizeof(payload), frame_buf, sizeof(frame_buf));
    assert(frame_len == (int)(sizeof(payload) + 5));
    assert(frame_buf[0] == 0x00);
    assert(frame_buf[1] == 0x00);
    assert(frame_buf[2] == 0x00);
    assert(frame_buf[3] == 0x00);
    assert(frame_buf[4] == 0x09);
    assert(memcmp(frame_buf + 5, payload, sizeof(payload)) == 0);

    assert(csilk_grpc_frame_encode(payload, sizeof(payload), NULL, sizeof(frame_buf)) == -1);
    assert(csilk_grpc_frame_encode(payload, sizeof(payload), frame_buf, 5) == -1);

    printf("test_grpc_frame_encode: PASS\n");
}

static void
test_grpc_gateway_middleware(void)
{
    printf("Testing gRPC Gateway middleware...\n");

    /* NULL ctx is safe no-op */
    csilk_grpc_gateway_middleware(NULL);

    /* Non-gRPC request passes through without gRPC response headers */
    csilk_ctx_t*    plain = csilk_test_ctx_new();
    csilk_handler_t handlers[] = {nullptr};
    csilk_test_ctx_set_handlers(plain, handlers);
    csilk_set_request_header(plain, "content-type", "application/json");
    csilk_grpc_gateway_middleware(plain);
    assert(csilk_get_response_header(plain, "grpc-status") == NULL);
    csilk_test_ctx_free(plain);

    /* application/grpc+json with body encodes 5-byte frame */
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(ctx, handlers);
    const char* json_body = "{\"hello\":\"world\"}";
    csilk_test_ctx_set_body(ctx, json_body, strlen(json_body));
    csilk_set_request_header(ctx, "content-type", "application/grpc+json");
    csilk_grpc_gateway_middleware(ctx);

    const char* res_ct = csilk_get_response_header(ctx, "content-type");
    const char* grpc_status = csilk_get_response_header(ctx, "grpc-status");
    assert(res_ct != NULL && strcmp(res_ct, "application/grpc") == 0);
    assert(grpc_status != NULL && strcmp(grpc_status, "0") == 0);
    size_t         out_len = 0;
    const uint8_t* out_body = (const uint8_t*)csilk_get_response_body(ctx, &out_len);
    assert(out_body != NULL && out_len == strlen(json_body) + 5);
    assert(out_body[0] == 0);
    assert(memcmp(out_body + 5, json_body, strlen(json_body)) == 0);
    csilk_test_ctx_free(ctx);

    /* X-gRPC-Gateway: 1 header trigger */
    csilk_ctx_t* gw = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(gw, handlers);
    csilk_set_request_header(gw, "x-grpc-gateway", "1");
    csilk_grpc_gateway_middleware(gw);
    assert(strcmp(csilk_get_response_header(gw, "grpc-status"), "0") == 0);
    csilk_test_ctx_free(gw);

    printf("test_grpc_gateway_middleware: PASS\n");
}

static void
test_grpc_timeout_and_stream_edges(void)
{
    csilk_kv_t meta[] = {
        {"grpc-timeout", "2M" },
        {"grpc-timeout", "3S" },
        {"grpc-timeout", "1h" },
        {"grpc-timeout", "1H" },
        {"grpc-timeout", "42u"},
    };
    for (size_t i = 0; i < sizeof(meta) / sizeof(meta[0]); i++) {
        int64_t t = -1;
        assert(csilk_grpc_metadata_parse(&meta[i], 1, NULL, &t) == 0);
        assert(t > 0);
    }
    assert(csilk_grpc_metadata_parse(NULL, 0, NULL, NULL) == -1);

    /* Byte-by-byte fragmented stream feed + zero-length frame + closed stream errors */
    g_stream_msgs = 0;
    csilk_grpc_stream_t* s =
        csilk_grpc_stream_new(CSILK_GRPC_STREAM_CLIENT_STREAMING, on_gw_stream_msg, NULL);
    assert(s != NULL);

    uint8_t zero_frame[5] = {0, 0, 0, 0, 0};
    for (size_t i = 0; i < sizeof(zero_frame); i++) {
        assert(csilk_grpc_stream_feed(s, &zero_frame[i], 1) == 0);
    }
    assert(g_stream_msgs == 1);

    uint8_t frag_frame[8] = {0, 0, 0, 0, 3, 'a', 'b', 'c'};
    for (size_t i = 0; i < sizeof(frag_frame); i++) {
        assert(csilk_grpc_stream_feed(s, &frag_frame[i], 1) == 0);
    }
    assert(g_stream_msgs == 2);

    assert(csilk_grpc_stream_send(s, NULL, 0, 1) == 0);
    assert(csilk_grpc_stream_closed(s) == 1);
    assert(csilk_grpc_stream_send(s, NULL, 0, 0) == -1);
    assert(csilk_grpc_stream_feed(s, zero_frame, 5) == -1);
    assert(csilk_grpc_stream_closed(NULL) == 1);
    csilk_grpc_stream_end(NULL);
    csilk_grpc_stream_destroy(s);
}

int
main(void)
{
    test_grpc_frame_encode();
    test_grpc_gateway_middleware();
    test_grpc_timeout_and_stream_edges();
    printf("All gRPC Gateway tests passed successfully!\n");
    return 0;
}
