#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "internal/internal.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

#define BUFSIZE 4096

static int g_tests_passed = 0;
static int g_tests_failed = 0;
static int g_port = 0;

static void
test_result(const char* name, int ok)
{
    if (ok) {
        printf("  PASS: %s\n", name);
        g_tests_passed++;
    } else {
        printf("  FAIL: %s\n", name);
        g_tests_failed++;
    }
}

static int
recv_response(csilk_socket_t sock, char* buf, size_t size)
{
    fd_set         fds;
    struct timeval tv = {3, 0};
    int            total = 0;
    while (total < (int)size - 1) {
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
#ifdef _WIN32
        int ret = select(0, &fds, nullptr, nullptr, &tv);
#else
        int ret = select(sock + 1, &fds, nullptr, nullptr, &tv);
#endif
        if (ret <= 0) {
            break;
        }
        int n = (int)csilk_test_recv(sock, buf + total, (int)size - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += n;
        buf[total] = '\0';
        char* hdr_end = strstr(buf, "\r\n\r\n");
        if (hdr_end) {
            char* cl = strstr(buf, "Content-Length: ");
            if (!cl) {
                cl = strstr(buf, "content-length: ");
            }
            if (cl) {
                int content_len = atoi(cl + 16);
                int body_len = total - (int)(hdr_end + 4 - buf);
                if (body_len >= content_len) {
                    break;
                }
            }
        }
    }
    return total;
}

static int
expect_status(const char* resp, int expected)
{
    char expected_str[32];
    snprintf(expected_str, sizeof(expected_str), "HTTP/1.1 %d", expected);
    return strstr(resp, expected_str) != nullptr;
}

static int
expect_body(const char* resp, const char* body)
{
    const char* hdr_end = strstr(resp, "\r\n\r\n");
    if (!hdr_end) {
        return 0;
    }
    const char* body_start = hdr_end + 4;
    return strstr(body_start, body) != nullptr;
}

static csilk_socket_t
connect_server()
{
    csilk_socket_t sock;
    for (int retry = 0; retry < 50; retry++) {
        sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock == CSILK_INVALID_SOCKET) {
            return CSILK_INVALID_SOCKET;
        }
        struct sockaddr_in addr;
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        addr.sin_port = htons(g_port);
        if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) >= 0) {
            return sock;
        }
        csilk_close_socket(sock);
        csilk_sleep_ms(20); /* 20 ms */
    }
    return CSILK_INVALID_SOCKET;
}

static int
send_request(csilk_socket_t sock, const char* req)
{
    return (int)csilk_test_send(sock, req, strlen(req), 0);
}

/* ---- Handlers ---- */
static void
stream_handler(csilk_ctx_t* c)
{
    csilk_response_write(c, (uint8_t*)"Hello ", 6);
    csilk_response_write(c, (uint8_t*)"World", 5);
    csilk_response_end(c);
}

static void
ws_handler(csilk_ctx_t* c)
{
    csilk_ws_handshake(c);
}

static void
hello_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "Hello, World!");
}

static void
user_handler(csilk_ctx_t* c)
{
    const char* id = csilk_ctx_get_param(c, "id");
    if (id) {
        char resp[256];
        snprintf(resp, sizeof(resp), "User ID: %s", id);
        csilk_string(c, CSILK_STATUS_OK, resp);
    } else {
        csilk_string(c, CSILK_STATUS_BAD_REQUEST, "Missing user ID");
    }
}

static void
login_handler(csilk_ctx_t* c)
{
    csilk_json_t* json = csilk_bind_json(c);
    if (!json) {
        csilk_string(c, CSILK_STATUS_BAD_REQUEST, "Invalid JSON");
        return;
    }
    csilk_json_t* username = csilk_json_get(json, "username");
    csilk_json_t* password = csilk_json_get(json, "password");
    if (!csilk_json_is_string(username) || !csilk_json_is_string(password)) {
        csilk_json_free(json);
        csilk_string(c, CSILK_STATUS_BAD_REQUEST, "Username and password required");
        return;
    }
    if (strcmp(csilk_json_string_value(username), "admin") == 0 &&
        strcmp(csilk_json_string_value(password), "pass") == 0) {
        csilk_json_t* resp = csilk_json_object();
        csilk_json_add_string(resp, "token", "test123");
        csilk_json_add_string(resp, "status", "ok");
        csilk_json(c, CSILK_STATUS_OK, resp);
    } else {
        csilk_string(c, CSILK_STATUS_UNAUTHORIZED, "Invalid credentials");
    }
    csilk_json_free(json);
}

static int
test_validator(const char* token)
{
    return token && strcmp(token, "valid_token") == 0;
}

