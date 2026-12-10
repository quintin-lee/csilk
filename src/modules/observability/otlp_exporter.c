/**
 * @file otlp_exporter.c
 * @brief OpenTelemetry (OTLP) Tracing Span exporter implementation.
 *
 * Provides batching, thread-safe queuing, and formatting of OpenTelemetry spans.
 * The background flush path serializes spans into standard OTLP/JSON
 * (`resourceSpans` / `scopeSpans` schema); the `csilk_otlp_exporter_export_grpc`
 * entry point encodes a genuine protobuf `ExportTraceServiceRequest`
 * (ResourceSpans -> ScopeSpans -> Span) wrapped in a gRPC frame. Both are
 * consumable by OpenTelemetry Collectors, Jaeger, or Zipkin.
 */

#include "csilk/core/platform.h"
#include "csilk/csilk.h"
#include "csilk/core/middleware.h"
#include "csilk/core/sync.h"

#include <openssl/ssl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#endif
#include "otlp_internal.h"

/**
 * @brief Internal OTLP Exporter state structure.
 */
struct csilk_otlp_exporter_s {
    char               endpoint_url[256]; /**< Exporter HTTP/gRPC endpoint URL */
    int                batch_size;        /**< Maximum spans buffer capacity */
    csilk_otlp_span_t* spans;             /**< Array of buffered spans */
    int                count;             /**< Current buffered span count */
    csilk_mutex_t      mutex;             /**< Mutex protecting span buffer */
    csilk_cond_t       cond;              /**< Condition variable for worker wakeups */
    csilk_thread_t     worker;            /**< Background worker thread handle */
    atomic_bool        running;           /**< Worker active flag */
    bool               thread_started;    /**< True if worker thread was spawned */
    int                interval_ms;       /**< Flush interval in milliseconds */
    void (*flush_cb)(const char* json, void* user_data); /**< Optional flush callback */
    void* user_data;                                     /**< User context for flush callback */
};

/**
 * @brief Create a new OpenTelemetry Span Exporter instance.
 *
 * @param endpoint_url OTLP Collector endpoint URL (e.g. "http://localhost:4318/v1/traces").
 * @param batch_size Maximum buffer size for span batching before flushing.
 * @return Exporter handle, or NULL on memory allocation failure.
 */
csilk_otlp_exporter_t*
csilk_otlp_exporter_new(const char* endpoint_url, int batch_size)
{
    csilk_otlp_exporter_t* exp = malloc(sizeof(csilk_otlp_exporter_t));
    if (!exp) {
        return NULL;
    }
    snprintf(exp->endpoint_url,
             sizeof(exp->endpoint_url),
             "%s",
             endpoint_url ? endpoint_url : "http://localhost:4318/v1/traces");
    exp->batch_size = batch_size > 0 ? batch_size : 100;
    exp->spans = calloc((size_t)exp->batch_size, sizeof(csilk_otlp_span_t));
    exp->count = 0;
    csilk_mutex_init(&exp->mutex);
    csilk_cond_init(&exp->cond);
    atomic_init(&exp->running, false);
    exp->thread_started = false;
    exp->interval_ms = 1000;
    exp->flush_cb = NULL;
    exp->user_data = NULL;
    return exp;
}

/**
 * @brief Record a finished span into the exporter's queue.
 *
 * @param exp Exporter instance.
 * @param span Pointer to completed span record to copy into buffer.
 */
void
csilk_otlp_exporter_record_span(csilk_otlp_exporter_t* exp, const csilk_otlp_span_t* span)
{
    if (!exp || !span) {
        return;
    }
    csilk_mutex_lock(&exp->mutex);
    if (exp->count < exp->batch_size) {
        exp->spans[exp->count] = *span;
        exp->count++;
        if (exp->count >= exp->batch_size) {
            csilk_cond_signal(&exp->cond);
        }
    }
    csilk_mutex_unlock(&exp->mutex);
}

/**
 * @brief Serialize buffered spans into OpenTelemetry OTLP/JSON payload (`resourceSpans`).
 *
 * Flushes the current queue upon successful formatting.
 *
 * @param exp Exporter instance.
 * @param[out] out_buf Destination character buffer.
 * @param buf_size Capacity of @p out_buf.
 * @return Number of exported spans, or -1 on error.
 */
