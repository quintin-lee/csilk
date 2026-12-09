/**
 * @file tls.c
 * @brief TLS/SSL handshake, BIO-pair encryption/decryption, ALPN, and peer CN extraction.
 *
 * Implements per-client OpenSSL session setup, memory-BIO encrypted I/O,
 * ALPN protocol negotiation (HTTP/1.1 vs HTTP/2), and verified mTLS client
 * certificate Subject CN extraction.
 * @copyright MIT License
 */

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/http/h2.h"
#include "http/h1/http1_internal.h"
#include "http/tls/tls_internal.h"
#include "internal/internal.h"
#include "internal/srv_impl.h"
#include "internal/srv_internal.h"

/* --- ALPN Selection --- */

/** @brief OpenSSL ALPN selection callback.
 *
 * Negotiates the application-layer protocol during a TLS handshake.
 * Advertises both HTTP/2 ("h2") and HTTP/1.1 ("http/1.1") and lets the
 * client decide via SSL_select_next_proto(), preferring h2 when offered.
 *
 * @param ssl    The SSL session (unused).
 * @param out    On success, set to point at the selected protocol string.
 * @param outlen On success, set to the length of the selected protocol.
 * @param in     Client-offered protocols (TLV format).
 * @param inlen  Length of the client-offered list.
 * @param arg    User-supplied argument (unused).
 * @return SSL_TLSEXT_ERR_OK on successful negotiation,
 *         SSL_TLSEXT_ERR_NOACK if no common protocol was found. */
int
_csilk_tls_alpn_select_cb(SSL*                  ssl,
                          const unsigned char** out,
                          unsigned char*        outlen,
                          const unsigned char*  in,
                          unsigned int          inlen,
                          void*                 arg)
{
    (void)ssl;
    (void)arg;

    int rv = SSL_select_next_proto(
        (unsigned char**)out, outlen, (const unsigned char*)"\x02h2\x08http/1.1", 12, in, inlen);

    if (rv != OPENSSL_NPN_NEGOTIATED) {
        return SSL_TLSEXT_ERR_NOACK;
    }

    return SSL_TLSEXT_ERR_OK;
}

/* --- Per-client TLS --- */

/** @brief Set up TLS for an individual client connection.
 *
 * Acquires a reference-counted SSL_CTX from the server, creates a new SSL
 * session, initializes memory BIOs for reading and writing encrypted data,
 * and starts the TLS handshake by calling process_tls_read().
 *
 * @param client The client connection to set up TLS on.
 * @return 0 on success, -1 if SSL_CTX/SSL creation or BIO setup fails. */
int
setup_client_tls(csilk_client_t* client)
{
    if (!client || !client->server) {
        return -1;
    }

    SSL_CTX* ctx = _csilk_tls_acquire_ctx(client->server);
    if (!ctx) {
        return -1;
    }

    client->ssl = SSL_new(ctx);
    SSL_CTX_free(ctx);
    if (!client->ssl) {
        return -1;
    }

    client->read_bio = BIO_new(BIO_s_mem());
    client->write_bio = BIO_new(BIO_s_mem());
    if (!client->read_bio || !client->write_bio) {
        if (client->read_bio) {
            BIO_free(client->read_bio);
            client->read_bio = NULL;
        }
        if (client->write_bio) {
            BIO_free(client->write_bio);
            client->write_bio = NULL;
        }
        SSL_free(client->ssl);
        client->ssl = NULL;
        return -1;
    }

    SSL_set_bio(client->ssl, client->read_bio, client->write_bio);
    SSL_set_accept_state(client->ssl);

    process_tls_read(client);
    return 0;
}

/** @brief Process incoming TLS data — complete the handshake or decrypt
 * application data.
 *
 * If the TLS handshake is not yet complete, performs SSL_do_handshake() and
 * flushes the write BIO. If the handshake is complete, calls SSL_read() in
 * a loop to decrypt application data and feeds the decrypted data to the
 * llhttp parser (or WebSocket frame parser).
 *
 * @param client The client connection with pending TLS data in the read BIO. */
