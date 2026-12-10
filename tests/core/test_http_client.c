/**
 * @file test_http_client.c
 * @brief Tests for pooled SSRF-safe outbound HTTP/1.1 client and reverse proxy SPI.
 * @copyright MIT License
 */

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"

typedef struct {
    csilk_socket_t listen_fd;
    int            port;
    _Atomic int    accept_count;
    _Atomic int    request_count;
    _Atomic int    stop;
} mock_keepalive_srv_t;

typedef struct {
    csilk_server_t* srv;
    int             port;
    _Atomic int     ready;
} server_thread_arg_t;

static const csilk_http_client_ops_t* g_hc_ops = nullptr;
static csilk_http_client_t*           g_proxy_client = nullptr;
static char                           g_upstream_url[128] = {0};
static char                           g_dead_url[128] = {0};

static const char*
find_hdr_val(const csilk_http_client_resp_t* r, const char* name)
{
    for (size_t i = 0; i < r->header_count; i++) {
        if (r->headers[i].key && strcasecmp(r->headers[i].key, name) == 0) {
            return r->headers[i].value;
        }
    }
    return nullptr;
}

static const char*
_hc_test_find_ci(const char* hay, const char* needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0) {
        return hay;
    }
    for (const char* p = hay; *p != '\0'; p++) {
        size_t i = 0;
        while (i < nlen && p[i] != '\0' &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return p;
        }
    }
    return nullptr;
}

static void
mock_keepalive_thread(void* arg)
{
    mock_keepalive_srv_t* m = (mock_keepalive_srv_t*)arg;
    while (!atomic_load_explicit(&m->stop, memory_order_acquire)) {
        struct sockaddr_in cli = {0};
        socklen_t          clen = sizeof(cli);
        csilk_socket_t     cfd = accept(m->listen_fd, (struct sockaddr*)&cli, &clen);
        if (cfd == CSILK_INVALID_SOCKET) {
#ifndef _WIN32
            if (errno == EINTR) {
                continue;
            }
#endif
            break;
        }
        atomic_fetch_add_explicit(&m->accept_count, 1, memory_order_relaxed);

        char buf[4096];
        for (;;) {
            ptrdiff_t n = csilk_test_recv(cfd, buf, sizeof(buf) - 1, 0);
            if (n <= 0) {
                break;
            }
            buf[n] = '\0';
            int req_no = atomic_fetch_add_explicit(&m->request_count, 1, memory_order_relaxed) + 1;
            const char* resp = nullptr;
            if (req_no == 2) {
                resp = "HTTP/1.1 200 OK\r\n"
                       "Transfer-Encoding: chunked\r\n"
                       "Connection: keep-alive\r\n"
                       "X-Req-Num: 2\r\n"
                       "\r\n"
                       "5\r\nhello\r\n"
                       "6\r\n-chunk\r\n"
                       "0\r\n\r\n";
            } else {
                resp = "HTTP/1.1 200 OK\r\n"
                       "Content-Length: 7\r\n"
                       "Connection: keep-alive\r\n"
                       "X-Req-Num: 1\r\n"
                       "\r\n"
                       "ok-body";
            }
            size_t rlen = strlen(resp);
            size_t sent = 0;
            while (sent < rlen) {
                ptrdiff_t w = csilk_test_send(cfd, resp + sent, rlen - sent, 0);
                if (w <= 0) {
                    break;
                }
                sent += (size_t)w;
            }
        }
        csilk_close_socket(cfd);
    }
}

static void
test_ssrf_and_crlf_guards(const csilk_http_client_ops_t* ops)
{
    printf("Testing SSRF protection and CRLF header guards...\n");

    csilk_http_client_t* hc = ops->create(8, 5000);
    assert(hc != nullptr);
    csilk_http_client_resp_t resp = {0};

    const char* blocked_urls[] = {
        "http://127.0.0.1:80/admin",
        "http://169.254.169.254/latest/meta-data/",
        "http://localhost/internal",
        "http://10.0.0.1/secret",
    };
    for (size_t i = 0; i < sizeof(blocked_urls) / sizeof(blocked_urls[0]); i++) {
        csilk_http_client_req_t req = {
            .method = "GET",
            .url = blocked_urls[i],
            .timeout_ms = 500,
            .allow_private_ips = 0,
        };
        int rc = ops->request(hc, &req, &resp);
        assert(rc == -EACCES);
        ops->response_free(&resp);
    }

    csilk_http_client_header_t bad_hdrs[] = {
        {.key = "X-Test", .value = "good\r\nInjected: evil"},
    };
    csilk_http_client_req_t bad_req = {
        .method = "GET",
        .url = "http://127.0.0.1:9/ok",
        .headers = bad_hdrs,
        .header_count = 1,
        .allow_private_ips = 1,
    };
    assert(ops->request(hc, &bad_req, &resp) == -EINVAL);

    ops->destroy(hc);
}

