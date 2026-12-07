/**
 * @file response_stream.c
 * @brief Streaming / chunked HTTP response writing, backpressure watermarks, and HTTP/2 push.
 *
 * Extracted from response.c to keep response formatting and streaming transport separate.
 * @copyright MIT License
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/platform.h"
#include "csilk/core/http/h2.h"
#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"
#include "base/header_map.h"

/* --- Streaming / chunked response --- */

/** @brief Completion callback for streamed/chunked writes.
 *
 * Logs write errors and frees the per-write request struct and its associated
 * data buffer once the asynchronous write finishes.
 *
 * @param[in] req    The completed write request.
 * @param[in] status Write status (< 0 indicates an error). */
static void
on_stream_write(csilk_io_write_t* req, int status)
{
    if (status < 0) {
        CSILK_LOG_E("Stream write error: %s", csilk_io_strerror(status));
    }
    csilk_client_t* client = NULL;
    if (req->handle) {
        client = (csilk_client_t*)req->handle->data;
    }
    if (req->data) {
        free(req->data);
    }
    free(req);

    if (client) {
        _csilk_client_pending_io_dec(client);
        _csilk_client_unref(client);
    }
}

/** @brief Check if the client requested "Connection: close" in the request.
 *
 * Examines the "Connection" request header for a value of "close"
 * (case-insensitive).
 *
 * @param c The request context.
 * @return 1 if the client requested close, 0 otherwise.
 * @note Used by send_chunked_headers() to determine the response's
 *       Connection header value. */
static int
client_wants_close(csilk_ctx_t* c)
{
    const char* connection = csilk_ctx_get_header(c, "Connection");
    return connection && strcasecmp(connection, "close") == 0;
}

/** @brief Send HTTP response headers with Transfer-Encoding: chunked.
 *
 * Constructs and sends the HTTP status line, chunked transfer-encoding
 * header, connection header (keep-alive or close), and all custom response
 * headers. This is automatically called on the first call to
 * csilk_response_write() if the response has not started yet.
 *
 * @param c Request context.
 * @return 0 on success, -1 on allocation failure or NULL input.
 * @note Sets c->response_started = 1 on success. */
static int
send_chunked_headers(csilk_ctx_t* c)
{
    if (!c || c->conn_closed || !c->_internal_client) {
        return -1;
    }

    csilk_response_body_release(c);

    int         status = c->response.status ? c->response.status : CSILK_STATUS_OK;
    const char* status_text = get_status_text(status);
    int         want_close = client_wants_close(c);
    const char* conn_val = want_close ? "close" : "keep-alive";

    size_t custom_headers_len = 0;
    for (int i = 0; i < CSILK_HEADER_BUCKETS; i++) {
        for (csilk_header_t* h = c->response.headers.buckets[i]; h; h = h->next) {
            custom_headers_len += h->key_len + 2 + h->value_len + 2;
        }
    }

    int header_len = snprintf(NULL,
                              0,
                              "HTTP/1.1 %d %s\r\n"
                              "Transfer-Encoding: chunked\r\n"
                              "Connection: %s\r\n",
                              status,
                              status_text,
                              conn_val);
    if (header_len < 0) {
        return -1;
    }

    size_t            response_len = (size_t)header_len + custom_headers_len + 2;
    csilk_io_write_t* req = malloc(sizeof(csilk_io_write_t));
    if (!req) {
        return -1;
    }

    char* write_base = malloc(response_len + 1);
    if (!write_base) {
        free(req);
        return -1;
    }

    int pos = snprintf(write_base,
                       response_len + 1,
                       "HTTP/1.1 %d %s\r\n"
                       "Transfer-Encoding: chunked\r\n"
                       "Connection: %s\r\n",
                       status,
                       status_text,
                       conn_val);

    for (int i = 0; i < CSILK_HEADER_BUCKETS; i++) {
        for (csilk_header_t* h = c->response.headers.buckets[i]; h; h = h->next) {
            pos += snprintf(
                write_base + pos, response_len + 1 - (size_t)pos, "%s: %s\r\n", h->key, h->value);
        }
    }

    snprintf(write_base + pos, response_len + 1 - (size_t)pos, "\r\n");

    csilk_io_buf_t buf = csilk_io_buf_init(write_base, (size_t)pos + 2);
    req->data = write_base;
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    _csilk_client_ref(client);
    _csilk_client_pending_io_inc(client);
    int r = csilk_io_write(req, (csilk_io_stream_t*)&client->handle, &buf, 1, on_stream_write);
    if (r < 0) {
        _csilk_client_pending_io_dec(client);
        _csilk_client_unref(client);
        free(write_base);
        free(req);
        return -1;
    }
    c->response_started = 1;
    return 0;
}

