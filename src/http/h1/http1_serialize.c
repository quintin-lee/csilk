/**
 * @file http1_serialize.c
 * @brief HTTP/1.1 response serialization with AVX2 SIMD & fast-path formatting.
 */

#include <assert.h>
#include <llhttp.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/plugin_spi.h"
#include "internal/ctx_internal.h"
#include "http/h1/http1_internal.h"
#include "internal/srv_impl.h"
#include "internal/srv_internal.h"
#include "base/header_map.h"
#include "internal/internal.h"
#include "csilk/core/http/h2.h"

/* --- Status text --- */

const char*
get_status_text(int status)
{
    switch (status) {
    case CSILK_STATUS_CONTINUE:
        return "Continue";
    case CSILK_STATUS_SWITCHING_PROTOCOLS:
        return "Switching Protocols";
    case CSILK_STATUS_OK:
        return "OK";
    case CSILK_STATUS_CREATED:
        return "Created";
    case 202:
        return "Accepted";
    case 203:
        return "Non-Authoritative Information";
    case CSILK_STATUS_NO_CONTENT:
        return "No Content";
    case 205:
        return "Reset Content";
    case CSILK_STATUS_PARTIAL_CONTENT:
        return "Partial Content";
    case 300:
        return "Multiple Choices";
    case CSILK_STATUS_MOVED_PERMANENTLY:
        return "Moved Permanently";
    case CSILK_STATUS_FOUND:
        return "Found";
    case 303:
        return "See Other";
    case CSILK_STATUS_NOT_MODIFIED:
        return "Not Modified";
    case 305:
        return "Use Proxy";
    case CSILK_STATUS_TEMPORARY_REDIRECT:
        return "Temporary Redirect";
    case 308:
        return "Permanent Redirect";
    case CSILK_STATUS_BAD_REQUEST:
        return "Bad Request";
    case CSILK_STATUS_UNAUTHORIZED:
        return "Unauthorized";
    case CSILK_STATUS_PAYMENT_REQUIRED:
        return "Payment Required";
    case CSILK_STATUS_FORBIDDEN:
        return "Forbidden";
    case CSILK_STATUS_NOT_FOUND:
        return "Not Found";
    case CSILK_STATUS_METHOD_NOT_ALLOWED:
        return "Method Not Allowed";
    case 406:
        return "Not Acceptable";
    case 407:
        return "Proxy Authentication Required";
    case CSILK_STATUS_REQUEST_TIMEOUT:
        return "Request Timeout";
    case CSILK_STATUS_CONFLICT:
        return "Conflict";
    case CSILK_STATUS_GONE:
        return "Gone";
    case 411:
        return "Length Required";
    case 412:
        return "Precondition Failed";
    case CSILK_STATUS_PAYLOAD_TOO_LARGE:
        return "Payload Too Large";
    case CSILK_STATUS_URI_TOO_LONG:
        return "URI Too Long";
    case CSILK_STATUS_UNSUPPORTED_MEDIA_TYPE:
        return "Unsupported Media Type";
    case CSILK_STATUS_RANGE_NOT_SATISFIABLE:
        return "Range Not Satisfiable";
    case 417:
        return "Expectation Failed";
    case 418:
        return "I'm a teapot";
    case 422:
        return "Unprocessable Entity";
    case 425:
        return "Too Early";
    case CSILK_STATUS_TOO_MANY_REQUESTS:
        return "Too Many Requests";
    case 431:
        return "Request Header Fields Too Large";
    case 451:
        return "Unavailable For Legal Reasons";
    case CSILK_STATUS_INTERNAL_SERVER_ERROR:
        return "Internal Server Error";
    case CSILK_STATUS_NOT_IMPLEMENTED:
        return "Not Implemented";
    case CSILK_STATUS_BAD_GATEWAY:
        return "Bad Gateway";
    case CSILK_STATUS_SERVICE_UNAVAILABLE:
        return "Service Unavailable";
    case CSILK_STATUS_GATEWAY_TIMEOUT:
        return "Gateway Timeout";
    case 505:
        return "HTTP Version Not Supported";
    default:
        return "Unknown";
    }
}

/* --- Fast integer to ASCII converter --- */

static inline size_t
fast_uint64_to_str(char* buf, size_t val)
{
    if (val == 0) {
        buf[0] = '0';
        return 1;
    }
    char tmp[24];
    int  i = 0;
    while (val > 0) {
        tmp[i++] = (char)('0' + (val % 10));
        val /= 10;
    }
    for (int j = 0; j < i; j++) {
        buf[j] = tmp[i - 1 - j];
    }
    return (size_t)i;
}

/* --- Fast Single-Pass Status Line & Connection Header Serializer --- */