static void
test_keepalive_reuse_and_chunked(const csilk_http_client_ops_t* ops)
{
    printf("Testing HTTP/1.1 Keep-Alive connection pool reuse and chunked decoding...\n");

    mock_keepalive_srv_t mock = {.listen_fd = CSILK_INVALID_SOCKET};
    mock.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(mock.listen_fd != CSILK_INVALID_SOCKET);
    (void)csilk_test_set_sock_reuseaddr(mock.listen_fd);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(bind(mock.listen_fd, (struct sockaddr*)&addr, sizeof(addr)) == 0);
    socklen_t alen = sizeof(addr);
    assert(getsockname(mock.listen_fd, (struct sockaddr*)&addr, &alen) == 0);
    mock.port = ntohs(addr.sin_port);
    assert(listen(mock.listen_fd, 4) == 0);

    csilk_thread_t tid;
    assert(csilk_thread_create(&tid, mock_keepalive_thread, &mock) == 0);

    csilk_http_client_t* hc = ops->create(8, 10000);
    assert(hc != nullptr);

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/item", mock.port);

    for (int i = 1; i <= 3; i++) {
        csilk_http_client_req_t req = {
            .method = "GET",
            .url = url,
            .timeout_ms = 2000,
            .allow_private_ips = 1,
        };
        csilk_http_client_resp_t resp = {0};
        assert(ops->request(hc, &req, &resp) == 0);
        assert(resp.status == 200);
        if (i == 2) {
            assert(resp.body_len == 11);
            assert(memcmp(resp.body, "hello-chunk", 11) == 0);
            assert(strcmp(find_hdr_val(&resp, "X-Req-Num"), "2") == 0);
        } else {
            assert(resp.body_len == 7);
            assert(memcmp(resp.body, "ok-body", 7) == 0);
        }
        ops->response_free(&resp);
    }

    assert(atomic_load(&mock.request_count) == 3);
    assert(atomic_load(&mock.accept_count) == 1);

    ops->destroy(hc);
    atomic_store(&mock.stop, 1);
    shutdown(mock.listen_fd, CSILK_SHUT_RDWR);
    csilk_close_socket(mock.listen_fd);
    csilk_thread_join(&tid);
}

typedef struct {
    csilk_socket_t listen_fd;
    int            port;
    _Atomic int    stop;
} mock_upstream_srv_t;