CSILK_INTERNAL int
_csilk_otlp_exporter_export_json(csilk_otlp_exporter_t* exp, char* out_buf, size_t buf_size)
{
    if (!exp || !out_buf || buf_size == 0) {
        return -1;
    }
    csilk_mutex_lock(&exp->mutex);
    int exported_count = exp->count;

    /* Build OTLP JSON hierarchy bottom-up: spans -> scope_span -> scope_spans -> res_span -> resource_spans -> root */
    csilk_json_t* spans_arr = csilk_json_array();
    for (int i = 0; i < exp->count; i++) {
        csilk_json_t* s = csilk_json_object();
        csilk_json_add_string(s, "traceId", exp->spans[i].trace_id);
        csilk_json_add_string(s, "spanId", exp->spans[i].span_id);
        if (exp->spans[i].parent_span_id[0] != '\0') {
            csilk_json_add_string(s, "parentSpanId", exp->spans[i].parent_span_id);
        }
        csilk_json_add_string(s, "name", exp->spans[i].name);
        csilk_json_add_number(s, "startTimeUnixNano", (double)exp->spans[i].start_time_ns);
        csilk_json_add_number(s, "endTimeUnixNano", (double)exp->spans[i].end_time_ns);
        csilk_json_add_number(s, "statusCode", exp->spans[i].status_code);
        csilk_json_array_append(spans_arr, s);
    }

    csilk_json_t* scope_obj = csilk_json_object();
    csilk_json_add_string(scope_obj, "name", "csilk");
    csilk_json_add_string(scope_obj, "version", CSILK_VERSION);

    csilk_json_t* scope_span = csilk_json_object();
    csilk_json_add_object(scope_span, "scope", scope_obj);
    csilk_json_add_object(scope_span, "spans", spans_arr);

    csilk_json_t* scope_spans = csilk_json_array();
    csilk_json_array_append(scope_spans, scope_span);

    csilk_json_t* svc_val = csilk_json_object();
    csilk_json_add_string(svc_val, "stringValue", "csilk");
    csilk_json_t* svc_attr = csilk_json_object();
    csilk_json_add_string(svc_attr, "key", "service.name");
    csilk_json_add_object(svc_attr, "value", svc_val);
    csilk_json_t* res_attrs = csilk_json_array();
    csilk_json_array_append(res_attrs, svc_attr);
    csilk_json_t* res_obj = csilk_json_object();
    csilk_json_add_object(res_obj, "attributes", res_attrs);

    csilk_json_t* res_span = csilk_json_object();
    csilk_json_add_object(res_span, "resource", res_obj);
    csilk_json_add_object(res_span, "scopeSpans", scope_spans);

    csilk_json_t* resource_spans = csilk_json_array();
    csilk_json_array_append(resource_spans, res_span);

    csilk_json_t* root = csilk_json_object();
    csilk_json_add_object(root, "resourceSpans", resource_spans);

    char* json_str = csilk_json_serialize(root, NULL);
    if (json_str) {
        snprintf(out_buf, buf_size, "%s", json_str);
        free(json_str);
    }
    csilk_json_free(root);

    /* Reset buffer count after flush */
    exp->count = 0;
    csilk_mutex_unlock(&exp->mutex);
    return exported_count;
}

/* --- Minimal protobuf wire encoding for OTLP/gRPC --- */

static size_t
pb_put_varint(uint8_t* out, uint64_t value)
{
    size_t n = 0;
    do {
        uint8_t byte = (uint8_t)(value & 0x7F);
        value >>= 7;
        if (value) {
            byte |= 0x80;
        }
        out[n++] = byte;
    } while (value);
    return n;
}

static size_t
pb_put_tag(uint8_t* out, uint32_t field, uint32_t wire_type)
{
    return pb_put_varint(out, ((uint64_t)field << 3) | wire_type);
}

static size_t
pb_put_bytes(uint8_t* out, uint32_t field, const void* data, size_t len)
{
    size_t pos = pb_put_tag(out, field, 2);
    pos += pb_put_varint(out + pos, (uint64_t)len);
    if (len > 0) {
        memcpy(out + pos, data, len);
    }
    return pos + len;
}

static size_t
pb_put_varint_field(uint8_t* out, uint32_t field, uint64_t value)
{
    size_t pos = pb_put_tag(out, field, 0);
    pos += pb_put_varint(out + pos, value);
    return pos;
}