void
process_tls_read(csilk_client_t* client)
{
    int n = 0;
    if (!SSL_is_init_finished(client->ssl)) {
        int r = SSL_do_handshake(client->ssl);
        flush_tls_write(client);
        if (r <= 0) {
            int err = SSL_get_error(client->ssl, r);
            if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
                CSILK_LOG_E("TLS: Handshake error: %d", err);
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
            }
            return;
        }
        const unsigned char* alpn_data;
        unsigned int         alpn_len;
        SSL_get0_alpn_selected(client->ssl, &alpn_data, &alpn_len);
        if (alpn_data && alpn_len == 2 && strncmp((const char*)alpn_data, "h2", 2) == 0) {
            client->protocol = CSILK_PROTO_HTTP2;
            CSILK_LOG_D("TLS: ALPN negotiated HTTP/2");
            if (csilk_h2_init_session(client) != 0) {
                CSILK_LOG_E("TLS: Failed to initialize HTTP/2 session");
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
                return;
            }
        } else {
            client->protocol = CSILK_PROTO_HTTP1;
        }
        _csilk_conn_set_state(client, CSILK_CONN_READING);
    }

    while (1) {
        char stack_buf[4096];
        n = SSL_read(client->ssl, stack_buf, sizeof(stack_buf));
        if (n <= 0) {
            break;
        }

        char* buf = stack_buf;
        int   is_long_lived = (client->ctx.is_websocket || client->protocol == CSILK_PROTO_HTTP2);
        if (!is_long_lived) {
            if (!client->ctx.arena && client->owner_pool) {
                client->ctx.arena = pool_get_arena(client->owner_pool);
            }
            buf = csilk_arena_alloc(client->ctx.arena, (size_t)n);
            if (!buf) {
                CSILK_LOG_E("TLS: Failed to allocate read buffer in arena");
                if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                    csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
                }
                break;
            }
            memcpy(buf, stack_buf, (size_t)n);
        }

        if (client->ctx.is_websocket) {
            if (client->server && client->server->ws_parse_cb) {
                client->server->ws_parse_cb(&client->ctx, (const uint8_t*)buf, (size_t)n);
            }
        } else if (client->protocol == CSILK_PROTO_HTTP2) {
            if (csilk_h2_process_data(client, (const uint8_t*)buf, (size_t)n) != 0) {
                CSILK_LOG_E("TLS: HTTP/2 processing error");
                if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                    csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
                }
                break;
            }
        } else {
            client->in_read_execute = 1;
            enum llhttp_errno err = llhttp_execute(_csilk_client_parser(client), buf, (size_t)n);
            client->in_read_execute = 0;
            if (err == HPE_PAUSED) {
                const char* pos = llhttp_get_error_pos(_csilk_client_parser(client));
                if (pos && pos >= buf && (size_t)(pos - buf) <= (size_t)n) {
                    size_t consumed = (size_t)(pos - buf);
                    if (consumed < (size_t)n) {
                        _csilk_client_buffer_pipeline(client, buf + consumed, (size_t)n - consumed);
                    }
                }
            }
            if (err != HPE_OK && err != HPE_PAUSED && err != HPE_PAUSED_UPGRADE) {
                if (err == HPE_CLOSED_CONNECTION) {
                    llhttp_init(_csilk_client_parser(client),
                                HTTP_REQUEST,
                                _csilk_server_h1_settings(client->server));
                    _csilk_client_parser(client)->data = client;
                } else {
                    CSILK_LOG_E("TLS: Parse error: %s %s",
                                llhttp_errno_name(err),
                                _csilk_client_parser(client)->reason
                                    ? _csilk_client_parser(client)->reason
                                    : "unknown reason");
                    if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                        csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
                    }
                    break;
                }
            }
        }
    }

    if (n <= 0) {
        int err = SSL_get_error(client->ssl, n);
        if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE &&
            err != SSL_ERROR_ZERO_RETURN) {
            CSILK_LOG_E("TLS: Read error: %d", err);
            if (!csilk_io_is_closing((csilk_io_handle_t*)&client->handle)) {
                csilk_io_close((csilk_io_handle_t*)&client->handle, on_close);
            }
        }
    }

    if (client->pipeline_len > 0) {
        _csilk_client_drain_pipeline(client);
    }

    flush_tls_write(client);
}

/** @brief Flush buffered TLS encrypted data to the client socket.
 *
 * Reads encrypted data from the write BIO and sends it via I/O write
 * requests. Must be called after SSL_write() or SSL_do_handshake() to
 * ensure the encrypted output is actually transmitted.
 *
 * @param client The client connection whose write BIO should be drained. */