static void
mock_upstream_thread(void* arg)
{
    mock_upstream_srv_t* u = (mock_upstream_srv_t*)arg;
    while (!atomic_load_explicit(&u->stop, memory_order_acquire)) {
        struct sockaddr_in cli = {0};
        socklen_t          clen = sizeof(cli);
        csilk_socket_t     cfd = accept(u->listen_fd, (struct sockaddr*)&cli, &clen);
        if (cfd == CSILK_INVALID_SOCKET) {
#ifndef _WIN32
            if (errno == EINTR) {
                continue;
            }
#endif
            break;
        }
        char        req[4096];
        size_t      total = 0;
        const char* body_start = nullptr;
        size_t      content_len = 0;
        while (total + 1 < sizeof(req)) {
            ptrdiff_t n = csilk_test_recv(cfd, req + total, sizeof(req) - 1 - total, 0);
            if (n <= 0) {
                break;
            }
            total += (size_t)n;
            req[total] = '\0';
            if (!body_start) {
                body_start = strstr(req, "\r\n\r\n");
                if (body_start) {
                    const char* cl = _hc_test_find_ci(req, "Content-Length:");
                    if (cl && cl < body_start) {
                        content_len = (size_t)strtoul(cl + 15, nullptr, 10);
                    }
                }
            }
            if (body_start) {
                size_t have = total - (size_t)((body_start + 4) - req);
                if (have >= content_len) {
                    break;
                }
            }
        }
        if (total > 0) {
            int         has_req_line = strstr(req, "POST /proxy/echo?foo=bar HTTP/1.1") != nullptr;
            int         has_xff = strstr(req, "X-Forwarded-For: 127.0.0.1") != nullptr;
            int         has_custom = strstr(req, "X-Custom: abc") != nullptr;
            int         has_hop_ka = strstr(req, "\r\nKeep-Alive:") != nullptr;
            const char* body = body_start ? body_start + 4 : "";

            char payload[512];
            int  plen = snprintf(payload,
                                sizeof(payload),
                                "line=%d;xff=%d;custom=%d;hop=%d;body=%s",
                                has_req_line,
                                has_xff,
                                has_custom,
                                has_hop_ka,
                                body);
            char resp[1024];
            int  rlen = snprintf(resp,
                                sizeof(resp),
                                "HTTP/1.1 201 Created\r\n"
                                 "Content-Type: text/plain\r\n"
                                 "Content-Length: %d\r\n"
                                 "X-Upstream-Hdr: yes\r\n"
                                 "Keep-Alive: timeout=9\r\n"
                                 "Connection: close\r\n\r\n%s",
                                plen,
                                payload);
            (void)csilk_test_send(cfd, resp, (size_t)rlen, 0);
        }
        csilk_close_socket(cfd);
    }
}

static void
proxy_handler(csilk_ctx_t* c)
{
    (void)g_hc_ops->reverse_proxy(g_proxy_client, c, g_upstream_url, 2000, 1);
}

static void
proxy_dead_handler(csilk_ctx_t* c)
{
    /* Windows loopback TCP connect() to an unbound port retries SYN (~2s) before WSAECONNREFUSED. */
    (void)g_hc_ops->reverse_proxy(g_proxy_client, c, g_dead_url, 5000, 1);
}

static server_thread_arg_t* g_ready_px = nullptr;

static void
on_px_start(csilk_server_t* s)
{
    (void)s;
    if (g_ready_px) {
        atomic_store(&g_ready_px->ready, 1);
    }
}

static void
srv_thread_fn(void* arg)
{
    server_thread_arg_t* a = (server_thread_arg_t*)arg;
    csilk_server_run(a->srv, a->port);
}