static size_t
pb_put_fixed64(uint8_t* out, uint32_t field, uint64_t value)
{
    size_t pos = pb_put_tag(out, field, 1);
    for (int i = 0; i < 8; i++) {
        out[pos++] = (uint8_t)((value >> (8 * i)) & 0xFF);
    }
    return pos;
}

static int
hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/** Decode exactly @p n bytes from a 2n-character hex string. */
static int
hex_to_bytes(const char* hex, uint8_t* out, size_t n)
{
    if (!hex) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        int hi = hex_val(hex[2 * i]);
        int lo = hex_val(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return 0;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return hex[2 * n] == '\0';
}

/** Map an HTTP/explicit status to the OTLP span StatusCode enum. */
static uint64_t
span_status_code(int status)
{
    if (status <= 0) {
        return 0;                /* UNSET */
    }
    if (status <= 2) {
        return (uint64_t)status; /* explicit OTel code 1=OK, 2=ERROR */
    }
    return status >= 400 ? 2 : 1;
}

/**
 * @brief Encode one Span message (otlp.proto trace/v1 Span).
 *
 * Field numbers: trace_id=1, span_id=2, parent_span_id=4, name=5,
 * start=7, end=8, status=15 (nested Status.code = field 1; omitted when UNSET).
 */
static size_t
encode_span(const csilk_otlp_span_t* span, uint8_t* out)
{
    size_t  pos = 0;
    uint8_t id[16];

    if (hex_to_bytes(span->trace_id, id, 16)) {
        pos += pb_put_bytes(out + pos, 1, id, 16);
    }
    if (hex_to_bytes(span->span_id, id, 8)) {
        pos += pb_put_bytes(out + pos, 2, id, 8);
    }
    if (span->parent_span_id[0] != '\0' && hex_to_bytes(span->parent_span_id, id, 8)) {
        pos += pb_put_bytes(out + pos, 4, id, 8);
    }

    const char* nul = memchr(span->name, '\0', sizeof(span->name));
    size_t      name_len = nul ? (size_t)(nul - span->name) : sizeof(span->name);
    pos += pb_put_bytes(out + pos, 5, span->name, name_len);

    pos += pb_put_fixed64(out + pos, 7, span->start_time_ns);
    pos += pb_put_fixed64(out + pos, 8, span->end_time_ns);

    uint64_t code = span_status_code(span->status_code);
    if (code != 0) {
        uint8_t status_msg[8];
        size_t  status_len = pb_put_varint_field(status_msg, 1, code);
        pos += pb_put_bytes(out + pos, 15, status_msg, status_len);
    }

    return pos;
}

/**
 * @brief Serialize buffered spans as an OTLP ExportTraceServiceRequest.
 *
 * Layout: request.resource_spans(1) -> ScopeSpans.spans(2),
 * ScopeSpans.scope(1) = InstrumentationScope{name, version}.
 *
 * @return Protobuf payload length, or -1 on error/empty batch.
 */
static int
otlp_encode_protobuf(csilk_otlp_exporter_t* exp, uint8_t* out_buf, size_t out_cap)
{
    csilk_mutex_lock(&exp->mutex);
    int count = exp->count;
    if (count <= 0) {
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }

    /* A span encodes to well under 256 bytes (fixed IDs + 127-byte name). */
    size_t   ss_cap = (size_t)count * 320 + 256;
    uint8_t* ss = malloc(ss_cap);
    if (!ss) {
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }

    uint8_t scope[128];
    size_t  scope_len = pb_put_bytes(scope, 1, "csilk", 5);
    scope_len += pb_put_bytes(scope + scope_len, 2, CSILK_VERSION, strlen(CSILK_VERSION));

    size_t ss_len = pb_put_bytes(ss, 1, scope, scope_len);
    for (int i = 0; i < count; i++) {
        uint8_t span_buf[320];
        size_t  span_len = encode_span(&exp->spans[i], span_buf);
        if (ss_len + span_len + 8 > ss_cap) {
            free(ss);
            csilk_mutex_unlock(&exp->mutex);
            return -1;
        }
        ss_len += pb_put_bytes(ss + ss_len, 2, span_buf, span_len);
    }

    /* Build Resource{attributes=[{key:"service.name", value:{stringValue:"csilk"}}]} */
    uint8_t any_val[32];
    size_t  any_len = pb_put_bytes(any_val, 1, "csilk", 5);
    uint8_t kv[64];
    size_t  kv_len = pb_put_bytes(kv, 1, "service.name", 12);
    kv_len += pb_put_bytes(kv + kv_len, 2, any_val, any_len);
    uint8_t res_msg[80];
    size_t  res_msg_len = pb_put_bytes(res_msg, 1, kv, kv_len);

    uint8_t* rs = malloc(ss_len + res_msg_len + 16);
    if (!rs) {
        free(ss);
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }
    size_t rs_len = pb_put_bytes(rs, 1, res_msg, res_msg_len);
    rs_len += pb_put_bytes(rs + rs_len, 2, ss, ss_len);

    if (5 + rs_len + 8 > out_cap) {
        free(rs);
        free(ss);
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }
    size_t out_len = pb_put_bytes(out_buf, 1, rs, rs_len);

    free(rs);
    free(ss);
    exp->count = 0;
    csilk_mutex_unlock(&exp->mutex);
    return (int)out_len;
}

/**
 * @brief Serialize buffered spans into an OTLP/gRPC frame.
 *
 * Encodes a protobuf ExportTraceServiceRequest and prefixes it with the
 * standard 5-byte gRPC frame header (uncompressed, big-endian length).
 *
 * @param exp       Exporter instance. Must not be NULL.
 * @param[out] out_buf  Destination buffer for the gRPC frame.
 * @param buf_size Capacity of @p out_buf (must be at least 16 bytes).
 *
 * @return The total gRPC frame length in bytes on success, or -1 on error
 *         (NULL arguments, too-small buffer, or no spans to export).
 */
int
csilk_otlp_exporter_export_grpc(csilk_otlp_exporter_t* exp, uint8_t* out_buf, size_t buf_size)
{
    if (!exp || !out_buf || buf_size < 16) {
        return -1;
    }

    int payload_len = otlp_encode_protobuf(exp, out_buf + 5, buf_size - 5);
    if (payload_len <= 0) {
        return -1;
    }

    /* Write the gRPC envelope in front of the protobuf payload. */
    out_buf[0] = 0x00; /* uncompressed */
    uint32_t len_be = (uint32_t)payload_len;
    out_buf[1] = (uint8_t)((len_be >> 24) & 0xFF);
    out_buf[2] = (uint8_t)((len_be >> 16) & 0xFF);
    out_buf[3] = (uint8_t)((len_be >> 8) & 0xFF);
    out_buf[4] = (uint8_t)(len_be & 0xFF);
    return payload_len + 5;
}

typedef struct {
    bool is_https;
    char host[128];
    char port[8];
    char path[128];
} otlp_url_t;

static int
otlp_has_ctl_chars(const char* s)
{
    for (; *s; s++) {
        if ((unsigned char)*s < 0x20 || (unsigned char)*s == 0x7F) {
            return 1;
        }
    }
    return 0;
}

static int
otlp_parse_url(const char* url, otlp_url_t* out)
{
    if (!url || !out || otlp_has_ctl_chars(url)) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    const char* rest = NULL;
    if (strncmp(url, "http://", 7) == 0) {
        out->is_https = false;
        rest = url + 7;
    } else if (strncmp(url, "https://", 8) == 0) {
        out->is_https = true;
        rest = url + 8;
    } else {
        return -1;
    }

    const char* slash = strchr(rest, '/');
    const char* auth_end = slash ? slash : (rest + strlen(rest));
    if (auth_end == rest) {
        return -1;
    }

    const char* host_start = rest;
    const char* host_end = auth_end;
    const char* port_start = NULL;

    if (*host_start == '[') {
        const char* rbracket = memchr(host_start, ']', (size_t)(auth_end - host_start));
        if (!rbracket || rbracket == host_start + 1) {
            return -1;
        }
        host_start++;
        host_end = rbracket;
        if (rbracket + 1 < auth_end) {
            if (rbracket[1] != ':') {
                return -1;
            }
            port_start = rbracket + 2;
        }
    } else {
        const char* colon = memchr(host_start, ':', (size_t)(auth_end - host_start));
        if (colon) {
            host_end = colon;
            port_start = colon + 1;
        }
    }

    size_t hlen = (size_t)(host_end - host_start);
    if (hlen == 0 || hlen >= sizeof(out->host)) {
        return -1;
    }
    memcpy(out->host, host_start, hlen);
    out->host[hlen] = '\0';

    if (port_start) {
        size_t plen = (size_t)(auth_end - port_start);
        if (plen == 0 || plen >= sizeof(out->port)) {
            return -1;
        }
        for (size_t i = 0; i < plen; i++) {
            if (port_start[i] < '0' || port_start[i] > '9') {
                return -1;
            }
        }
        memcpy(out->port, port_start, plen);
        out->port[plen] = '\0';
    } else {
        snprintf(out->port, sizeof(out->port), "%s", out->is_https ? "443" : "80");
    }

    if (slash && slash[0] != '\0') {
        if (strlen(slash) >= sizeof(out->path)) {
            return -1;
        }
        snprintf(out->path, sizeof(out->path), "%s", slash);
    } else {
        snprintf(out->path, sizeof(out->path), "%s", "/v1/traces");
    }
    return 0;
}

static int
otlp_send_all(csilk_socket_t fd, SSL* ssl, const char* buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n;
        if (ssl) {
            n = SSL_write(ssl, buf + off, (int)(len - off));
        } else {
#ifdef MSG_NOSIGNAL
            n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
#else
            n = send(fd, buf + off, (int)(len - off), 0);
#endif
        }
        if (n <= 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

/** @brief Post serialized OTLP/JSON to endpoint_url via native socket/OpenSSL.
 *  @return 0 on 2xx response, -2 on invalid URL (permanent), -1 on transport/HTTP error. */
static int
otlp_http_post_json(const char* endpoint_url, const char* json_body, size_t body_len)
{
    otlp_url_t u;
    if (otlp_parse_url(endpoint_url, &u) != 0) {
        return -2;
    }
    (void)csilk_winsock_init();

    struct addrinfo  hints = {0};
    struct addrinfo* res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(u.host, u.port, &hints, &res) != 0 || !res) {
        return -1;
    }

    csilk_socket_t fd = CSILK_INVALID_SOCKET;
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        csilk_socket_t s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == CSILK_INVALID_SOCKET) {
            continue;
        }
#ifdef _WIN32
        DWORD tv = 2000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));