/** @brief Write a single chunked transfer frame: [hex-size]\\r\\n[data]\\r\\n.
 *
 * Formats the data length as a hex string, prepends it, appends the trailing
 * CRLF, and sends the complete frame via _csilk_send_data(). The frame buffer
 * is heap-allocated and freed after sending.
 *
 * @param c    Request context.
 * @param data Payload data for this chunk.
 * @param len  Length of payload in bytes.
 * @note The terminal chunk (zero-length) should be sent via
 * csilk_response_end(). */
static int
write_chunk_frame(csilk_ctx_t* c, const uint8_t* data, size_t len)
{
    char size_buf[32];
    int  size_len = snprintf(size_buf, sizeof(size_buf), "%zx\r\n", len);
    if (size_len <= 0) {
        return -1;
    }

    size_t prefix = (size_t)size_len;
    if (len > SIZE_MAX - prefix - 2) {
        return -1; /* [hex-size]\r\n + payload + \r\n would wrap */
    }

    size_t total = prefix + len + 2;
    char*  buf = malloc(total);
    if (!buf) {
        return -1;
    }

    memcpy(buf, size_buf, prefix);
    if (len > 0 && data) {
        memcpy(buf + prefix, data, len);
    }
    buf[prefix + len] = '\r';
    buf[prefix + len + 1] = '\n';

    _csilk_send_data_owned(c, buf, total);
    return 0;
}

/** @brief Write data to a streaming response using chunked transfer encoding with backpressure.
 *
 * On the first call, automatically sends chunked headers (status line +
 * Transfer-Encoding: chunked). Subsequent calls append data chunks.
 * Sets the response to async mode so the framework does not auto-send
 * the response after the handler returns.
 *
 * @param c    Request context.
 * @param data Payload data to write.
 * @param len  Length of data in bytes.
 * @return 1 if written and write queue is healthy (writable),
 *         0 if backpressure was triggered (queue >= high water mark; caller should pause),
 *        -1 on error or if max write buffer exceeded.
 * @note After all data has been written, call csilk_response_end() to send
 *       the terminal chunk and finalize the response. */
int
csilk_response_write(csilk_ctx_t* c, const uint8_t* data, size_t len)
{
    if (!c || c->conn_closed || !c->_internal_client) {
        return -1;
    }

    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (_csilk_conn_get_state(client) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(client) == CSILK_CONN_CLOSED) {
        return -1;
    }

    if (client->protocol == CSILK_PROTO_HTTP3) {
        const csilk_h3_response_ops_t* ops = _csilk_get_h3_response_ops();
        return (ops && ops->write) ? ops->write(c, data, len) : -1;
    }

    _csilk_conn_set_state(client, CSILK_CONN_STREAMING);
    size_t q = _csilk_client_get_write_queue_size(client);

    if (c->max_write_buffer_size > 0 &&
        (q >= c->max_write_buffer_size || len > c->max_write_buffer_size - q)) {
        CSILK_LOG_E("Response: max write buffer exceeded (%zu + %zu > %zu), dropping write",
                    q,
                    len,
                    c->max_write_buffer_size);
        return -1;
    }

    if (!c->response_started) {
        if (send_chunked_headers(c) != 0) {
            return -1;
        }
        c->response_started = 1;
        c->is_async = 1;
    }

    if (len == 0) {
        return (c->write_high_water_mark == 0 || q < c->write_high_water_mark) ? 1 : 0;
    }

    if (write_chunk_frame(c, data, len) != 0) {
        return -1;
    }

    q = _csilk_client_get_write_queue_size(client);
    if (c->write_high_water_mark > 0 && q >= c->write_high_water_mark) {
        c->write_paused = 1;
        return 0;
    }

    return 1;
}

/** @brief Query current pending outbound bytes queued for this connection.
 *
 * @param c The request context.
 * @return Number of queued bytes waiting to be transmitted. */
