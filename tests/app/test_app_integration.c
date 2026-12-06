#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/stat.h>

#include "../test_compat.h"
#include "csilk/app/app.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

#define BUFSIZE 65536

static _Atomic int     server_ready = 0;
static csilk_server_t* g_server = nullptr;
static csilk_app_t*    g_app = nullptr;
static int             g_port = 0;

static int  g_tests_passed = 0;
static int  g_tests_failed = 0;
static char g_static_dir1[CSILK_PATH_MAX];
static char g_static_dir2[CSILK_PATH_MAX];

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
read_response(csilk_socket_t sock, char* buf, size_t size)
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
                long clen = strtol(cl + 16, nullptr, 10);
                if (total >= (int)(hdr_end - buf + 4 + clen)) {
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
connect_server(void)
{
    for (int retry = 0; retry < 50; retry++) {
        csilk_socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock == CSILK_INVALID_SOCKET) {
            return CSILK_INVALID_SOCKET;
        }
        struct sockaddr_in addr;
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        addr.sin_port = htons(g_port);
        if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            return sock;
        }
        csilk_close_socket(sock);
        csilk_sleep_ms(10);
    }
    return CSILK_INVALID_SOCKET;
}

static int
send_request(csilk_socket_t sock, const char* req)
{
    return (int)csilk_test_send(sock, req, strlen(req), 0);
}

/* ---- Custom handler ---- */
static void
hello_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "App Integration Hello!");
}

/* ---- Server thread ---- */
static void*
run_app(void* arg)
{
    (void)arg;
    g_app = csilk_app_new(nullptr);
    csilk_app_log_json(g_app, 1);
    csilk_app_get(g_app, "/hello", hello_handler);
    csilk_app_static(g_app, "/app", g_static_dir1);
    csilk_app_static(g_app, "/app2", g_static_dir2);
    g_server = csilk_app_server(g_app);
    atomic_thread_fence(memory_order_seq_cst);
    server_ready = 1;
    csilk_app_run(g_app, g_port);
    csilk_app_free(g_app);
    g_app = nullptr;
    return nullptr;
}

/* ---- Tests ---- */
static void
test_get_hello(void)
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /hello (connect)", 0);
        return;
    }
    const char* req = "GET /hello HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /hello (response received)", n > 0);
    test_result("GET /hello (status 200)", expect_status(buf, 200));
    test_result("GET /hello (body)", expect_body(buf, "App Integration Hello!"));
}

#ifdef CSILK_HAS_OPENAPI
static void
test_openapi_json(void)
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /openapi.json (connect)", 0);
        return;
    }
    const char* req = "GET /openapi.json HTTP/1.1\r\nHost: localhost\r\nConnection: "
                      "close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /openapi.json (response received)", n > 0);
    int status_ok = expect_status(buf, 200);
    int body_ok = expect_body(buf, "\"openapi\"");
    int paths_ok = expect_body(buf, "\"/hello\"");
    test_result("GET /openapi.json (status 200)", status_ok);
    test_result("GET /openapi.json (JSON body)", body_ok);
    test_result("GET /openapi.json (paths)", paths_ok);
    if (!status_ok || !body_ok || !paths_ok) {
        const char* hdr_end = strstr(buf, "\r\n\r\n");
        if (hdr_end) {
            printf("  [DEBUG] openapi body (%d bytes): %.500s\n",
                   n - (int)(hdr_end + 4 - buf),
                   hdr_end + 4);
        } else {
            printf("  [DEBUG] openapi response (%d bytes): %.300s\n", n, buf);
        }
    }
}

static void
test_docs(void)
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /docs (connect)", 0);
        return;
    }
    const char* req = "GET /docs HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /docs (response received)", n > 0);
    test_result("GET /docs (status 200)", expect_status(buf, 200));
    test_result("GET /docs (HTML body)", expect_body(buf, "<html"));
}

static void
test_swagger_alias(void)
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /swagger (connect)", 0);
        return;
    }
    const char* req = "GET /swagger HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /swagger (response received)", n > 0);
    test_result("GET /swagger (status 200)", expect_status(buf, 200));
    test_result("GET /swagger (HTML body)", expect_body(buf, "<html"));
}

