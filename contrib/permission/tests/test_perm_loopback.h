#pragma once

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "csilk/app/app.h"
#include "csilk/core/sync.h"

typedef struct {
    csilk_app_t* app;
    int          port;
} perm_test_srv_t;

static inline int
perm_test_pick_port(void)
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

static inline void
perm_test_srv_thread(void* arg)
{
    perm_test_srv_t* s = (perm_test_srv_t*)arg;
    csilk_app_run(s->app, s->port);
}

static inline int
perm_test_http_get(int port, const char* path, const char* extra_hdr, char* resp, size_t cap)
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

    char req[1024];
    int  req_len = snprintf(req,
                            sizeof(req),
                            "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%s"
                            "Connection: close\r\n\r\n",
                            path,
                            port,
                            extra_hdr ? extra_hdr : "");
    assert(req_len > 0 && send(sock, req, (size_t)req_len, 0) == req_len);

    size_t total = 0;
    while (total + 1 < cap) {
        ssize_t n = recv(sock, resp + total, cap - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
    }
    resp[total] = '\0';
    close(sock);
    return (int)total;
}
