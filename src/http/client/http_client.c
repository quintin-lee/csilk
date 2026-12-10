/**
 * @file http_client.c
 * @brief Pooled SSRF-safe outbound HTTP/1.1 client and transparent reverse proxy SPI.
 *
 * Registers CSILK_CAP_HTTP_CLIENT_OPS. Performs SSRF DNS-pinning via
 * csilk_security_url_resolve_ssrf_safe(), parses chunked/Content-Length HTTP/1.1
 * responses via llhttp, and proxies requests while stripping hop-by-hop headers.
 *
 * @copyright MIT License
 */

#include "http/client/http_client_internal.h"

#include <ctype.h>
#include <errno.h>
#include <llhttp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/ctx/context.h"
#include "csilk/core/ctx/response.h"
#include "csilk/core/security.h"
#include "csilk/core/server/server.h"
#include "internal/ctx_internal.h"
#include "internal/srv_internal.h"

#define CSILK_HC_DEFAULT_TIMEOUT_MS 5000u
#define CSILK_HC_MAX_RESP_BODY (32u * 1024u * 1024u)
#define CSILK_HC_MAX_HEADERS 128u
#define CSILK_HC_RECV_BUF 16384u

typedef struct {
    int                         status;
    csilk_http_client_header_t* headers;
    size_t                      header_count;
    size_t                      header_cap;
    char*                       cur_key;
    size_t                      cur_key_len;
    char*                       cur_val;
    size_t                      cur_val_len;
    int                         in_value;
    char*                       body;
    size_t                      body_len;
    size_t                      body_cap;
    int                         complete;
    int                         keep_alive;
    int                         overflow;
    int                         is_head;
} hc_parse_ctx_t;

static csilk_once_t g_hc_spi_once = CSILK_ONCE_INIT;

static int  _hc_has_crlf(const char* s, size_t len);
static int  _hc_is_hop_by_hop(const char* name, size_t len);
static int  _hc_parse_url_parts(const char* url,
                                int*        is_https_out,
                                char*       host_out,
                                size_t      host_cap,
                                int*        port_out,
                                char*       target_out,
                                size_t      target_cap);
static int  _hc_flush_header_pair(hc_parse_ctx_t* pc);
static int  _hc_on_header_field(llhttp_t* p, const char* at, size_t len);
static int  _hc_on_header_value(llhttp_t* p, const char* at, size_t len);
static int  _hc_on_headers_complete(llhttp_t* p);
static int  _hc_on_body(llhttp_t* p, const char* at, size_t len);
static int  _hc_on_msg_complete(llhttp_t* p);
static void _hc_parse_ctx_free(hc_parse_ctx_t* pc);
static void _hc_response_free(csilk_http_client_resp_t* resp);
static int  _hc_request_once(csilk_http_client_t*           client,
                             const csilk_http_client_req_t* req,
                             int                            is_https,
                             const char*                    host,
                             int                            port,
                             const char*                    ip,
                             const uint8_t*                 hdr_buf,
                             size_t                         hdr_len,
                             uint64_t                       deadline_ms,
                             int                            allow_reuse,
                             csilk_http_client_resp_t*      resp_out,
                             int*                           reused_failed);
static int  _hc_request(csilk_http_client_t*           client,
                        const csilk_http_client_req_t* req,
                        csilk_http_client_resp_t*      resp_out);
static int  _hc_reverse_proxy(csilk_http_client_t* client,
                              csilk_ctx_t*         c,
                              const char*          upstream_base_url,
                              unsigned int         timeout_ms,
                              int                  allow_private_ips);
static void _hc_spi_register_once_cb(void);
static void _hc_ensure_spi_registered(void);

static const csilk_http_client_ops_t g_http_client_ops = {
    .create = _csilk_hc_create,
    .destroy = _csilk_hc_destroy,
    .request = _hc_request,
    .response_free = _hc_response_free,
    .reverse_proxy = _hc_reverse_proxy,
};

static int
_hc_has_crlf(const char* s, size_t len)
{
    if (!s) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\r' || s[i] == '\n' || s[i] == '\0') {
            return 1;
        }
    }
    return 0;
}