#else
        struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
        if (connect(s, p->ai_addr, (socklen_t)p->ai_addrlen) == 0) {
            fd = s;
            break;
        }
        csilk_close_socket(s);
    }
    freeaddrinfo(res);
    if (fd == CSILK_INVALID_SOCKET) {
        return -1;
    }

    SSL_CTX* ssl_ctx = NULL;
    SSL*     ssl = NULL;
    if (u.is_https) {
        ssl_ctx = SSL_CTX_new(TLS_client_method());
        if (!ssl_ctx) {
            csilk_close_socket(fd);
            return -1;
        }
        SSL_CTX_set_default_verify_paths(ssl_ctx);
        SSL_CTX_set_verify(ssl_ctx, SSL_VERIFY_PEER, NULL);
        ssl = SSL_new(ssl_ctx);
        if (!ssl) {
            SSL_CTX_free(ssl_ctx);
            csilk_close_socket(fd);
            return -1;
        }
        SSL_set_tlsext_host_name(ssl, u.host);
        SSL_set1_host(ssl, u.host);
        SSL_set_fd(ssl, (int)fd);
        if (SSL_connect(ssl) != 1) {
            SSL_free(ssl);
            SSL_CTX_free(ssl_ctx);
            csilk_close_socket(fd);
            return -1;
        }
    }

    char hdr[512];
    int  hlen = snprintf(hdr,
                        sizeof(hdr),
                        "POST %s HTTP/1.1\r\n"
                         "Host: %s:%s\r\n"
                         "Content-Type: application/json\r\n"
                         "Content-Length: %zu\r\n"
                         "Connection: close\r\n"
                         "\r\n",
                        u.path,
                        u.host,
                        u.port,
                        body_len);
    int  rc = -1;
    if (hlen > 0 && (size_t)hlen < sizeof(hdr) && otlp_send_all(fd, ssl, hdr, (size_t)hlen) == 0 &&
        otlp_send_all(fd, ssl, json_body, body_len) == 0) {
        char resp[256];
#ifdef _WIN32
        ssize_t rlen = ssl ? (ssize_t)SSL_read(ssl, resp, (int)(sizeof(resp) - 1))
                           : (ssize_t)recv(fd, resp, (int)(sizeof(resp) - 1), 0);
#else
        ssize_t rlen = ssl ? SSL_read(ssl, resp, (int)(sizeof(resp) - 1))
                           : recv(fd, resp, sizeof(resp) - 1, 0);
#endif
        if (rlen > 12 && strncmp(resp, "HTTP/1.", 7) == 0) {
            resp[rlen] = '\0';
            const char* sp = strchr(resp, ' ');
            if (sp) {
                int code = atoi(sp + 1);
                if (code >= 200 && code < 300) {
                    rc = 0;
                }
            }
        }
    }

    if (ssl) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
    }
    if (ssl_ctx) {
        SSL_CTX_free(ssl_ctx);
    }
    csilk_close_socket(fd);
    return rc;
}

