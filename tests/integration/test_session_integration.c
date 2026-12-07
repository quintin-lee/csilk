#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "csilk/app/app.h"
#include "csilk/csilk.h"
#include "csilk/middleware/middleware.h"
#include "csilk/test/test.h"
#define BUF 8192
static int             pass = 0, fail = 0;
static int             g_port = 0;
static csilk_server_t* srv = NULL;
#define TR(n, o)                                                                                   \
    do {                                                                                           \
        if (o) {                                                                                   \
            printf("  PASS: %s\n", n);                                                             \
            pass++;                                                                                \
        } else {                                                                                   \
            printf("  FAIL: %s\n", n);                                                             \
            fail++;                                                                                \
        }                                                                                          \
    } while (0)
static csilk_socket_t
conn(void)
{
    csilk_socket_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == CSILK_INVALID_SOCKET) {
        return CSILK_INVALID_SOCKET;
    }
    struct sockaddr_in a = {.sin_family = AF_INET,
                            .sin_addr.s_addr = inet_addr("127.0.0.1"),
                            .sin_port = htons(g_port)};
    if (connect(s, (struct sockaddr*)&a, sizeof(a)) < 0) {
        csilk_close_socket(s);
        return CSILK_INVALID_SOCKET;
    }
    return s;
}
static int
recv_resp(csilk_socket_t s, char* b, size_t sz)
{
    fd_set f;
    int    t = 0;
    while (t < (int)sz - 1) {
        struct timeval tv = {2, 0};
        FD_ZERO(&f);
        FD_SET(s, &f);
#ifdef _WIN32
        if (select(0, &f, NULL, NULL, &tv) <= 0) {
#else
        if (select(s + 1, &f, NULL, NULL, &tv) <= 0) {
#endif
            break;
        }
        int n = (int)csilk_test_recv(s, b + t, (int)sz - 1 - t, 0);
        if (n <= 0) {
            break;
        }
        t += n;
        b[t] = 0;
        if (strstr(b, "\r\n\r\n")) {
            char* cl = strstr(b, "Content-Length: ");
            if (!cl) {
                cl = strstr(b, "content-length: ");
            }
            if (cl) {
                int cln = atoi(cl + 16);
                int bl = t - (strstr(b, "\r\n\r\n") + 4 - b);
                if (bl >= cln) {
                    break;
                }
            } else {
                break;
            }
        }
    }
    return t;
}
static int
exp_status(const char* r, int e)
{
    char s[32];
    snprintf(s, 32, "HTTP/1.1 %d", e);
    return strstr(r, s) != NULL;
}
static int
exp_body(const char* r, const char* b)
{
    const char* p = strstr(r, "\r\n\r\n");
    return p ? (strstr(p + 4, b) != NULL) : 0;
}
static void
read_h(csilk_ctx_t* c)
{
    csilk_session_t* s = csilk_session_new(c, nullptr);
    if (s) {
        const char* sid = csilk_session_get_id(c);
        if (sid) {
            char b[128];
            snprintf(b, 128, "SID:%s", sid);
            csilk_string(c, 200, b);
        } else {
            csilk_string(c, 200, "No session");
        }
        csilk_session_free(c, s);
    } else {
        csilk_string(c, 200, "No session");
    }
}
static void
write_h(csilk_ctx_t* c)
{
    csilk_session_t* s = csilk_session_new(c, nullptr);
    if (s) {
        csilk_session_set(c, "user", "alice");
        csilk_string(c, 200, "Session set");
        csilk_session_free(c, s);
    } else {
        csilk_string(c, 200, "Session failed");
    }
}
static _Atomic int ready = 0;
static void*
run_srv(void* a)
{
    (void)a;
    csilk_app_t* app = csilk_app_new(NULL);
    csilk_app_get(app, "/session/read", read_h);
    csilk_app_get(app, "/session/write", write_h);
    ready = 1;
    srv = csilk_app_server(app);
    csilk_app_run(app, g_port);
    csilk_app_free(app);
    return NULL;
}
static void
t_no_cookie(void)
{
    csilk_socket_t s = conn();
    if (s == CSILK_INVALID_SOCKET) {
        TR("no-cookie connect", 0);
        return;
    }
    const char* r = "GET /session/read HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    csilk_test_send(s, r, strlen(r), 0);
    char b[BUF] = {0};
    int  n = recv_resp(s, b, sizeof(b));
    csilk_close_socket(s);
    TR("no-cookie resp", n > 0);
    TR("no-cookie 200", exp_status(b, 200));
}
static void
t_with_cookie(void)
{
    csilk_socket_t s = conn();
    if (s == CSILK_INVALID_SOCKET) {
        TR("with-cookie connect", 0);
        return;
    }
    const char* r = "GET /session/read HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    csilk_test_send(s, r, strlen(r), 0);
    char b[BUF] = {0};
    int  n = recv_resp(s, b, sizeof(b));
    csilk_close_socket(s);
    TR("with-cookie resp", n > 0);
    TR("with-cookie 200", exp_status(b, 200));
}
static void
t_set(void)
{
    csilk_socket_t s = conn();
    if (s == CSILK_INVALID_SOCKET) {
        TR("set connect", 0);
        return;
    }
    const char* r = "GET /session/write HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    csilk_test_send(s, r, strlen(r), 0);
    char b[BUF] = {0};
    int  n = recv_resp(s, b, sizeof(b));
    csilk_close_socket(s);
    TR("set resp", n > 0);
    TR("set 200", exp_status(b, 200));
    TR("set body", exp_body(b, "Session set"));
}
int
main(void)
{
    printf("=== Session Integration ===\n\n");
    if (csilk_winsock_init() != 0) {
        return 1;
    }
    g_port = csilk_test_pick_localhost_port();
    if (g_port < 0) {
        fprintf(stderr, "Error: failed to allocate a free loopback port\n");
        return 1;
    }
    csilk_test_ignore_sigpipe();
    pthread_t th;
    pthread_create(&th, NULL, run_srv, NULL);
    while (!ready) {
        csilk_sleep_ms(10);
    }
    csilk_sleep_ms(50);
    t_no_cookie();
    t_with_cookie();
    t_set();
    if (srv) {
        csilk_server_stop(srv);
    }
    pthread_join(th, NULL);
    printf("\n=== %d passed, %d failed ===\n", pass, fail);
    return fail > 0 ? 1 : 0;
}
