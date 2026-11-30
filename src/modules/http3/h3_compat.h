#pragma once
/**
 * @file h3_compat.h
 * @brief Single include point for HTTP/3's optional QUIC/TLS dependencies.
 *
 * The OpenSSL capability check (SSL_set_quic_tls_cbs requires OpenSSL >= 3.5)
 * is performed at configure time in cmake/dependencies.cmake, which decides
 * whether to define CSILK_HAS_NGTCP2. Source files therefore only need this
 * guard plus the headers below; no OpenSSL version comparison is duplicated
 * across translation units.
 *
 * @copyright MIT License
 */

#ifdef CSILK_HAS_NGTCP2
#include <nghttp3/nghttp3.h>
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#endif /* CSILK_HAS_NGTCP2 */
