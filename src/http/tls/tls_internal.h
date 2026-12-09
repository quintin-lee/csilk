#pragma once
/**
 * @file tls_internal.h
 * @brief Private declarations shared across TLS translation units (tls.c, tls_reload.c).
 * @copyright MIT License
 */

#include <openssl/ssl.h>

#include "internal/internal.h"

CSILK_INTERNAL int _csilk_tls_alpn_select_cb(SSL*                  ssl,
                                             const unsigned char** out,
                                             unsigned char*        outlen,
                                             const unsigned char*  in,
                                             unsigned int          inlen,
                                             void*                 arg);
