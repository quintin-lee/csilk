/**
 * @file tls.c
 * @brief TLS/SSL handshake, BIO-pair encryption/decryption, and ALPN.
 *
 * Implements OpenSSL integration: SSL_CTX creation, per-client TLS session
 * setup, memory-BIO encrypted I/O, and ALPN protocol negotiation (HTTP/1.1
 * vs HTTP/2).
 * @copyright MIT License
 */

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http/h1/http1_internal.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"
#include "csilk/core/http/h2.h"
#include "internal/srv_impl.h"

/* --- ALPN Selection --- */

/** @brief OpenSSL ALPN selection callback.
 *
 * Negotiates the application-layer protocol during a TLS handshake.
 * Currently advertises both HTTP/2 ("h2") and HTTP/1.1 ("http/1.1")
 * and lets the client decide via SSL_select_next_proto().  The
 * advertised list order gives preference to h2 for future-proofing;
 * at present the server fully supports only HTTP/1.1.
 *
 * @param ssl    The SSL session (unused).
 * @param out    On success, set to point at the selected protocol string.
 * @param outlen On success, set to the length of the selected protocol.
 * @param in     Client-offered protocols (TLV format).
 * @param inlen  Length of the client-offered list.
 * @param arg    User-supplied argument (unused).
 * @return SSL_TLSEXT_ERR_OK on successful negotiation,
 *         SSL_TLSEXT_ERR_NOACK if no common protocol was found. */
static int
alpn_select_cb(SSL*                  ssl,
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

/* --- TLS Init / Cleanup --- */

/** @brief Initialize the server's TLS/SSL context using OpenSSL.
 *
 * Loads error strings, initializes SSL algorithms, creates a TLS server
 * method context, loads the certificate chain and private key from the
 * configured file paths, optionally loads a CA file, and optionally enables
 * peer verification. On any failure, the SSL context is freed and set to
 * NULL (TLS is effectively disabled).
 *
 * @param s The server instance (config must have tls_cert_file and
 *          tls_key_file set if enable_tls is true). */
void
init_tls(csilk_server_t* s)
{
    SSL_load_error_strings();
    OpenSSL_add_ssl_algorithms();

    const SSL_METHOD* method = TLS_server_method();
    s->ssl_ctx = SSL_CTX_new(method);
    if (!s->ssl_ctx) {
        ERR_print_errors_fp(stderr);
        return;
    }

    /* Restrict to TLS 1.2+ and configure strong cipher suites */
    SSL_CTX_set_min_proto_version(s->ssl_ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(s->ssl_ctx, TLS1_3_VERSION);
    SSL_CTX_set_cipher_list(s->ssl_ctx,
                            "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
                            "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
                            "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305:"
                            "DHE-RSA-AES128-GCM-SHA256:DHE-RSA-AES256-GCM-SHA384");

    SSL_CTX_set_alpn_select_cb(s->ssl_ctx, alpn_select_cb, NULL);

    if (s->config.tls_cert_file && s->config.tls_key_file) {
        if (SSL_CTX_use_certificate_chain_file(s->ssl_ctx, s->config.tls_cert_file) <= 0) {
            ERR_print_errors_fp(stderr);
            goto fail;
        }
        if (SSL_CTX_use_PrivateKey_file(s->ssl_ctx, s->config.tls_key_file, SSL_FILETYPE_PEM) <=
            0) {
            ERR_print_errors_fp(stderr);
            goto fail;
        }
    } else {
        CSILK_LOG_E("TLS: TLS enabled but cert/key files missing");
        goto fail;
    }

    if (s->config.tls_ca_file) {
        if (SSL_CTX_load_verify_locations(s->ssl_ctx, s->config.tls_ca_file, NULL) <= 0) {
            ERR_print_errors_fp(stderr);
        }
    }

    if (s->config.tls_verify_peer) {
        SSL_CTX_set_verify(s->ssl_ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
    }

    return;

fail:
    SSL_CTX_free(s->ssl_ctx);
    s->ssl_ctx = NULL;
}

/** @brief Clean up the server's TLS/SSL context and global SSL state.
 *
 * Frees the SSL_CTX and calls EVP_cleanup() for OpenSSL global cleanup.
 *
 * @param s The server instance (may have ssl_ctx == NULL). */
void
cleanup_tls(csilk_server_t* s)
{
    if (s->ssl_ctx) {
        SSL_CTX_free(s->ssl_ctx);
        s->ssl_ctx = NULL;
    }
    EVP_cleanup();
}

/* --- Per-client TLS --- */

/** @brief Set up TLS for an individual client connection.
 *
 * Creates a new SSL session from the server's SSL_CTX, initializes memory
 * BIOs for reading and writing encrypted data, and starts the TLS handshake
 * by calling process_tls_read().
 *
 * @param client The client connection to set up TLS on.
 * @return 0 on success, -1 if SSL session creation or BIO setup fails. */
int
setup_client_tls(csilk_client_t* client)
{
    client->ssl = SSL_new(client->server->ssl_ctx);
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
    char buf[4096];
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
