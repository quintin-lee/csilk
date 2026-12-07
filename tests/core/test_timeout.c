#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "internal/internal.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

static csilk_server_t* g_server = nullptr;
static _Atomic int     server_ready = 0;
static int             g_port = 0;

void
idle_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "ok");
}

void*
run_server(void* arg)
{
    (void)arg;
    csilk_router_t* router = csilk_router_new();
    csilk_group_t*  group = csilk_group_new(router, "/");
    csilk_GET(group, "/idle", idle_handler);

    g_server = csilk_server_new(router);
    csilk_server_config_t cfg = {.idle_timeout_ms = 300,
                                 .max_body_size = 1048576,
                                 .max_header_size = 65536,
                                 .listen_backlog = 128};
    csilk_server_set_config(g_server, &cfg);

    atomic_thread_fence(memory_order_seq_cst);
    server_ready = 1;

    csilk_server_run(g_server, g_port);

    csilk_server_free(g_server);
    csilk_group_free(group);
    csilk_router_free(router);
    return nullptr;
}

int
main()
{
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

    // Wait for server to be ready
    int retries = 0;
    while (!server_ready && retries < 10) {
        csilk_sleep_ms(50); // 50ms
        retries++;
    }

    csilk_socket_t     sock = CSILK_INVALID_SOCKET;
    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons(g_port);

    for (int r = 0; r < 50; r++) {
        sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock == CSILK_INVALID_SOCKET) {
            continue;
        }
        if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            break;
        }
        csilk_close_socket(sock);
        sock = CSILK_INVALID_SOCKET;
        csilk_sleep_ms(10);
    }

    if (sock == CSILK_INVALID_SOCKET) {
        perror("connect");
        printf("FAIL: connect\n");
        csilk_server_stop(g_server);
        pthread_join(thread, nullptr);
        return 1;
    }
    const char* req = "GET /idle HTTP/1.1\r\nConnection: close\r\n\r\n";
    csilk_test_send(sock, req, strlen(req), 0);

    // Blocking read for response
    char buf[1024] = {0};
    int  n = (int)csilk_test_recv(sock, buf, sizeof(buf) - 1, 0);
    int  passed = 1;
    if (n <= 0) {
        printf("FAIL: No response (n=%d)\n", n);
        passed = 0;
    } else {
        buf[n] = '\0';
        printf("  Response: %s", buf);
        if (!strstr(buf, "200 OK")) {
            printf("FAIL: Expected 200\n");
            passed = 0;
        } else {
            printf("  (got 200 OK)\n");
        }
    }

    csilk_close_socket(sock);
    csilk_server_stop(g_server);
    pthread_join(thread, nullptr);
    return passed ? 0 : 1;
}