size_t
csilk_response_get_write_queue_size(csilk_ctx_t* c)
{
    if (!c || !c->_internal_client) {
        return 0;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (client->protocol == CSILK_PROTO_HTTP3) {
        const csilk_h3_response_ops_t* ops = _csilk_get_h3_response_ops();
        return (ops && ops->get_write_queue_size) ? ops->get_write_queue_size(c) : 0;
    }
    return _csilk_client_get_write_queue_size(client);
}

/** @brief Check if the connection is currently writable (below high water mark).
 *
 * @param c The request context.
 * @return 1 if writable, 0 if paused / backpressure active. */
int
csilk_response_is_writable(csilk_ctx_t* c)
{
    if (!c || c->conn_closed || !c->_internal_client) {
        return 0;
    }
    if (c->write_paused) {
        return 0;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (client->protocol == CSILK_PROTO_HTTP3) {
        const csilk_h3_response_ops_t* ops = _csilk_get_h3_response_ops();
        return (ops && ops->is_writable) ? ops->is_writable(c) : 0;
    }
    size_t q = csilk_response_get_write_queue_size(c);
    return (c->write_high_water_mark == 0 || q < c->write_high_water_mark);
}

/** @brief Configure backpressure watermarks for this connection.
 *
 * @param c               The request context.
 * @param high_water_mark High water mark in bytes (0 to disable pause threshold).
 * @param low_water_mark  Low water mark in bytes (threshold to resume/trigger on_drain).
 * @param max_buffer_size Hard buffer limit in bytes (0 to disable hard limit). */
void
csilk_response_set_watermarks(csilk_ctx_t* c,
                              size_t       high_water_mark,
                              size_t       low_water_mark,
                              size_t       max_buffer_size)
{
    if (!c) {
        return;
    }
    c->write_high_water_mark = high_water_mark;
    c->write_low_water_mark =
        (low_water_mark <= high_water_mark) ? low_water_mark : (high_water_mark / 2);
    c->max_write_buffer_size = max_buffer_size;
}

/** @brief Register a drain callback to be invoked when the outbound queue drains below low water mark.
 *
 * @param c         The request context.
 * @param on_drain  Drain callback function pointer.
 * @param user_data User data passed to @p on_drain. */
void
csilk_response_on_drain(csilk_ctx_t* c,
                        void (*on_drain)(csilk_ctx_t* c, void* user_data),
                        void* user_data)
{
    if (!c) {
        return;
    }
    c->on_drain = on_drain;
    c->on_drain_data = user_data;
}

/** @brief Finalize a streaming response by sending the terminal chunk.
 *
 * If the response has not yet started, sends chunked headers first.
 * Then sends the zero-length terminal chunk ("0\\r\\n\\r\\n") which signals
 * to the client that the stream is complete.
 *
 * @param c Request context.
 * @note Must be called after all csilk_response_write() calls are done.
 *       Safe to call even if response_started is false. */
void
csilk_response_end(csilk_ctx_t* c)
{
    if (!c || c->conn_closed || !c->_internal_client) {
        return;
    }

    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (!client || _csilk_conn_get_state(client) == CSILK_CONN_CLOSING ||
        _csilk_conn_get_state(client) == CSILK_CONN_CLOSED) {
        return;
    }

    if (client->protocol == CSILK_PROTO_HTTP3) {
        const csilk_h3_response_ops_t* ops = _csilk_get_h3_response_ops();
        if (ops && ops->end) {
            ops->end(c);
        }
        return;
    }

    if (!c->response_started) {
        send_chunked_headers(c);
        c->is_async = 1;
    }

    _csilk_send_data(c, (const uint8_t*)"0\r\n\r\n", 5);

    if (client->protocol == CSILK_PROTO_HTTP1) {
        int keep_alive = !client_wants_close(c);
        _csilk_handle_post_response(client, keep_alive);
    }
}

/* --- HTTP/2 Server Push --- */

/** @brief Signal server push for a resource (HTTP/2 only).
 *
 * Delegates to the HTTP/2 implementation. On HTTP/1.1 connections
 * this is a safe no-op. See src/core/h2.c:csilk_h2_submit_push for
 * the HTTP/2-level implementation.
 *
 * @param c      The request context.
 * @param method The HTTP method for the pushed resource.
 * @param path   The path of the resource to push.
 * @return The promised stream ID on success, or < 0 on error. */
int32_t
csilk_push_promise(csilk_ctx_t* c, const char* method, const char* path)
{
    if (!c || c->conn_closed || !c->_internal_client) {
        return -1;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (client->protocol != CSILK_PROTO_HTTP2) {
        return -1;
    }
    return csilk_h2_submit_push(c, method, path);
}