static int
_hc_is_hop_by_hop(const char* name, size_t len)
{
    if (!name || len == 0) {
        return 1;
    }
    static const char* const k_hop[] = {
        "connection",
        "keep-alive",
        "proxy-authenticate",
        "proxy-authorization",
        "te",
        "trailers",
        "transfer-encoding",
        "upgrade",
    };
    for (size_t i = 0; i < sizeof(k_hop) / sizeof(k_hop[0]); i++) {
        if (strlen(k_hop[i]) == len && strncasecmp(name, k_hop[i], len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int
_hc_parse_url_parts(const char* url,
                    int*        is_https_out,
                    char*       host_out,
                    size_t      host_cap,
                    int*        port_out,
                    char*       target_out,
                    size_t      target_cap)
{
    if (!url || !is_https_out || !host_out || !port_out || !target_out) {
        return -EINVAL;
    }
    const char* p = NULL;
    int         is_https = 0;
    if (strncasecmp(url, "http://", 7) == 0) {
        p = url + 7;
    } else if (strncasecmp(url, "https://", 8) == 0) {
        p = url + 8;
        is_https = 1;
    } else {
        return -EINVAL;
    }
    if (_hc_has_crlf(url, strlen(url))) {
        return -EINVAL;
    }

    const char* slash = strchr(p, '/');
    const char* qmark = strchr(p, '?');
    const char* auth_end = p + strlen(p);
    if (slash && slash < auth_end) {
        auth_end = slash;
    }
    if (qmark && qmark < auth_end) {
        auth_end = qmark;
    }
    const char* at_sign = strchr(p, '@');
    if (auth_end == p || (at_sign && at_sign < auth_end)) {
        return -EINVAL;
    }

    size_t      auth_len = (size_t)(auth_end - p);
    const char* colon = NULL;
    size_t      host_len = auth_len;
    int         port = is_https ? 443 : 80;

    if (p[0] == '[') {
        const char* rbr = memchr(p, ']', auth_len);
        if (!rbr || rbr == p + 1) {
            return -EINVAL;
        }
        host_len = (size_t)(rbr - (p + 1));
        if (rbr + 1 < auth_end && rbr[1] == ':') {
            colon = rbr + 1;
        }
        if (host_len >= host_cap) {
            return -ENAMETOOLONG;
        }
        memcpy(host_out, p + 1, host_len);
        host_out[host_len] = '\0';
    } else {
        for (const char* q = auth_end; q > p; q--) {
            if (q[-1] == ':') {
                colon = q - 1;
                break;
            }
        }
        if (colon) {
            host_len = (size_t)(colon - p);
        }
        if (host_len == 0 || host_len >= host_cap) {
            return -EINVAL;
        }
        memcpy(host_out, p, host_len);
        host_out[host_len] = '\0';
    }

    if (colon) {
        const char* ps = colon + 1;
        if (ps >= auth_end) {
            return -EINVAL;
        }
        long pv = 0;
        for (const char* q = ps; q < auth_end; q++) {
            if (!isdigit((unsigned char)*q)) {
                return -EINVAL;
            }
            pv = pv * 10 + (*q - '0');
            if (pv > 65535) {
                return -EINVAL;
            }
        }
        if (pv <= 0) {
            return -EINVAL;
        }
        port = (int)pv;
    }

    const char* frag = strchr(auth_end, '#');
    size_t      tlen = frag ? (size_t)(frag - auth_end) : strlen(auth_end);
    if (tlen == 0) {
        snprintf(target_out, target_cap, "/");
    } else if (auth_end[0] == '?') {
        if (tlen + 2 > target_cap) {
            return -ENAMETOOLONG;
        }
        target_out[0] = '/';
        memcpy(target_out + 1, auth_end, tlen);
        target_out[tlen + 1] = '\0';
    } else {
        if (tlen + 1 > target_cap) {
            return -ENAMETOOLONG;
        }
        memcpy(target_out, auth_end, tlen);
        target_out[tlen] = '\0';
    }

    *is_https_out = is_https;
    *port_out = port;
    return 0;
}

static int
_hc_flush_header_pair(hc_parse_ctx_t* pc)
{
    if (!pc->cur_key) {
        return 0;
    }
    if (pc->header_count >= CSILK_HC_MAX_HEADERS) {
        free(pc->cur_key);
        free(pc->cur_val);
        pc->cur_key = NULL;
        pc->cur_key_len = 0;
        pc->cur_val = NULL;
        pc->cur_val_len = 0;
        pc->in_value = 0;
        return -1;
    }
    if (pc->header_count == pc->header_cap) {
        size_t                      ncap = pc->header_cap ? pc->header_cap * 2 : 16;
        csilk_http_client_header_t* nh =
            realloc(pc->headers, ncap * sizeof(csilk_http_client_header_t));
        if (!nh) {
            return -1;
        }
        pc->headers = nh;
        pc->header_cap = ncap;
    }
    char* v = pc->cur_val ? pc->cur_val : strdup("");
    if (!v) {
        return -1;
    }
    pc->headers[pc->header_count].key = pc->cur_key;
    pc->headers[pc->header_count].value = v;
    pc->header_count++;
    pc->cur_key = NULL;
    pc->cur_key_len = 0;
    pc->cur_val = NULL;
    pc->cur_val_len = 0;
    pc->in_value = 0;
    return 0;
}

static int
_hc_on_header_field(llhttp_t* p, const char* at, size_t len)
{
    hc_parse_ctx_t* pc = (hc_parse_ctx_t*)p->data;
    if (pc->in_value && _hc_flush_header_pair(pc) != 0) {
        return HPE_USER;
    }
    if (pc->cur_key) {
        char* nk = realloc(pc->cur_key, pc->cur_key_len + len + 1);
        if (!nk) {
            return HPE_USER;
        }
        memcpy(nk + pc->cur_key_len, at, len);
        pc->cur_key_len += len;
        nk[pc->cur_key_len] = '\0';
        pc->cur_key = nk;
    } else {
        pc->cur_key = malloc(len + 1);
        if (!pc->cur_key) {
            return HPE_USER;
        }
        memcpy(pc->cur_key, at, len);
        pc->cur_key_len = len;
        pc->cur_key[len] = '\0';
    }
    return 0;
}

static int
_hc_on_header_value(llhttp_t* p, const char* at, size_t len)
{
    hc_parse_ctx_t* pc = (hc_parse_ctx_t*)p->data;
    pc->in_value = 1;
    if (!pc->cur_val) {
        pc->cur_val = malloc(len + 1);
        if (!pc->cur_val) {
            return HPE_USER;
        }
        memcpy(pc->cur_val, at, len);
        pc->cur_val_len = len;
        pc->cur_val[len] = '\0';
    } else {
        char* nv = realloc(pc->cur_val, pc->cur_val_len + len + 1);
        if (!nv) {
            return HPE_USER;
        }
        memcpy(nv + pc->cur_val_len, at, len);
        pc->cur_val_len += len;
        nv[pc->cur_val_len] = '\0';
        pc->cur_val = nv;
    }
    return 0;
}

static int
_hc_on_headers_complete(llhttp_t* p)
{
    hc_parse_ctx_t* pc = (hc_parse_ctx_t*)p->data;
    if (_hc_flush_header_pair(pc) != 0) {
        return HPE_USER;
    }
    pc->status = (int)p->status_code;
    return pc->is_head ? 1 : 0;
}

static int
_hc_on_body(llhttp_t* p, const char* at, size_t len)
{
    hc_parse_ctx_t* pc = (hc_parse_ctx_t*)p->data;
    if (pc->body_len + len > CSILK_HC_MAX_RESP_BODY) {
        pc->overflow = 1;
        return HPE_USER;
    }
    if (pc->body_len + len + 1 > pc->body_cap) {
        size_t ncap = pc->body_cap ? pc->body_cap * 2 : 4096;
        while (ncap < pc->body_len + len + 1) {
            ncap *= 2;
        }
        char* nb = realloc(pc->body, ncap);
        if (!nb) {
            return HPE_USER;
        }
        pc->body = nb;
        pc->body_cap = ncap;
    }
    memcpy(pc->body + pc->body_len, at, len);
    pc->body_len += len;
    pc->body[pc->body_len] = '\0';
    return 0;
}

static int
_hc_on_msg_complete(llhttp_t* p)
{
    hc_parse_ctx_t* pc = (hc_parse_ctx_t*)p->data;
    pc->complete = 1;
    pc->keep_alive = llhttp_should_keep_alive(p) != 0;
    return HPE_PAUSED;
}

static void
_hc_parse_ctx_free(hc_parse_ctx_t* pc)
{
    free(pc->cur_key);
    free(pc->cur_val);
    for (size_t i = 0; i < pc->header_count; i++) {
        free((void*)pc->headers[i].key);
        free((void*)pc->headers[i].value);
    }
    free(pc->headers);
    free(pc->body);
    memset(pc, 0, sizeof(*pc));
}

static void
_hc_response_free(csilk_http_client_resp_t* resp)
{
    if (!resp) {
        return;
    }
    for (size_t i = 0; i < resp->header_count; i++) {
        free((void*)resp->headers[i].key);
        free((void*)resp->headers[i].value);
    }
    free(resp->headers);
    free(resp->body);
    memset(resp, 0, sizeof(*resp));
}

static int
_hc_request_once(csilk_http_client_t*           client,
                 const csilk_http_client_req_t* req,
                 int                            is_https,
                 const char*                    host,
                 int                            port,
                 const char*                    ip,
                 const uint8_t*                 hdr_buf,
                 size_t                         hdr_len,
                 uint64_t                       deadline_ms,
                 int                            allow_reuse,
                 csilk_http_client_resp_t*      resp_out,
                 int*                           reused_failed)
{
    hc_conn_t conn = {.is_https = is_https, .port = port, .fd = CSILK_INVALID_SOCKET};
    int       reused = 0;

    if (allow_reuse && _csilk_hc_pool_take(client, is_https, host, port, &conn)) {
        reused = 1;
    } else {
        snprintf(conn.host, sizeof(conn.host), "%s", host);
        int rc = _csilk_hc_connect_ip(ip, port, deadline_ms, &conn);
        if (rc < 0) {
            return rc;
        }
        if (is_https) {
            rc = _csilk_hc_ssl_wrap(
                &conn, host, req->tls_verify_peer, req->tls_ca_file, deadline_ms);
            if (rc < 0) {
                _csilk_hc_conn_close(&conn);
                return rc;
            }
        }
    }

    int rc = _csilk_hc_send_all(&conn, hdr_buf, hdr_len, deadline_ms);
    if (rc == 0 && req->body && req->body_len > 0) {
        rc = _csilk_hc_send_all(&conn, (const uint8_t*)req->body, req->body_len, deadline_ms);
    }
    if (rc < 0) {
        _csilk_hc_conn_close(&conn);
        if (reused && rc != -ETIMEDOUT) {
            *reused_failed = 1;
        }
        return rc;
    }

    llhttp_settings_t settings;
    llhttp_settings_init(&settings);
    settings.on_header_field = _hc_on_header_field;
    settings.on_header_value = _hc_on_header_value;
    settings.on_headers_complete = _hc_on_headers_complete;
    settings.on_body = _hc_on_body;
    settings.on_message_complete = _hc_on_msg_complete;

    hc_parse_ctx_t pc = {0};
    pc.is_head = (strcasecmp(req->method, "HEAD") == 0);

    llhttp_t parser;
    llhttp_init(&parser, HTTP_RESPONSE, &settings);
    parser.data = &pc;

    char buf[CSILK_HC_RECV_BUF];
    int  keep_alive = 1;
    int  first_read = 1;

    while (!pc.complete) {
        int n = _csilk_hc_read_some(&conn, buf, sizeof(buf), deadline_ms);
        if (n < 0) {
            _csilk_hc_conn_close(&conn);
            _hc_parse_ctx_free(&pc);
            if (reused && first_read && n != -ETIMEDOUT) {
                *reused_failed = 1;
            }
            return n;
        }
        if (n == 0) {
            if (reused && first_read) {
                _csilk_hc_conn_close(&conn);
                _hc_parse_ctx_free(&pc);
                *reused_failed = 1;
                return -ECONNRESET;
            }
            llhttp_errno_t fin = llhttp_finish(&parser);
            if (fin == HPE_OK && pc.complete) {
                keep_alive = 0;
                break;
            }
            _csilk_hc_conn_close(&conn);
            _hc_parse_ctx_free(&pc);
            return -ECONNRESET;
        }
        first_read = 0;

        llhttp_errno_t err = llhttp_execute(&parser, buf, (size_t)n);
        if (err != HPE_OK && err != HPE_PAUSED) {
            int out_rc = pc.overflow ? -EFBIG : -EPROTO;
            _csilk_hc_conn_close(&conn);
            _hc_parse_ctx_free(&pc);
            return out_rc;
        }
        if (pc.complete) {
            keep_alive = pc.keep_alive;
            break;
        }
    }

    if (keep_alive && client && client->max_idle > 0) {
        _csilk_hc_pool_put(client, &conn);
    } else {
        _csilk_hc_conn_close(&conn);
    }

    resp_out->status = pc.status;
    resp_out->headers = pc.headers;
    resp_out->header_count = pc.header_count;
    resp_out->body = pc.body;
    resp_out->body_len = pc.body_len;
    free(pc.cur_key);
    free(pc.cur_val);
    return 0;
}

static int
_hc_request(csilk_http_client_t*           client,
            const csilk_http_client_req_t* req,
            csilk_http_client_resp_t*      resp_out)
{
    if (!req || !req->method || !req->url || !resp_out) {
        return -EINVAL;
    }
    (void)csilk_winsock_init();
    memset(resp_out, 0, sizeof(*resp_out));
    if (_hc_has_crlf(req->method, strlen(req->method))) {
        return -EINVAL;
    }

    int  is_https = 0;
    char host[256] = {0};
    int  port = 0;
    char target[4096] = {0};
    int  rc =
        _hc_parse_url_parts(req->url, &is_https, host, sizeof(host), &port, target, sizeof(target));
    if (rc < 0) {
        return rc;
    }

    char pinned_host[256] = {0};
    char ip[64] = {0};
    int  ssrf_port = 0;
    if (!csilk_security_url_resolve_ssrf_safe(req->url,
                                              req->allow_private_ips != 0,
                                              pinned_host,
                                              sizeof(pinned_host),
                                              ip,
                                              sizeof(ip),
                                              &ssrf_port)) {
        return -EACCES;
    }
    (void)pinned_host;
    if (ssrf_port > 0) {
        port = ssrf_port;
    }

    int    has_host = 0;
    int    has_conn = 0;
    size_t hdr_cap = 512 + strlen(target);
    for (size_t i = 0; i < req->header_count; i++) {
        const char* k = req->headers[i].key;
        const char* v = req->headers[i].value ? req->headers[i].value : "";
        if (!k || _hc_has_crlf(k, strlen(k)) || _hc_has_crlf(v, strlen(v))) {
            return -EINVAL;
        }
        if (strcasecmp(k, "Host") == 0) {
            has_host = 1;
        } else if (strcasecmp(k, "Connection") == 0) {
            has_conn = 1;
        }
        hdr_cap += strlen(k) + strlen(v) + 6;
    }

    char* hdr_buf = malloc(hdr_cap);
    if (!hdr_buf) {
        return -ENOMEM;
    }
    size_t off = (size_t)snprintf(hdr_buf, hdr_cap, "%s %s HTTP/1.1\r\n", req->method, target);
    if (!has_host) {
        int def_port = is_https ? 443 : 80;
        if (port != def_port) {
            off += (size_t)snprintf(hdr_buf + off, hdr_cap - off, "Host: %s:%d\r\n", host, port);
        } else {
            off += (size_t)snprintf(hdr_buf + off, hdr_cap - off, "Host: %s\r\n", host);
        }
    }
    if (!has_conn) {
        off += (size_t)snprintf(hdr_buf + off,
                                hdr_cap - off,
                                "Connection: %s\r\n",
                                (client && client->max_idle > 0) ? "keep-alive" : "close");
    }
    if (req->body_len > 0 || strcasecmp(req->method, "POST") == 0 ||
        strcasecmp(req->method, "PUT") == 0 || strcasecmp(req->method, "PATCH") == 0) {
        off += (size_t)snprintf(
            hdr_buf + off, hdr_cap - off, "Content-Length: %zu\r\n", req->body_len);
    }
    for (size_t i = 0; i < req->header_count; i++) {
        if (strcasecmp(req->headers[i].key, "Content-Length") == 0) {
            continue;
        }
        off += (size_t)snprintf(hdr_buf + off,
                                hdr_cap - off,
                                "%s: %s\r\n",
                                req->headers[i].key,
                                req->headers[i].value ? req->headers[i].value : "");
    }
    memcpy(hdr_buf + off, "\r\n", 2);
    off += 2;

    unsigned int tmo = req->timeout_ms ? req->timeout_ms : CSILK_HC_DEFAULT_TIMEOUT_MS;
    uint64_t     deadline = _csilk_hc_now_ms() + tmo;

    int reused_failed = 0;
    rc = _hc_request_once(client,
                          req,
                          is_https,
                          host,
                          port,
                          ip,
                          (const uint8_t*)hdr_buf,
                          off,
                          deadline,
                          1,
                          resp_out,
                          &reused_failed);
    if (rc < 0 && reused_failed) {
        rc = _hc_request_once(client,
                              req,
                              is_https,
                              host,
                              port,
                              ip,
                              (const uint8_t*)hdr_buf,
                              off,
                              deadline,
                              0,
                              resp_out,
                              &reused_failed);
    }

    free(hdr_buf);
    return rc;
}

static int
_hc_reverse_proxy(csilk_http_client_t* client,
                  csilk_ctx_t*         c,
                  const char*          upstream_base_url,
                  unsigned int         timeout_ms,
                  int                  allow_private_ips)
{
    if (!c || !upstream_base_url || upstream_base_url[0] == '\0') {
        return -EINVAL;
    }

    const char* method = csilk_ctx_get_method(c);
    const char* path = csilk_ctx_get_path(c);
    method = method ? method : "GET";
    path = path ? path : "/";

    size_t base_len = strlen(upstream_base_url);
    while (base_len > 0 && upstream_base_url[base_len - 1] == '/') {
        base_len--;
    }

    size_t q_cap = 256;
    char*  q_buf = malloc(q_cap);
    size_t q_len = 0;
    if (q_buf) {
        q_buf[0] = '\0';
        for (int b = 0; b < CSILK_KV_BUCKETS; b++) {
            for (csilk_header_t* kv = c->request.query_params.buckets[b]; kv; kv = kv->next) {
                size_t kl = kv->key ? strlen(kv->key) : 0;
                size_t vl = kv->value ? strlen(kv->value) : 0;
                if (q_len + kl + vl + 4 > q_cap) {
                    size_t nc = (q_cap + kl + vl + 16) * 2;
                    char*  nq = realloc(q_buf, nc);
                    if (!nq) {
                        break;
                    }
                    q_buf = nq;
                    q_cap = nc;
                }
                q_buf[q_len] = (q_len == 0) ? '?' : '&';
                q_len++;
                memcpy(q_buf + q_len, kv->key ? kv->key : "", kl);
                q_len += kl;
                q_buf[q_len++] = '=';
                memcpy(q_buf + q_len, kv->value ? kv->value : "", vl);
                q_len += vl;
                q_buf[q_len] = '\0';
            }
        }
    }

    size_t url_cap = base_len + strlen(path) + q_len + 4;
    char*  full_url = malloc(url_cap);
    if (!full_url) {
        free(q_buf);
        return -ENOMEM;
    }
    snprintf(full_url,
             url_cap,
             "%.*s%s%s%s",
             (int)base_len,
             upstream_base_url,
             (path[0] == '/') ? "" : "/",
             path,
             q_buf ? q_buf : "");
    free(q_buf);

    size_t                      hcap = 32;
    csilk_http_client_header_t* hdrs = calloc(hcap, sizeof(*hdrs));
    size_t                      hcnt = 0;
    if (!hdrs) {
        free(full_url);
        return -ENOMEM;
    }

    for (int b = 0; b < CSILK_HEADER_BUCKETS; b++) {
        for (csilk_header_t* h = c->request.headers.buckets[b]; h; h = h->next) {
            if (!h->key || _hc_is_hop_by_hop(h->key, strlen(h->key)) ||
                strcasecmp(h->key, "host") == 0 || strcasecmp(h->key, "content-length") == 0 ||
                strcasecmp(h->key, "x-forwarded-for") == 0 ||
                strcasecmp(h->key, "x-forwarded-host") == 0 ||
                strcasecmp(h->key, "x-forwarded-proto") == 0) {
                continue;
            }
            if (hcnt + 4 >= hcap) {
                size_t                      nc = hcap * 2;
                csilk_http_client_header_t* nh = realloc(hdrs, nc * sizeof(*hdrs));
                if (!nh) {
                    break;
                }
                hdrs = nh;
                hcap = nc;
            }
            hdrs[hcnt].key = h->key;
            hdrs[hcnt].value = h->value ? h->value : "";
            hcnt++;
        }
    }

    const char* client_ip = csilk_ctx_get_client_ip(c);
    const char* prev_xff = csilk_ctx_get_header(c, "X-Forwarded-For");
    char        xff_buf[256] = {0};
    if (prev_xff && prev_xff[0] && client_ip && client_ip[0]) {
        snprintf(xff_buf, sizeof(xff_buf), "%s, %s", prev_xff, client_ip);
    } else if (client_ip && client_ip[0]) {
        snprintf(xff_buf, sizeof(xff_buf), "%s", client_ip);
    } else if (prev_xff) {
        snprintf(xff_buf, sizeof(xff_buf), "%s", prev_xff);
    }
    if (xff_buf[0]) {
        hdrs[hcnt].key = "X-Forwarded-For";
        hdrs[hcnt].value = xff_buf;
        hcnt++;
    }

    const char* orig_host = csilk_ctx_get_header(c, "Host");
    if (orig_host && orig_host[0]) {
        hdrs[hcnt].key = "X-Forwarded-Host";
        hdrs[hcnt].value = orig_host;
        hcnt++;
    }

    csilk_server_t* srv = csilk_ctx_get_server(c);
    const char*     proto = (srv && srv->config.enable_tls) ? "https" : "http";
    hdrs[hcnt].key = "X-Forwarded-Proto";
    hdrs[hcnt].value = proto;
    hcnt++;

    size_t                  body_len = 0;
    const char*             body = csilk_ctx_get_body(c, &body_len);
    csilk_http_client_req_t req = {
        .method = method,
        .url = full_url,
        .headers = hdrs,
        .header_count = hcnt,
        .body = body,
        .body_len = body_len,
        .timeout_ms = timeout_ms,
        .allow_private_ips = allow_private_ips,
    };
    csilk_http_client_resp_t resp = {0};
    int                      rc = _hc_request(client, &req, &resp);
    free(hdrs);
    free(full_url);

    if (rc < 0) {
        if (rc == -ETIMEDOUT) {
            csilk_string(c, CSILK_STATUS_GATEWAY_TIMEOUT, "Gateway Timeout");
        } else {
            csilk_string(c, CSILK_STATUS_BAD_GATEWAY, "Bad Gateway");
        }
        return rc;
    }

    csilk_ctx_set_status(c, resp.status > 0 ? resp.status : CSILK_STATUS_OK);
    for (size_t i = 0; i < resp.header_count; i++) {
        const char* hk = resp.headers[i].key;
        if (!hk || _hc_is_hop_by_hop(hk, strlen(hk)) || strcasecmp(hk, "content-length") == 0) {
            continue;
        }
        csilk_add_header(c, hk, resp.headers[i].value ? resp.headers[i].value : "");
    }
    if (resp.body && resp.body_len > 0) {
        char* out_body = malloc(resp.body_len);
        if (out_body) {
            memcpy(out_body, resp.body, resp.body_len);
            csilk_ctx_set_response_body_ex(c, out_body, resp.body_len, CSILK_OWN_HEAP);
        }
    } else {
        csilk_ctx_set_response_body_ex(c, "", 0, CSILK_OWN_BORROWED);
    }

    _hc_response_free(&resp);
    return 0;
}

static void
_hc_spi_register_once_cb(void)
{
    (void)csilk_plugin_register_capability(CSILK_CAP_HTTP_CLIENT_OPS, &g_http_client_ops);
}

static void
_hc_ensure_spi_registered(void)
{
    csilk_once(&g_hc_spi_once, _hc_spi_register_once_cb);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor(150))) static void
_csilk_http_client_spi_ctor(void)
{
    _hc_ensure_spi_registered();
}
#endif

CSILK_INTERNAL void
_csilk_http_client_spi_register(void)
{
    _hc_ensure_spi_registered();
}