void
flush_tls_write(csilk_client_t* client)
{
    if (!client->primary_write_in_flight) {
        size_t pending = BIO_ctrl_pending(client->write_bio);
        if (pending > 0 && pending <= CSILK_PRIMARY_WRITE_BUF_SIZE) {
            int n = BIO_read(client->write_bio, client->primary_write_buf, (int)pending);
            if (n > 0) {
                csilk_io_write_t* req = &client->primary_write_req;
                req->data = NULL;
                client->primary_write_in_flight = 1;
                csilk_io_buf_t uv_buf =
                    csilk_io_buf_init(client->primary_write_buf, (unsigned int)n);
                _csilk_client_ref(client);
                _csilk_client_pending_io_inc(client);
                client->pending_writes++;
                int r =
                    csilk_io_write(req, (csilk_io_stream_t*)&client->handle, &uv_buf, 1, on_write);
                if (r < 0) {
                    if (client->pending_writes > 0) {
                        client->pending_writes--;
                    }
                    _csilk_client_pending_io_dec(client);
                    _csilk_client_unref(client);
                    client->primary_write_in_flight = 0;
                    return;
                }
            }
        }
    }

    char buf[16384];
    int  n;

    while ((n = BIO_read(client->write_bio, buf, sizeof(buf))) > 0) {
        csilk_io_write_t* req = malloc(sizeof(csilk_io_write_t));
        if (!req) {
            break;
        }

        char* data = malloc((size_t)n);
        if (!data) {
            free(req);
            break;
        }
        memcpy(data, buf, (size_t)n);

        csilk_io_buf_t uv_buf = csilk_io_buf_init(data, (unsigned int)n);
        req->data = data;
        _csilk_client_ref(client);
        _csilk_client_pending_io_inc(client);
        /* Track TLS writes like plain writes so close_after_write waits for
         * the encrypted bytes to leave the socket before closing. */
        client->pending_writes++;
        int r = csilk_io_write(req, (csilk_io_stream_t*)&client->handle, &uv_buf, 1, on_write);
        if (r < 0) {
            if (client->pending_writes > 0) {
                client->pending_writes--;
            }
            _csilk_client_pending_io_dec(client);
            _csilk_client_unref(client);
            free(data);
            free(req);
            break;
        }
    }
}

/* --- mTLS Peer Certificate Introspection --- */

const char*
csilk_ctx_get_tls_peer_cn(csilk_ctx_t* c)
{
    if (!c) {
        return NULL;
    }

    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (!client) {
        client = c->h2_stream_owner;
    }
    if (!client || !client->ssl) {
        return NULL;
    }
    if ((SSL_get_verify_mode(client->ssl) & SSL_VERIFY_PEER) == 0) {
        return NULL;
    }
    if (SSL_get_verify_result(client->ssl) != X509_V_OK) {
        return NULL;
    }

#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    X509* peer = SSL_get1_peer_certificate(client->ssl);
#else
    X509* peer = SSL_get_peer_certificate(client->ssl);
#endif
    if (!peer) {
        return NULL;
    }

    char*                  out = NULL;
    const X509_NAME*       subj = X509_get_subject_name(peer);
    int                    idx = subj ? X509_NAME_get_index_by_NID(subj, NID_commonName, -1) : -1;
    const X509_NAME_ENTRY* entry = (idx >= 0) ? X509_NAME_get_entry(subj, idx) : NULL;
    const ASN1_STRING*     asn1 = entry ? X509_NAME_ENTRY_get_data(entry) : NULL;
    unsigned char*         utf8 = NULL;
    int                    len = asn1 ? ASN1_STRING_to_UTF8(&utf8, asn1) : -1;

    if (len > 0 && utf8 && memchr(utf8, '\0', (size_t)len) == NULL) {
        csilk_arena_t* arena = csilk_ctx_get_arena(c);
        if (arena) {
            out = csilk_arena_alloc(arena, (size_t)len + 1U);
            if (out) {
                memcpy(out, utf8, (size_t)len);
                out[len] = '\0';
            }
        }
    }

    if (utf8) {
        OPENSSL_free(utf8);
    }
    X509_free(peer);
    return out;
}
