#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "internal/internal.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

#define BUFSIZE 8192

static _Atomic int     server_ready = 0;
static csilk_server_t* g_server = nullptr;
static int             g_port = 0;

static void
hello_handler(csilk_ctx_t* c)
{
    // Large enough to trigger gzip
    char body[2000];
    memset(body, 'A', 1999);
    body[1999] = '\0';
    csilk_string(c, CSILK_STATUS_OK, body);
}

static void*
run_server(void* arg)
{
    (void)arg;
    csilk_router_t* router = csilk_router_new();
    csilk_handler_t h1[] = {csilk_gzip_middleware, hello_handler};
    csilk_router_add(router, "GET", "/", h1, 2);

    g_server = csilk_server_new(router);
    server_ready = 1;
    csilk_server_run(g_server, g_port);
    csilk_server_free(g_server);
    csilk_router_free(router);
    return nullptr;
}

static csilk_socket_t
connect_server()
{
    csilk_socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == CSILK_INVALID_SOCKET) {
        return CSILK_INVALID_SOCKET;
    }
    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons(g_port);
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        csilk_close_socket(sock);
        return CSILK_INVALID_SOCKET;
    }
    return sock;
}

int
main()
{
    assert(csilk_winsock_init() == 0);
    g_port = csilk_test_pick_localhost_port();
    if (g_port < 0) {
        fprintf(stderr, "Error: failed to allocate a free loopback port\n");
        return 1;
    }

    pthread_t thread;
    pthread_create(&thread, nullptr, run_server, nullptr);
    while (!server_ready) {
    }
    csilk_sleep_ms(100);

    printf("Reproduction: Keep-alive with Gzip...\n");

    csilk_socket_t sock = connect_server();
    assert(sock != CSILK_INVALID_SOCKET);

    // Request 1: with Gzip
    const char* req1 = "GET / HTTP/1.1\r\nHost: localhost\r\nAccept-Encoding: "
                       "gzip\r\nConnection: keep-alive\r\n\r\n";
    csilk_test_send(sock, req1, strlen(req1), 0);

    char      buf1[BUFSIZE] = {0};
    ptrdiff_t n1 = csilk_test_recv(sock, buf1, sizeof(buf1), 0);
    assert(n1 > 0);
    assert(strstr(buf1, "Content-Encoding: gzip") != nullptr);
    printf("  Request 1 (Gzip) OK\n");

    // Request 2: without Gzip on same connection
    // If is_async is not reset, this will hang!
    const char* req2 = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    csilk_test_send(sock, req2, strlen(req2), 0);

    printf("  Waiting for Request 2 response (might hang if bug exists)...\n");
    char buf2[BUFSIZE] = {0};

    // Use select with timeout to avoid hanging forever
    fd_set         fds;
    struct timeval tv = {2, 0}; // 2 seconds timeout
    FD_ZERO(&fds);
    FD_SET(sock, &fds);
#ifdef _WIN32
    int ret = select(0, &fds, nullptr, nullptr, &tv);
#else
    int ret = select(sock + 1, &fds, nullptr, nullptr, &tv);
#endif

    if (ret <= 0) {
        printf("  FAIL: Request 2 timed out! (is_async not reset bug "
               "confirmed)\n");
        csilk_close_socket(sock);
        csilk_server_stop(g_server);
        pthread_join(thread, nullptr);
        return 1;
    }

    ptrdiff_t n2 = csilk_test_recv(sock, buf2, sizeof(buf2), 0);
    assert(n2 > 0);
    assert(strstr(buf2, "HTTP/1.1 200 OK") != nullptr);
    printf("  Request 2 OK (is_async was reset)\n");

    csilk_close_socket(sock);
    csilk_server_stop(g_server);
    pthread_join(thread, nullptr);

    printf("Test passed!\n");
    return 0;
}