static inline size_t
fast_serialize_status_and_control(char*       buf,
                                  int         status,
                                  const char* status_text,
                                  int         use_chunked,
                                  const char* transfer_encoding,
                                  size_t      body_len,
                                  const char* connection_val)
{
    size_t pos = 0;

    /* 1. Fast vectorized status line */
    if (__builtin_expect(status == 200, 1)) {
        memcpy(buf + pos, "HTTP/1.1 200 OK\r\n", 17);
        pos += 17;
    } else if (status == CSILK_STATUS_SWITCHING_PROTOCOLS) {
        memcpy(buf + pos, "HTTP/1.1 101 Switching Protocols\r\n", 34);
        return 34;
    } else if (status == 404) {
        memcpy(buf + pos, "HTTP/1.1 404 Not Found\r\n", 24);
        pos += 24;
    } else if (status == 500) {
        memcpy(buf + pos, "HTTP/1.1 500 Internal Server Error\r\n", 36);
        pos += 36;
    } else {
        memcpy(buf + pos, "HTTP/1.1 ", 9);
        pos += 9;
        buf[pos++] = (char)('0' + (status / 100));
        buf[pos++] = (char)('0' + ((status / 10) % 10));
        buf[pos++] = (char)('0' + (status % 10));
        buf[pos++] = ' ';
        size_t text_len = strlen(status_text);
        memcpy(buf + pos, status_text, text_len);
        pos += text_len;
        buf[pos++] = '\r';
        buf[pos++] = '\n';
    }

    /* 2. Transfer-Encoding or Content-Length */
    if (use_chunked) {
        size_t te_len = strlen(transfer_encoding);
        memcpy(buf + pos, transfer_encoding, te_len);
        pos += te_len;
    } else {
        memcpy(buf + pos, "Content-Length: ", 16);
        pos += 16;
        pos += fast_uint64_to_str(buf + pos, body_len);
        buf[pos++] = '\r';
        buf[pos++] = '\n';
    }

    /* 3. Connection header */
    memcpy(buf + pos, "Connection: ", 12);
    pos += 12;
    size_t conn_len = strlen(connection_val);
    memcpy(buf + pos, connection_val, conn_len);
    pos += conn_len;
    buf[pos++] = '\r';
    buf[pos++] = '\n';

    return pos;
}

static inline size_t
append_custom_headers_fast(csilk_header_map_t* headers, char* buf, size_t pos)
{
    if (!headers->used) {
        return pos;
    }
    for (int i = 0; i < CSILK_HEADER_BUCKETS; i++) {
        for (csilk_header_t* h = headers->buckets[i]; h; h = h->next) {
            memcpy(buf + pos, h->key, h->key_len);
            pos += h->key_len;
            buf[pos++] = ':';
            buf[pos++] = ' ';
            memcpy(buf + pos, h->value, h->value_len);
            pos += h->value_len;
            buf[pos++] = '\r';
            buf[pos++] = '\n';
        }
    }
    return pos;
}

/* --- Main response sender --- */

CSILK_INTERNAL size_t
_csilk_serialize_http1_response(csilk_ctx_t* c, char* buf, size_t capacity)
{
    if (!c || !buf || capacity == 0) {
        return 0;
    }

    int             status = c->response.status ? c->response.status : 200;
    const char*     status_text = get_status_text(status);
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    int             keep_alive = client ? client->keep_alive : 1;
    const char*     connection_val = keep_alive ? "keep-alive" : "close";
    size_t          body_len = c->response.body_len;
    const char*     body = c->response.body ? c->response.body : "";
    int             is_head = c->request.method && strcmp(c->request.method, "HEAD") == 0;
    size_t          custom_headers_len = 0;
    if (c->response.headers.used) {
        for (int i = 0; i < CSILK_HEADER_BUCKETS; i++) {
            for (csilk_header_t* h = c->response.headers.buckets[i]; h; h = h->next) {
                custom_headers_len += h->key_len + 4 + h->value_len;
            }
        }
    }
    size_t bound = 128 + strlen(status_text) + custom_headers_len + body_len + 32;
    if (bound > capacity) {
        return 0;
    }

    size_t pos = fast_serialize_status_and_control(
        buf, status, status_text, 0, "", body_len, connection_val);
    pos = append_custom_headers_fast(&c->response.headers, buf, pos);
    buf[pos++] = '\r';
    buf[pos++] = '\n';
    /* HEAD responses carry the same headers (including Content-Length) but no
     * message body (RFC 9110 §9.3.2). */
    if (body_len > 0 && !is_head) {
        memcpy(buf + pos, body, body_len);
        pos += body_len;
    }
    return pos;
}