static void
test_csilk_docs_static(void)
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /csilk-docs/index.css (connect)", 0);
        return;
    }
    const char* req = "GET /csilk-docs/index.css HTTP/1.1\r\nHost: "
                      "localhost\r\nConnection: "
                      "close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /csilk-docs/index.css (response received)", n > 0);
    test_result("GET /csilk-docs/index.css (status 200)", expect_status(buf, 200));
    int has_html = expect_body(buf, "html");
    if (!has_html) {
        const char* hdr_end = strstr(buf, "\r\n\r\n");
        if (hdr_end) {
            printf("  [DEBUG] csilk-docs body (%d bytes): %.300s\n",
                   n - (int)(hdr_end + 4 - buf),
                   hdr_end + 4);
        }
    }
    test_result("GET /csilk-docs/index.css (CSS body)", has_html);
}

static void
test_openapi_disabled(void)
{
    /* Disable OpenAPI to trigger the 404 fallback path */
    csilk_app_enable_openapi(g_app, 0);
    csilk_sleep_ms(50);

    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /openapi.json disabled (connect)", 0);
        csilk_app_enable_openapi(g_app, 1);
        return;
    }
    const char* req = "GET /openapi.json HTTP/1.1\r\nHost: localhost\r\nConnection: "
                      "close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);

    csilk_app_enable_openapi(g_app, 1);
    csilk_sleep_ms(50);

    test_result("GET /openapi.json disabled (response received)", n > 0);
    test_result("GET /openapi.json disabled (status 404)", expect_status(buf, 404));
}
#endif

static void
test_not_found(void)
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
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /nonexistent (response received)", n > 0);
    test_result("GET /nonexistent (status 404)", expect_status(buf, 404));
}

static void
test_static_prefix_boundary(void)
{
    csilk_socket_t sock = connect_server();
    if (sock == CSILK_INVALID_SOCKET) {
        test_result("GET /app2/hello.txt (connect)", 0);
        return;
    }
    const char* req =
        "GET /app2/hello.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    send_request(sock, req);
    char buf[BUFSIZE] = {0};
    int  n = read_response(sock, buf, sizeof(buf));
    csilk_close_socket(sock);
    test_result("GET /app2/hello.txt (response received)", n > 0);
    test_result("GET /app2/hello.txt (status 200)", expect_status(buf, 200));
    test_result("GET /app2/hello.txt (body FROM_APP2)", expect_body(buf, "FROM_APP2"));
}

static void
write_static_fixture(const char* dir, const char* content)
{
    char path[CSILK_PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/hello.txt", dir);
    FILE* f = fopen(path, "w");
    if (f) {
        fputs(content, f);
        fclose(f);
    }
}

static void
remove_static_fixture(const char* dir)
{
    char path[CSILK_PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/hello.txt", dir);
    csilk_unlink(path);
    csilk_test_rmdir(dir);
}

int
main(void)
{
    if (csilk_winsock_init() != 0) {
        return 1;
    }
    g_port = csilk_test_pick_localhost_port();
    if (g_port < 0) {
        fprintf(stderr, "Error: failed to allocate a free loopback port\n");
        return 1;
    }

    csilk_test_ignore_sigpipe();
    printf("=== App Integration Tests ===\n\n");

    if (csilk_test_mkdtemp(g_static_dir1, sizeof(g_static_dir1), "csilk_static_app") != nullptr) {
        write_static_fixture(g_static_dir1, "FROM_APP");
    }
    if (csilk_test_mkdtemp(g_static_dir2, sizeof(g_static_dir2), "csilk_static_app2") != nullptr) {
        write_static_fixture(g_static_dir2, "FROM_APP2");
    }

    pthread_t thread;
    pthread_create(&thread, nullptr, run_app, nullptr);
    while (!server_ready) {
        csilk_sleep_ms(10);
    }
    csilk_sleep_ms(100);

    test_get_hello();
    csilk_sleep_ms(10);
#ifdef CSILK_HAS_OPENAPI
    test_openapi_json();
    csilk_sleep_ms(10);
    test_docs();
    csilk_sleep_ms(10);
    test_swagger_alias();
    csilk_sleep_ms(10);
    test_csilk_docs_static();
    csilk_sleep_ms(10);
    test_openapi_disabled();
    csilk_sleep_ms(10);
#endif
    test_not_found();
    csilk_sleep_ms(10);
    test_static_prefix_boundary();
    csilk_sleep_ms(10);

    csilk_server_stop(g_server);
    pthread_join(thread, nullptr);

    remove_static_fixture(g_static_dir1);
    remove_static_fixture(g_static_dir2);

    printf("\n=== Results: %d passed, %d failed ===\n", g_tests_passed, g_tests_failed);
    return g_tests_failed > 0 ? 1 : 0;
}