static void
_exporter_worker_fn(void* arg)
{
    csilk_otlp_exporter_t* exp = (csilk_otlp_exporter_t*)arg;
    char                   batch_buf[65536];

    for (;;) {
        csilk_mutex_lock(&exp->mutex);
        if (exp->count == 0 && atomic_load(&exp->running)) {
            uint64_t timeout_ns = (uint64_t)exp->interval_ms * 1000000ULL;
            csilk_cond_timedwait(&exp->cond, &exp->mutex, timeout_ns);
        }
        int pending = exp->count;
        void (*cb)(const char* json, void* user_data) = exp->flush_cb;
        void* udata = exp->user_data;
        bool  still_running = atomic_load(&exp->running);
        csilk_mutex_unlock(&exp->mutex);

        if (!still_running && pending == 0) {
            break;
        }
        if (pending == 0) {
            continue;
        }

        int exported = _csilk_otlp_exporter_export_json(exp, batch_buf, sizeof(batch_buf));
        if (exported > 0) {
            if (cb) {
                cb(batch_buf, udata);
            } else if (exp->endpoint_url[0] != '\0') {
                size_t jlen = strlen(batch_buf);
                for (int attempt = 0; attempt < 3; attempt++) {
                    int prc = otlp_http_post_json(exp->endpoint_url, batch_buf, jlen);
                    if (prc == 0 || prc == -2) {
                        break;
                    }
                    if (!atomic_load(&exp->running)) {
                        break;
                    }
                    csilk_sleep_ms((uint32_t)(50U << attempt));
                }
            }
        }

        if (!still_running) {
            break;
        }
    }
}

