#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "../test_compat.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

static int g_port = 0;

static void
dummy_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "OK");
}

static _Atomic int     server_ready = 0;
static csilk_server_t* global_server = nullptr;

static void*
run_server(void* arg)
{
    (void)arg;
    csilk_router_t* router = csilk_router_new();
    csilk_handler_t h[] = {dummy_handler};
    csilk_router_add(router, "GET", "/", h, 1);

    global_server = csilk_server_new(router);
    // Set a very small connection limit for testing
    csilk_server_set_max_connections(global_server, 1);

    server_ready = 1;
    csilk_server_run(global_server, g_port);

    csilk_server_free(global_server);
    csilk_router_free(router);
    return nullptr;
}

static csilk_socket_t
connect_server()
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
    int retries = 0;
    while (!server_ready && retries++ < 100) {
        csilk_sleep_ms(10);
    }
    if (!server_ready) {
        printf("FAIL: server failed to start\n");
        pthread_join(thread, nullptr);
        return 1;
    }

    printf("Testing max_connections limit...\n");
    // Connect first client and KEEP IT OPEN
    csilk_socket_t sock1 = connect_server();
    assert(sock1 != CSILK_INVALID_SOCKET);

    // Give server a bit of time to process the first connection
    csilk_sleep_ms(50);

    // Connect second client - should be accepted and IMMEDIATELY CLOSED by server
    csilk_socket_t sock2 = connect_server();
    assert(sock2 != CSILK_INVALID_SOCKET);

    char buf[1024];
    int  n = (int)csilk_test_recv(sock2, buf, sizeof(buf), 0);
    // Should get 0 (FIN) or error because server closed it
    assert(n <= 0);

    csilk_close_socket(sock2);
    csilk_close_socket(sock1);

#ifdef TEST_OOM
    printf("Testing OOM during connection (pool_get failure)...\n");
    // Reset server connection limit to something larger
    csilk_server_set_max_connections(global_server, 10);

    g_oom_fail_after = 0; // Fail next allocation
    g_oom_count = 0;

    csilk_socket_t sock3 = connect_server();
    if (sock3 != CSILK_INVALID_SOCKET) {
        csilk_test_set_sock_timeout_ms(sock3, 500);
        n = (int)csilk_test_recv(sock3, buf, sizeof(buf), 0);
        // We don't strictly assert n here because if the server failed to accept,
        // n might be -1 (timeout). The goal is to ensure NO CRASH.
        csilk_close_socket(sock3);
    }

    g_oom_fail_after = -1;
#endif

    printf("Stopping server...\n");
    csilk_server_stop(global_server);
    pthread_join(thread, nullptr);

    printf("test_server_limits: PASS\n");
    return 0;
}