CSILK_INTERNAL void
_csilk_send_response(csilk_ctx_t* c)
{
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (!client || _csilk_conn_get_state(client) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(client) == CSILK_CONN_CLOSED) {
        return;
    }

    if (c->is_websocket) {
        _csilk_conn_set_state(client, CSILK_CONN_STREAMING);
        size_t custom_headers_len = 0;
        for (int i = 0; i < CSILK_HEADER_BUCKETS; i++) {
            for (csilk_header_t* h = c->response.headers.buckets[i]; h; h = h->next) {
                custom_headers_len += h->key_len + 4 + h->value_len;
            }
        }
        size_t needed = 64 + custom_headers_len + 4;
        size_t alloc_sz = (needed < 1024) ? 1024 : needed;
        char*  header = malloc(alloc_sz);
        if (header) {
            size_t header_len = fast_serialize_status_and_control(header,
                                                                  CSILK_STATUS_SWITCHING_PROTOCOLS,
                                                                  "Switching Protocols",
                                                                  0,
                                                                  "",
                                                                  0,
                                                                  "Upgrade");
            header_len = append_custom_headers_fast(&c->response.headers, header, header_len);
            header[header_len++] = '\r';
            header[header_len++] = '\n';
            _csilk_send_data_owned(c, header, header_len);
        }
        return;
    }

    if (c->is_sse) {
        return;
    }

    _csilk_conn_set_state(client, CSILK_CONN_WRITING);

    if (client->protocol != CSILK_PROTO_HTTP3 && client->server && client->server->h3_state &&
        client->server->h3_state->port > 0 && !csilk_ctx_get_response_header(c, "Alt-Svc")) {
        char alt_svc[48];
        snprintf(alt_svc, sizeof(alt_svc), "h3=\":%d\"; ma=86400", client->server->h3_state->port);
        csilk_ctx_set_header(c, "Alt-Svc", alt_svc);
    }

    if (client->protocol == CSILK_PROTO_HTTP2) {
        csilk_h2_send_response(c);
        return;
    }

    if (client->protocol == CSILK_PROTO_HTTP3) {
        if (client->server && client->server->h3_state && client->server->h3_state->send_response) {
            client->server->h3_state->send_response(c);
        }
        return;
    }

    csilk_io_timer_stop(&client->request_timer);

    int         status = client->ctx.response.status ? client->ctx.response.status : 200;
    const char* status_text = get_status_text(status);

    int         is_file = (c->file_fd >= 0 && !client->ssl);
    int         use_chunked = 0; /* Streaming chunked responses use csilk_response_write()/end(). */
    const char* transfer_encoding = "";
    int         is_head = (c->request.method && strcmp(c->request.method, "HEAD") == 0);

    size_t custom_headers_len = 0;
    if (client->ctx.response.headers.used) {
        for (int i = 0; i < CSILK_HEADER_BUCKETS; i++) {
            for (csilk_header_t* h = client->ctx.response.headers.buckets[i]; h; h = h->next) {
                custom_headers_len += h->key_len + 2 + h->value_len + 2;
            }
        }
    }

    size_t      body_len = is_file ? c->file_size : client->ctx.response.body_len;
    const char* body = client->ctx.response.body ? client->ctx.response.body : "";

    int keep_alive = llhttp_should_keep_alive(_csilk_client_parser(client));
    client->keep_alive = (int)keep_alive;
    const char* connection_val = keep_alive ? "keep-alive" : "close";

    /* Maximum upper bound estimation for response header buffer */
    size_t max_header_bound =
        128 + strlen(status_text) + strlen(transfer_encoding) + custom_headers_len + 32;
    size_t emit_body_len = (use_chunked || is_file || is_head) ? 0 : body_len;
    size_t total_alloc_len = max_header_bound + 4 + emit_body_len;

    char  stack_buf[CSILK_PRIMARY_WRITE_BUF_SIZE];
    char* write_base = NULL;
    int   use_inline = 0;
    int   use_stack = 0;
    if (!client->ssl && !client->primary_write_in_flight &&
        total_alloc_len < CSILK_PRIMARY_WRITE_BUF_SIZE) {
        write_base = client->primary_write_buf;
        use_inline = 1;
    } else if (client->ssl && total_alloc_len < CSILK_PRIMARY_WRITE_BUF_SIZE) {
        write_base = stack_buf;
        use_stack = 1;
    } else {
        write_base = malloc(total_alloc_len + 1);
    }

    if (write_base) {
        /* Single-pass vectorized serialization */
        size_t pos = fast_serialize_status_and_control(write_base,
                                                       status,
                                                       status_text,
                                                       use_chunked,
                                                       transfer_encoding,
                                                       body_len,
                                                       connection_val);
        pos = append_custom_headers_fast(&client->ctx.response.headers, write_base, pos);
        write_base[pos++] = '\r';
        write_base[pos++] = '\n';
        if (emit_body_len > 0) {
            memcpy(write_base + pos, body, emit_body_len);
            pos += emit_body_len;
        }
        write_base[pos] = '\0';

        /* HEAD must not emit a body: close the file now so on_write() does not
         * kick off sendfile(), but keep the Content-Length of the full entity. */
        if (is_head && is_file) {
            csilk_io_fs_t close_req;
            csilk_io_fs_close(NULL, &close_req, c->file_fd, NULL);
            c->file_fd = -1;
        }

        if (use_inline) {
            _csilk_send_data_inline(c, pos);
        } else if (use_stack) {
            _csilk_send_data(c, (const uint8_t*)write_base, pos);
        } else {
            _csilk_send_data_owned(c, write_base, pos);
        }
    }

    if (is_head) {
        _csilk_handle_post_response(client, keep_alive);
        return;
    }

    if (is_file) {
        return;
    }

    _csilk_handle_post_response(client, keep_alive);
}

void
csilk_ctx_send_response(csilk_ctx_t* c)
{
    if (c) {
        _csilk_send_response(c);
    }
}