static void
protected_handler(csilk_ctx_t* c)
{
    const char* token = csilk_ctx_get_header(c, "Authorization");
    if (!token || !test_validator(token)) {
        csilk_string(c, CSILK_STATUS_UNAUTHORIZED, "Unauthorized");
        return;
    }
    csilk_string(c, CSILK_STATUS_OK, "Protected data");
}

static void
api_handler(csilk_ctx_t* c)
{
    csilk_json_t* data = csilk_json_object();
    csilk_json_add_string(data, "key", "value");
    csilk_json_add_number(data, "num", 42);
    csilk_json(c, CSILK_STATUS_OK, data);
}

static void
echo_handler(csilk_ctx_t* c)
{
    const char* name = csilk_ctx_get_query(c, "name");
    if (name) {
        char resp[256];
        snprintf(resp, sizeof(resp), "Echo: %s", name);
        csilk_string(c, CSILK_STATUS_OK, resp);
    } else {
        csilk_string(c, CSILK_STATUS_OK, "Echo: none");
    }
}

#ifdef CSILK_HAS_MIDDLEWARE
static void
ratelimit_target_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "OK");
}

static void
test_ratelimit_mw(csilk_ctx_t* c)
{
    csilk_rate_limit_middleware(c, 2);
}
#endif

/* ---- Server thread ---- */
static _Atomic int     server_ready = 0;
static csilk_server_t* test_server = NULL;

static void*
run_server(void* arg)
{
    (void)arg;
    csilk_router_t* router = csilk_router_new();

    csilk_group_t* api = csilk_group_new(router, "/api");
    csilk_GET(api, "/data", api_handler);

    csilk_handler_t h1[] = {hello_handler};
    csilk_router_add(router, "GET", "/", h1, 1);
    csilk_handler_t h2[] = {user_handler};
    csilk_router_add(router, "GET", "/user/:id", h2, 1);
    csilk_handler_t h3[] = {login_handler};
    csilk_router_add(router, "POST", "/login", h3, 1);
    csilk_handler_t h4[] = {protected_handler};
    csilk_router_add(router, "GET", "/protected", h4, 1);
    csilk_handler_t h5[] = {echo_handler};
    csilk_router_add(router, "GET", "/echo", h5, 1);
    csilk_handler_t h6[] = {ws_handler};
    csilk_router_add(router, "GET", "/ws", h6, 1);
    csilk_handler_t h7[] = {stream_handler};
    csilk_router_add(router, "GET", "/stream", h7, 1);
#ifdef CSILK_HAS_MIDDLEWARE
    csilk_handler_t h8[] = {test_ratelimit_mw, ratelimit_target_handler};
    csilk_router_add(router, "GET", "/limited", h8, 2);
#endif

    csilk_server_t* server = csilk_server_new(router);
    server_ready = 1;
    test_server = server;
    csilk_server_run(server, g_port);

    csilk_server_free(server);
    csilk_group_free(api);
    csilk_router_free(router);
    return nullptr;
}

/* ---- Tests ---- */
static void
test_get_root()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET / (connect)", 0);
        return;
    }
    const char* req = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET / (response received)", n > 0);
    test_result("GET / (status 200)", expect_status(buf, CSILK_STATUS_OK));
    test_result("GET / (body 'Hello, World!')", expect_body(buf, "Hello, World!"));
}

static void
test_get_user_param()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /user/42 (connect)", 0);
        return;
    }
    const char* req = "GET /user/42 HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /user/42 (response)", n > 0);
    test_result("GET /user/42 (status 200)", expect_status(buf, CSILK_STATUS_OK));
    test_result("GET /user/42 (body)", expect_body(buf, "User ID: 42"));
}

static void
test_get_api_data()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /api/data (connect)", 0);
        return;
    }
    const char* req = "GET /api/data HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /api/data (response)", n > 0);
    test_result("GET /api/data (status 200)", expect_status(buf, CSILK_STATUS_OK));
    test_result("GET /api/data (JSON body)", expect_body(buf, "\"key\":\"value\""));
    test_result("GET /api/data (num field)", expect_body(buf, "\"num\":42"));
}

static void
test_post_login_ok()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("POST /login ok (connect)", 0);
        return;
    }
    const char* req = "POST /login HTTP/1.1\r\nHost: localhost\r\nContent-Type: "
                      "application/json\r\n"
                      "Content-Length: 38\r\nConnection: close\r\n\r\n"
                      "{\"username\":\"admin\",\"password\":\"pass\"}";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("POST /login ok (response)", n > 0);
    test_result("POST /login ok (status 200)", expect_status(buf, CSILK_STATUS_OK));
    test_result("POST /login ok (token)", expect_body(buf, "\"token\":\"test123\""));
}

