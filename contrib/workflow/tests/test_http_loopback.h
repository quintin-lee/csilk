#pragma once
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "csilk/app/app.h"
#include "csilk/core/server/server.h"

typedef struct {
    csilk_app_t* app;
    int          port;
} csilk_loopback_srv_t;

static inline int
csilk_test_pick_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    socklen_t len = sizeof(addr);
    if (getsockname(fd, (struct sockaddr*)&addr, &len) != 0) {
        close(fd);
        return -1;
    }
    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static inline void*
_csilk_test_srv_thread(void* arg)
{
    csilk_loopback_srv_t* s = (csilk_loopback_srv_t*)arg;
    csilk_app_run(s->app, s->port);
    return NULL;
}

static inline int
csilk_test_http_request(int         port,
                        const char* method,
                        const char* path,
                        const char* body,
                        char*       resp_buf,
                        size_t      resp_cap)
{
    int sock = -1;
    for (int i = 0; i < 200; i++) {
        sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            return -1;
        }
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
        nanosleep(&ts, NULL);
    }
    if (sock < 0) {
        return -1;
    }

    char req[4096];
    int  req_len = 0;
    if (body) {
        size_t blen = strlen(body);
        req_len = snprintf(req,
                           sizeof(req),
                           "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n"
                           "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                           "Connection: close\r\n\r\n%s",
                           method,
                           path,
                           port,
                           blen,
                           body);
    } else {
        req_len = snprintf(req,
                           sizeof(req),
                           "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n"
                           "Connection: close\r\n\r\n",
                           method,
                           path,
                           port);
    }
    if (req_len <= 0 || send(sock, req, (size_t)req_len, 0) < 0) {
        close(sock);
        return -1;
    }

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