static void
test_live_reverse_proxy(const csilk_http_client_ops_t* ops)
{
    printf("Testing live reverse_proxy() forwarding and 502 error handling...\n");

    mock_upstream_srv_t up = {.listen_fd = CSILK_INVALID_SOCKET};
    up.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(up.listen_fd != CSILK_INVALID_SOCKET);
    (void)csilk_test_set_sock_reuseaddr(up.listen_fd);
    struct sockaddr_in uaddr = {0};
    uaddr.sin_family = AF_INET;
    uaddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    uaddr.sin_port = 0;
    assert(bind(up.listen_fd, (struct sockaddr*)&uaddr, sizeof(uaddr)) == 0);
    socklen_t ulen = sizeof(uaddr);
    assert(getsockname(up.listen_fd, (struct sockaddr*)&uaddr, &ulen) == 0);
    up.port = ntohs(uaddr.sin_port);
    assert(listen(up.listen_fd, 4) == 0);

    csilk_thread_t t_up;
    assert(csilk_thread_create(&t_up, mock_upstream_thread, &up) == 0);

    int px_port = csilk_test_pick_localhost_port();
    int dead_port = csilk_test_pick_localhost_port();
    assert(up.port > 0 && px_port > 0 && dead_port > 0);
    assert(up.port != px_port && up.port != dead_port && px_port != dead_port);

    snprintf(g_upstream_url, sizeof(g_upstream_url), "http://127.0.0.1:%d", up.port);
    snprintf(g_dead_url, sizeof(g_dead_url), "http://127.0.0.1:%d", dead_port);

    csilk_router_t* px_r = csilk_router_new();
    csilk_handler_t px_h[] = {proxy_handler};
    csilk_handler_t px_dead_h[] = {proxy_dead_handler};
    csilk_router_add(px_r, "POST", "/proxy/echo", px_h, 1);
    csilk_router_add(px_r, "GET", "/dead", px_dead_h, 1);
    csilk_server_t*       px_s = csilk_server_new(px_r);
    csilk_server_config_t cfg = {0};
    assert(csilk_server_get_config(px_s, &cfg) == 0);
    cfg.worker_threads = 1;
    cfg.idle_timeout_ms = 200;
    csilk_server_set_config(px_s, &cfg);

    g_proxy_client = ops->create(8, 10000);
    assert(g_proxy_client != nullptr);

    server_thread_arg_t px_arg = {.srv = px_s, .port = px_port, .ready = 0};
    g_ready_px = &px_arg;
    csilk_server_add_hook(px_s, CSILK_HOOK_SERVER_START, on_px_start);

    csilk_thread_t t_px;
    assert(csilk_thread_create(&t_px, srv_thread_fn, &px_arg) == 0);
    for (int i = 0; i < 200 && !atomic_load(&px_arg.ready); i++) {
        csilk_sleep_ms(10);
    }
    assert(atomic_load(&px_arg.ready) == 1);

    csilk_http_client_t* cli = ops->create(4, 5000);
    char                 target[128];
    snprintf(target, sizeof(target), "http://127.0.0.1:%d/proxy/echo?foo=bar", px_port);
    csilk_http_client_header_t req_hdrs[] = {
        {.key = "X-Custom",   .value = "abc"       },
        {.key = "Keep-Alive", .value = "timeout=30"},
    };
    const char*             body = "{\"msg\":\"hi\"}";
    csilk_http_client_req_t req = {
        .method = "POST",
        .url = target,
        .headers = req_hdrs,
        .header_count = 2,
        .body = body,
        .body_len = strlen(body),
        .timeout_ms = 2000,
        .allow_private_ips = 1,
    };
    csilk_http_client_resp_t resp = {0};
    assert(ops->request(cli, &req, &resp) == 0);
    assert(resp.status == 201);
    assert(find_hdr_val(&resp, "X-Upstream-Hdr") != nullptr);
    assert(strcmp(find_hdr_val(&resp, "X-Upstream-Hdr"), "yes") == 0);
    assert(find_hdr_val(&resp, "Keep-Alive") == nullptr);
    assert(strstr(resp.body, "line=1;xff=1;custom=1;hop=0;") != nullptr);
    assert(strstr(resp.body, "body={\"msg\":\"hi\"}") != nullptr);
    ops->response_free(&resp);

    snprintf(target, sizeof(target), "http://127.0.0.1:%d/dead", px_port);
    csilk_http_client_req_t dead_req = {
        .method = "GET",
        .url = target,
        .timeout_ms = 6000,
        .allow_private_ips = 1,
    };
    assert(ops->request(cli, &dead_req, &resp) == 0);
    assert(resp.status == 502);
    ops->response_free(&resp);

    ops->destroy(cli);
    csilk_server_stop(px_s);
    csilk_thread_join(&t_px);
    ops->destroy(g_proxy_client);
    g_proxy_client = nullptr;
    atomic_store(&up.stop, 1);
    shutdown(up.listen_fd, CSILK_SHUT_RDWR);
    csilk_close_socket(up.listen_fd);
    csilk_thread_join(&t_up);
    csilk_server_free(px_s);
    csilk_router_free(px_r);
}

int
main(void)
{
    (void)csilk_winsock_init();
    g_hc_ops =
        (const csilk_http_client_ops_t*)csilk_plugin_get_capability(CSILK_CAP_HTTP_CLIENT_OPS);
    assert(g_hc_ops != nullptr);
    assert(g_hc_ops->create != nullptr);
    assert(g_hc_ops->destroy != nullptr);
    assert(g_hc_ops->request != nullptr);
    assert(g_hc_ops->response_free != nullptr);
    assert(g_hc_ops->reverse_proxy != nullptr);

    test_ssrf_and_crlf_guards(g_hc_ops);
    test_keepalive_reuse_and_chunked(g_hc_ops);
    test_live_reverse_proxy(g_hc_ops);

    printf("ALL test_http_client checks PASSED!\n");
    return 0;
}