static void
test_post_login_bad()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("POST /login bad (connect)", 0);
        return;
    }
    const char* req = "POST /login HTTP/1.1\r\nHost: localhost\r\nContent-Type: "
                      "application/json\r\n"
                      "Content-Length: 39\r\nConnection: close\r\n\r\n"
                      "{\"username\":\"admin\",\"password\":\"wrong\"}";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("POST /login bad (response)", n > 0);
    test_result("POST /login bad (status 401)", expect_status(buf, CSILK_STATUS_UNAUTHORIZED));
    int body_ok = expect_body(buf, "Invalid credentials");
    if (!body_ok) {
        printf("DEBUG: test_post_login_bad received: %s\n", buf);
    }
    test_result("POST /login bad (body)", body_ok);
}

static void
test_get_protected_ok()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /protected ok (connect)", 0);
        return;
    }
    const char* req = "GET /protected HTTP/1.1\r\nHost: localhost\r\nAuthorization: "
                      "valid_token\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /protected ok (response)", n > 0);
    test_result("GET /protected ok (status 200)", expect_status(buf, CSILK_STATUS_OK));
    test_result("GET /protected ok (body)", expect_body(buf, "Protected data"));
}

static void
test_get_protected_unauth()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /protected unauth (connect)", 0);
        return;
    }
    const char* req = "GET /protected HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /protected unauth (response)", n > 0);
    test_result("GET /protected unauth (status 401)",
                expect_status(buf, CSILK_STATUS_UNAUTHORIZED));
}

static void
test_get_not_found()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /nonexistent (connect)", 0);
        return;
    }
    const char* req = "GET /nonexistent HTTP/1.1\r\nHost: localhost\r\nConnection: "
                      "close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /nonexistent (response)", n > 0);
    test_result("GET /nonexistent (status 404)", expect_status(buf, CSILK_STATUS_NOT_FOUND));
}

static void
test_get_echo()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /echo (connect)", 0);
        return;
    }
    const char* req = "GET /echo?name=test HTTP/1.1\r\nHost: localhost\r\nConnection: "
                      "close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /echo (response)", n > 0);
    test_result("GET /echo (status 200)", expect_status(buf, CSILK_STATUS_OK));
    test_result("GET /echo (body)", expect_body(buf, "Echo: test"));
}

static void
test_keepalive()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("keep-alive (connect)", 0);
        return;
    }

    const char* req1 = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: "
                       "keep-alive\r\n\r\n";
    const char* req2 = "GET /echo?name=foo HTTP/1.1\r\nHost: localhost\r\nConnection: "
                       "keep-alive\r\n\r\n";
    const char* req3 = "GET /nonexistent HTTP/1.1\r\nHost: localhost\r\nConnection: "
                       "close\r\n\r\n";

    send_request(sock, req1);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    int  ok1 = n > 0 && expect_status(buf, CSILK_STATUS_OK) && expect_body(buf, "Hello, World!");

    memset(buf, 0, sizeof(buf));
    send_request(sock, req2);
    n = recv_response(sock, buf, sizeof(buf));
    int ok2 = n > 0 && expect_status(buf, CSILK_STATUS_OK) && expect_body(buf, "Echo: foo");

    memset(buf, 0, sizeof(buf));
    send_request(sock, req3);
    n = recv_response(sock, buf, sizeof(buf));
    int ok3 = n > 0 && expect_status(buf, CSILK_STATUS_NOT_FOUND);

    csilk_close_socket(sock);
    test_result("keep-alive req1: GET /", ok1);
    test_result("keep-alive req2: GET /echo?name=foo", ok2);
    test_result("keep-alive req3: GET /nonexistent (404)", ok3);
}

static void
test_post_invalid_json()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("POST /login bad json (connect)", 0);
        return;
    }
    const char* req = "POST /login HTTP/1.1\r\nHost: localhost\r\nContent-Type: "
                      "application/json\r\n"
                      "Content-Length: 11\r\nConnection: close\r\n\r\n"
                      "not-json!!!";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("POST /login bad json (response)", n > 0);
    test_result("POST /login bad json (status 400)", expect_status(buf, CSILK_STATUS_BAD_REQUEST));
}

