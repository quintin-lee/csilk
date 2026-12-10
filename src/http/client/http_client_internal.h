/**
 * @file http_client_internal.h
 * @brief Internal shared state between HTTP/1.1 outbound client transport pool and parser.
 * @copyright MIT License
 */

#ifndef CSILK_HTTP_CLIENT_INTERNAL_H
#define CSILK_HTTP_CLIENT_INTERNAL_H

#include <openssl/ssl.h>
#include <stddef.h>
#include <stdint.h>

#include "csilk/core/platform.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "internal/internal.h"

#define CSILK_HC_DEFAULT_MAX_IDLE 16u
#define CSILK_HC_DEFAULT_IDLE_MS 30000u

typedef struct {
    int            is_https;
    char           host[256];
    int            port;
    csilk_socket_t fd;
    SSL_CTX*       ssl_ctx;
    SSL*           ssl;
    uint64_t       last_used_ms;
} hc_conn_t;

struct csilk_http_client_s {
    csilk_mutex_t mutex;
    size_t        max_idle;
    unsigned int  idle_timeout_ms;
    size_t        count;
    hc_conn_t*    slots;
};

CSILK_INTERNAL uint64_t _csilk_hc_now_ms(void);
CSILK_INTERNAL void     _csilk_hc_conn_close(hc_conn_t* conn);
CSILK_INTERNAL int      _csilk_hc_pool_take(
         csilk_http_client_t* client, int is_https, const char* host, int port, hc_conn_t* out);
CSILK_INTERNAL void _csilk_hc_pool_put(csilk_http_client_t* client, hc_conn_t* conn);
CSILK_INTERNAL int
_csilk_hc_connect_ip(const char* ip, int port, uint64_t deadline_ms, hc_conn_t* out);
CSILK_INTERNAL int _csilk_hc_ssl_wrap(hc_conn_t*  conn,
                                      const char* sni_host,
                                      int         verify_peer,
                                      const char* ca_file,
                                      uint64_t    deadline_ms);
CSILK_INTERNAL int
_csilk_hc_send_all(hc_conn_t* conn, const uint8_t* data, size_t len, uint64_t deadline_ms);
CSILK_INTERNAL int
_csilk_hc_read_some(hc_conn_t* conn, char* buf, size_t cap, uint64_t deadline_ms);
CSILK_INTERNAL csilk_http_client_t* _csilk_hc_create(size_t       max_idle_conns,
                                                     unsigned int idle_timeout_ms);
CSILK_INTERNAL void                 _csilk_hc_destroy(csilk_http_client_t* client);

#endif /* CSILK_HTTP_CLIENT_INTERNAL_H */
