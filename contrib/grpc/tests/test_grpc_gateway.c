#include <arpa/inet.h>
#include <assert.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "csilk/app/app.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/protocols/grpc.h"

static int g_stream_msgs = 0;

typedef struct {
    csilk_app_t* app;
    int          port;
} grpc_test_srv_t;

static void
on_gw_stream_msg(csilk_grpc_stream_t* stream, const uint8_t* data, size_t len, void* user_data)
{
    (void)stream;
    (void)data;
    (void)len;
    (void)user_data;
    g_stream_msgs++;
}

static int
pick_loopback_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(bind(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0);
    socklen_t len = sizeof(addr);
    assert(getsockname(fd, (struct sockaddr*)&addr, &len) == 0);
    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static void
srv_thread_fn(void* arg)
{
    grpc_test_srv_t* s = (grpc_test_srv_t*)arg;
    csilk_app_run(s->app, s->port);
}

static void
gw_test_handler(csilk_ctx_t* c)
{
    const char* grpc_status = csilk_get_response_header(c, "grpc-status");
    if (grpc_status) {
        csilk_status(c, 200);
        return;
    }
    csilk_string(c, 200, "plain-ok");
}

static int
send_raw_http(int         port,
              const char* raw_req,
              size_t      raw_len,
              char*       resp_buf,
              size_t      resp_cap)
{
    int sock = -1;
    for (int i = 0; i < 200; i++) {
        sock = socket(AF_INET, SOCK_STREAM, 0);
        assert(sock >= 0);
        struct sockaddr_in addr = {0};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        addr.sin_port = htons((uint16_t)port);
        if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            break;
        }
        close(sock);
        sock = -1;
        struct timespec ts = {0, 2000000L};
        nanosleep(&ts, nullptr);
    }
    assert(sock >= 0);
    assert(send(sock, raw_req, raw_len, 0) == (ssize_t)raw_len);

    size_t total = 0;
    while (total + 1 < resp_cap) {
        ssize_t n = recv(sock, resp_buf + total, resp_cap - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
    }
    resp_buf[total] = '\0';
    close(sock);
    return (int)total;
}

static const char*
find_body(const char* resp, size_t total_len, size_t* out_body_len)
{
    for (size_t i = 0; i + 3 < total_len; i++) {
        if (resp[i] == '\r' && resp[i + 1] == '\n' && resp[i + 2] == '\r' &&
            resp[i + 3] == '\n') {
            *out_body_len = total_len - (i + 4);
            return resp + i + 4;
        }
    }
    *out_body_len = 0;
    return nullptr;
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

    assert(csilk_grpc_frame_encode(payload, sizeof(payload), nullptr, sizeof(frame_buf)) == -1);
    assert(csilk_grpc_frame_encode(payload, sizeof(payload), frame_buf, 5) == -1);

    printf("test_grpc_frame_encode: PASS\n");
}

static void
test_grpc_gateway_middleware(void)
{
    printf("Testing gRPC Gateway middleware...\n");

    /* NULL ctx is safe no-op */
    csilk_grpc_gateway_middleware(nullptr);

    csilk_app_t* app = csilk_app_new(nullptr);
    assert(app != nullptr);
    csilk_app_use(app, csilk_grpc_gateway_middleware);
    csilk_app_post(app, "/gw", gw_test_handler);

    int             port = pick_loopback_port();
    grpc_test_srv_t srv = {.app = app, .port = port};
    csilk_thread_t  th;
    assert(csilk_thread_create(&th, srv_thread_fn, &srv) == 0);

    char   resp[4096];
    char   req[1024];
    int    req_len;
    int    resp_len;
    size_t body_len = 0;

    /* 1. Non-gRPC request passes through without gRPC response headers */
    const char* json_body = "{\"hello\":\"world\"}";
    req_len = snprintf(req,
                       sizeof(req),
                       "POST /gw HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n"
                       "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                       "Connection: close\r\n\r\n%s",
                       port,
                       strlen(json_body),
                       json_body);
    resp_len = send_raw_http(port, req, (size_t)req_len, resp, sizeof(resp));
    assert(resp_len > 0);
    assert(strstr(resp, "200 OK") != nullptr);
    assert(strstr(resp, "grpc-status:") == nullptr);
    const char* body1 = find_body(resp, (size_t)resp_len, &body_len);
    assert(body1 != nullptr && body_len == 8 && memcmp(body1, "plain-ok", 8) == 0);

    /* 2. application/grpc+json with body encodes 5-byte frame */
    req_len = snprintf(req,
                       sizeof(req),
                       "POST /gw HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n"
                       "Content-Type: application/grpc+json\r\nContent-Length: %zu\r\n"
                       "Connection: close\r\n\r\n%s",
                       port,
                       strlen(json_body),
                       json_body);
    resp_len = send_raw_http(port, req, (size_t)req_len, resp, sizeof(resp));
    assert(resp_len > 0);
    assert(strstr(resp, "application/grpc") != nullptr);
    assert(strstr(resp, "grpc-status: 0") != nullptr);
    const char* body2 = find_body(resp, (size_t)resp_len, &body_len);
    assert(body2 != nullptr && body_len == strlen(json_body) + 5);
    assert(body2[0] == 0);
    assert(memcmp(body2 + 5, json_body, strlen(json_body)) == 0);

    /* 3. X-gRPC-Gateway: 1 header trigger */
    req_len = snprintf(req,
                       sizeof(req),
                       "POST /gw HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n"
                       "X-gRPC-Gateway: 1\r\nContent-Length: 0\r\n"
                       "Connection: close\r\n\r\n",
                       port);
    resp_len = send_raw_http(port, req, (size_t)req_len, resp, sizeof(resp));
    assert(resp_len > 0);
    assert(strstr(resp, "grpc-status: 0") != nullptr);

    csilk_server_stop(csilk_app_server(app));
    csilk_thread_join(&th);
    csilk_app_free(app);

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
        assert(csilk_grpc_metadata_parse(&meta[i], 1, nullptr, &t) == 0);
        assert(t > 0);
    }
    assert(csilk_grpc_metadata_parse(nullptr, 0, nullptr, nullptr) == -1);

    /* Byte-by-byte fragmented stream feed + zero-length frame + closed stream errors */
    g_stream_msgs = 0;
    csilk_grpc_stream_t* s =
        csilk_grpc_stream_new(CSILK_GRPC_STREAM_CLIENT_STREAMING, on_gw_stream_msg, nullptr);
    assert(s != nullptr);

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

    assert(csilk_grpc_stream_send(s, nullptr, 0, 1) == 0);
    assert(csilk_grpc_stream_closed(s) == 1);
    assert(csilk_grpc_stream_send(s, nullptr, 0, 0) == -1);
    assert(csilk_grpc_stream_feed(s, zero_frame, 5) == -1);
    assert(csilk_grpc_stream_closed(nullptr) == 1);
    csilk_grpc_stream_end(nullptr);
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