static void
test_streaming_response()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /stream (connect)", 0);
        return;
    }
    const char* req = "GET /stream HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);

    /* Read until terminal chunk or EOF */
    char full[8192] = {0};
    int  total = 0;
    while (total < (int)sizeof(full) - 1) {
        fd_set         fds;
        struct timeval tv = {1, 0};
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
#ifdef _WIN32
        int ret = select(0, &fds, nullptr, nullptr, &tv);
#else
        int ret = select(sock + 1, &fds, nullptr, nullptr, &tv);
#endif
        if (ret <= 0) {
            break;
        }
        int n = (int)csilk_test_recv(sock, full + total, (int)sizeof(full) - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += n;
        full[total] = '\0';
        if (strstr(full, "0\r\n\r\n")) {
            break;
        }
    }
    csilk_close_socket(sock);
    test_result("GET /stream (response received)", total > 0);
    test_result("GET /stream (chunked encoding)",
                strstr(full, "Transfer-Encoding: chunked") != nullptr);
    test_result("GET /stream (chunk 1)", strstr(full, "6\r\nHello ") != nullptr);
    test_result("GET /stream (chunk 2)", strstr(full, "5\r\nWorld") != nullptr);
    test_result("GET /stream (final chunk)", strstr(full, "0\r\n\r\n") != nullptr);
}

static void
test_websocket_handshake()
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("WS handshake (connect)", 0);
        return;
    }
    const char* req = "GET /ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n"
                      "Connection: Upgrade\r\n"
                      "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                      "Sec-WebSocket-Version: 13\r\n\r\n";
    send_request(sock, req);
    char buf[4096] = {0};
    int  n = recv_response(sock, buf, sizeof(buf));
    test_result("WS handshake (response received)", n > 0);
    test_result("WS handshake (status 101)", expect_status(buf, CSILK_STATUS_SWITCHING_PROTOCOLS));
    test_result("WS handshake (Upgrade: websocket)", strstr(buf, "Upgrade: websocket") != nullptr);
    test_result("WS handshake (Sec-WebSocket-Accept)",
                strstr(buf, "Sec-WebSocket-Accept:") != nullptr);
    csilk_close_socket(sock);
}

#ifdef CSILK_HAS_MIDDLEWARE
static void
test_ratelimit_integration()
{
    csilk_socket_t sock1 = connect_server();
    csilk_socket_t sock2 = connect_server();
    csilk_socket_t sock3 = connect_server();
    if (sock1 == CSILK_INVALID_SOCKET || sock2 == CSILK_INVALID_SOCKET ||
        sock3 == CSILK_INVALID_SOCKET) {
        if (sock1 != CSILK_INVALID_SOCKET) {
            csilk_close_socket(sock1);
        }
        if (sock2 != CSILK_INVALID_SOCKET) {
            csilk_close_socket(sock2);
        }
        if (sock3 != CSILK_INVALID_SOCKET) {
            csilk_close_socket(sock3);
        }
        test_result("RateLimit (connect)", 0);
        return;
    }

    const char* req = "GET /limited HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";

    send_request(sock1, req);
    char buf1[BUFSIZE] = {0};
    recv_response(sock1, buf1, sizeof(buf1));
    test_result("RateLimit 1 (status 200)", expect_status(buf1, CSILK_STATUS_OK));

    send_request(sock2, req);
    char buf2[BUFSIZE] = {0};
    recv_response(sock2, buf2, sizeof(buf2));
    test_result("RateLimit 2 (status 200)", expect_status(buf2, CSILK_STATUS_OK));

    send_request(sock3, req);
    char buf3[BUFSIZE] = {0};
    recv_response(sock3, buf3, sizeof(buf3));
    printf("DEBUG: buf3:\n%s\n", buf3);
    test_result("RateLimit 3 (status 429)", expect_status(buf3, CSILK_STATUS_TOO_MANY_REQUESTS));

    csilk_close_socket(sock1);
    csilk_close_socket(sock2);
    csilk_close_socket(sock3);
}
#endif

int
main()
{
    printf("=== Integration Tests ===\n\n");
    if (csilk_winsock_init() != 0) {
        return 1;
    }

    g_port = csilk_test_pick_localhost_port();
    if (g_port < 0) {
        fprintf(stderr, "Error: failed to allocate a free loopback port\n");
        return 1;
    }
    pthread_t thread;
    pthread_create(&thread, nullptr, run_server, nullptr);
    while (!server_ready) {
        csilk_sleep_ms(10);
    }
    csilk_sleep_ms(50);

    test_get_root();
    test_get_user_param();
    test_get_api_data();
    test_post_login_ok();
    test_post_login_bad();
    test_post_invalid_json();
    test_get_protected_ok();
    test_get_protected_unauth();
    test_get_not_found();
    test_get_echo();
    test_keepalive();
    test_streaming_response();
    test_websocket_handshake();
#ifdef CSILK_HAS_MIDDLEWARE
    test_ratelimit_integration();
#endif

    /* Stop the server and wait for the server thread to finish */
    if (test_server) {
        csilk_server_stop(test_server);
    }
    pthread_join(thread, nullptr);

    printf("\n=== Results: %d passed, %d failed ===\n", g_tests_passed, g_tests_failed);
    return g_tests_failed > 0 ? 1 : 0;
}