int
csilk_otlp_exporter_start(csilk_otlp_exporter_t* exp, int flush_interval_ms)
{
    if (!exp) {
        return -1;
    }
    if (exp->thread_started) {
        return 0;
    }
    exp->interval_ms = flush_interval_ms > 0 ? flush_interval_ms : 1000;
    atomic_store(&exp->running, true);
    int rc = csilk_thread_create(&exp->worker, _exporter_worker_fn, exp);
    if (rc == 0) {
        exp->thread_started = true;
    } else {
        atomic_store(&exp->running, false);
    }
    return rc;
}

void
csilk_otlp_exporter_stop(csilk_otlp_exporter_t* exp)
{
    if (!exp || !exp->thread_started) {
        return;
    }
    atomic_store(&exp->running, false);
    csilk_mutex_lock(&exp->mutex);
    csilk_cond_broadcast(&exp->cond);
    csilk_mutex_unlock(&exp->mutex);

    csilk_thread_join(&exp->worker);
    exp->thread_started = false;
}

void
csilk_otlp_exporter_set_flush_cb(csilk_otlp_exporter_t* exp,
                                 void (*cb)(const char* json, void* user_data),
                                 void* user_data)
{
    if (!exp) {
        return;
    }
    csilk_mutex_lock(&exp->mutex);
    exp->flush_cb = cb;
    exp->user_data = user_data;
    csilk_mutex_unlock(&exp->mutex);
}

/**
 * @brief Free resources associated with an OTLP Exporter.
 *
 * @param exp Exporter instance.
 */
void
csilk_otlp_exporter_free(csilk_otlp_exporter_t* exp)
{
    if (!exp) {
        return;
    }
    csilk_otlp_exporter_stop(exp);
    csilk_cond_destroy(&exp->cond);
    csilk_mutex_destroy(&exp->mutex);
    if (exp->spans) {
        free(exp->spans);
    }
    free(exp);
}
