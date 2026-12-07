#pragma once
/**
 * @file h3_spi.h
 * @brief Public HTTP/3 (QUIC) Transport SPI for out-of-tree csilk_http3 packages.
 *
 * Exposes a single capability vtable registered under
 * CSILK_CAP_H3_TRANSPORT_SPI via csilk_plugin_get_capability(), allowing an
 * extracted HTTP/3 package to integrate with csilk_server_t, worker UDP event
 * loops, request/stream contexts, and streaming response watermarks without
 * exporting internal core struct layouts or adding protocol-specific ABI
 * symbols to libcsilk.
 *
 * @copyright MIT License
 */

#include <stddef.h>
#include <stdint.h>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

#include "csilk/core/server/server.h"
#include "csilk/core/sys_io.h"
#include "csilk/core/types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Capability key published by csilk_http for HTTP/3 transport integration. */
#define CSILK_CAP_H3_TRANSPORT_SPI "csilk.http.h3_transport_spi"

#ifndef CSILK_H3_RESPONSE_OPS_DEFINED
#define CSILK_H3_RESPONSE_OPS_DEFINED
/**
 * @brief Transport operations table for HTTP/3 streaming responses.
 */
typedef struct {
    int (*write)(csilk_ctx_t* c, const uint8_t* data, size_t len);
    void (*end)(csilk_ctx_t* c);
    size_t (*get_write_queue_size)(csilk_ctx_t* c);
    int (*is_writable)(csilk_ctx_t* c);
} csilk_h3_response_ops_t;
#endif

typedef int (*csilk_h3_worker_init_fn)(csilk_server_t* server, void* wp, csilk_io_loop_t* loop);
typedef void (*csilk_h3_worker_stop_fn)(void* wp);
typedef void (*csilk_h3_send_response_fn)(csilk_ctx_t* c);
typedef void (*csilk_h3_conn_close_fn)(void* client);
typedef void (*csilk_h3_server_teardown_fn)(csilk_server_t* server);
typedef void (*csilk_h3_datagram_fn)(
    void* wp, const uint8_t* data, size_t len, const struct sockaddr* addr, socklen_t addrlen);
typedef void (*csilk_h3_header_visit_fn)(
    const char* key, size_t key_len, const char* value, size_t value_len, void* user_data);

/**
 * @brief Core transport SPI vtable consumed by contrib/http3.
 */
typedef struct csilk_h3_transport_spi_s {
    /* Streaming response ops bridge (consumed by response_stream.c) */
    void (*register_response_ops)(const csilk_h3_response_ops_t* ops);
    const csilk_h3_response_ops_t* (*get_response_ops)(void);

    /* Per-server HTTP/3 state management */
    int (*server_configure)(csilk_server_t*             server,
                            int                         port,
                            void*                       ssl_ctx,
                            csilk_h3_worker_init_fn     worker_init,
                            csilk_h3_worker_stop_fn     worker_stop,
                            csilk_h3_send_response_fn   send_response,
                            csilk_h3_conn_close_fn      conn_close,
                            csilk_h3_server_teardown_fn teardown);
    int (*server_get_port)(csilk_server_t* server);
    void* (*server_get_ssl_ctx)(csilk_server_t* server);
    void* (*server_get_transport)(csilk_server_t* server);
    void (*server_set_transport)(csilk_server_t* server, void* transport);
    void (*server_clear_state)(csilk_server_t* server);
    csilk_h3_worker_init_fn (*server_get_worker_init)(csilk_server_t* server);
    csilk_h3_worker_stop_fn (*server_get_worker_stop)(csilk_server_t* server);

    /* Worker pool & UDP I/O integration */
    void* (*worker_get_current_pool)(void);
    void (*worker_set_current_pool)(void* wp);
    int (*worker_get_index)(void* wp);
    void (*worker_set_h3_transport)(void* wp, void* transport);
    void* (*worker_get_h3_transport)(void* wp);
    int (*worker_udp_active)(void* wp);
    int (*worker_udp_start)(void* wp, csilk_io_loop_t* loop, int fd, csilk_h3_datagram_fn on_dgram);
    void (*worker_udp_stop)(void* wp);

    /* Worker pool introspection & standalone test scaffolding */
    void* (*worker_pool_new_test)(csilk_server_t* server, int worker_index, csilk_io_loop_t* loop);
    void (*worker_pool_free_test)(void* wp);
    int (*worker_pool_active_conns)(void* wp);
    int (*worker_pool_cached_clients)(void* wp);
    void* (*worker_pool_first_active_client)(void* wp);

    /* Synthetic HTTP/3 client lifecycle */
    void* (*client_acquire)(csilk_server_t* server, void* wp, void* h3_conn);
    void (*client_release)(csilk_server_t* server, void* wp, void* client);
    void* (*client_get_h3_conn)(void* client);
    csilk_server_t* (*client_get_server)(void* client);
    void* (*client_get_wp)(void* client);
    bool (*client_is_h3)(void* client);
    uint64_t (*client_get_generation)(void* client);
    int (*client_is_closing_or_closed)(void* client);
    void (*client_set_streaming)(void* client);
    void (*client_set_reading_if_writing)(void* client);
    csilk_ctx_t* (*client_get_ctx)(void* client);

    /* Stream & request context dispatch + streaming response helpers */
    csilk_ctx_t* (*stream_ctx_new)(void* client, int32_t stream_id);
    void (*stream_ctx_free)(csilk_ctx_t* ctx);
    void* (*ctx_get_client)(csilk_ctx_t* c);
    csilk_server_t* (*ctx_get_server)(csilk_ctx_t* c);
    int32_t (*ctx_get_stream_id)(csilk_ctx_t* c);
    int (*ctx_get_response_started)(csilk_ctx_t* c);
    void (*ctx_set_response_started)(csilk_ctx_t* c, int started, int is_async);
    int (*ctx_is_write_paused)(csilk_ctx_t* c);
    void (*ctx_set_write_paused)(csilk_ctx_t* c, int paused);
    void (*ctx_get_watermarks)(csilk_ctx_t* c, size_t* hwm, size_t* lwm, size_t* max_buf);
    void (*ctx_maybe_drain)(csilk_ctx_t* c, size_t write_queue_size);
    int (*ctx_get_response_status)(csilk_ctx_t* c);
    const char* (*ctx_get_response_body)(csilk_ctx_t* c, size_t* len_out);
    void (*ctx_foreach_response_header)(csilk_ctx_t*             c,
                                        csilk_h3_header_visit_fn visitor,
                                        void*                    user_data);
    void (*ctx_trigger_request_end)(csilk_ctx_t* c);
    void (*ctx_dispatch_stream)(void*              client,
                                csilk_ctx_t*       ctx,
                                int32_t            stream_id,
                                const char*        method,
                                const char*        path,
                                const char* const* header_names,
                                const char* const* header_values,
                                uint32_t           num_headers,
                                const char*        body,
                                size_t             body_len);
} csilk_h3_transport_spi_t;

#ifdef __cplusplus
}
#endif
