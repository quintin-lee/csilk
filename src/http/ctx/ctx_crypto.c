/**
 * @file ctx_crypto.c
 * @brief Context-aware crypto/cipher dispatch wrappers (HTTP layer).
 *
 * The base layer (src/base/crypto/) exposes driver-based dispatchers
 * (_csilk_*_with) that know nothing about csilk_ctx_t.  These thin wrappers
 * resolve the per-request crypto/cipher driver from the context and forward
 * to them, keeping the csilk_ctx_s layout out of the base layer.
 *
 * @copyright MIT License
 */

#include "internal/ctx_internal.h"
#include "internal/internal.h"

static inline const csilk_crypto_driver_t*
ctx_crypto_driver(const csilk_ctx_t* c)
{
    return c ? c->crypto_driver : NULL;
}

static inline csilk_cipher_driver_t*
ctx_cipher_driver(const csilk_ctx_t* c)
{
    return c ? c->cipher_driver : NULL;
}

CSILK_INTERNAL void
_csilk_hmac_sha256(csilk_ctx_t*   c,
                   const uint8_t* key,
                   size_t         key_len,
                   const uint8_t* data,
                   size_t         data_len,
                   uint8_t        out[32])
{
    _csilk_hmac_sha256_with(ctx_crypto_driver(c), key, key_len, data, data_len, out);
}

CSILK_INTERNAL void
_csilk_generate_uuid(csilk_ctx_t* c, char buf[37])
{
    _csilk_generate_uuid_with(ctx_crypto_driver(c), buf);
}

CSILK_INTERNAL int
_csilk_fill_random(csilk_ctx_t* c, void* out, size_t len)
{
    return _csilk_fill_random_with(ctx_crypto_driver(c), out, len);
}

CSILK_INTERNAL void
_csilk_sha1(csilk_ctx_t* c, const uint8_t* data, size_t len, uint8_t out[20])
{
    _csilk_sha1_with(ctx_crypto_driver(c), data, len, out);
}

CSILK_INTERNAL void
_csilk_bcrypt_hash(csilk_ctx_t* c, const char* password, size_t len, int cost, char hash[62])
{
    _csilk_bcrypt_hash_with(ctx_crypto_driver(c), password, len, cost, hash);
}

CSILK_INTERNAL int
_csilk_symmetric_encrypt(csilk_ctx_t*   c,
                         const uint8_t* key,
                         size_t         key_len,
                         const uint8_t* plaintext,
                         size_t         plaintext_len,
                         const uint8_t* iv,
                         size_t         iv_len,
                         uint8_t*       ciphertext,
                         size_t*        ciphertext_len,
                         uint8_t*       tag,
                         size_t         tag_len)
{
    return _csilk_symmetric_encrypt_with(ctx_cipher_driver(c),
                                         key,
                                         key_len,
                                         plaintext,
                                         plaintext_len,
                                         iv,
                                         iv_len,
                                         ciphertext,
                                         ciphertext_len,
                                         tag,
                                         tag_len);
}

CSILK_INTERNAL int
_csilk_symmetric_decrypt(csilk_ctx_t*   c,
                         const uint8_t* key,
                         size_t         key_len,
                         const uint8_t* ciphertext,
                         size_t         ciphertext_len,
                         const uint8_t* iv,
                         size_t         iv_len,
                         const uint8_t* tag,
                         size_t         tag_len,
                         uint8_t*       plaintext,
                         size_t*        plaintext_len)
{
    return _csilk_symmetric_decrypt_with(ctx_cipher_driver(c),
                                         key,
                                         key_len,
                                         ciphertext,
                                         ciphertext_len,
                                         iv,
                                         iv_len,
                                         tag,
                                         tag_len,
                                         plaintext,
                                         plaintext_len);
}

CSILK_INTERNAL int
_csilk_generate_keypair(
    csilk_ctx_t* c, char* public_key, size_t* pub_len, char* private_key, size_t* priv_len)
{
    return _csilk_generate_keypair_with(
        ctx_cipher_driver(c), public_key, pub_len, private_key, priv_len);
}

CSILK_INTERNAL int
_csilk_asymmetric_encrypt(csilk_ctx_t*   c,
                          const char*    public_key,
                          size_t         pub_len,
                          const uint8_t* plaintext,
                          size_t         plaintext_len,
                          uint8_t*       ciphertext,
                          size_t*        ciphertext_len)
{
    return _csilk_asymmetric_encrypt_with(ctx_cipher_driver(c),
                                          public_key,
                                          pub_len,
                                          plaintext,
                                          plaintext_len,
                                          ciphertext,
                                          ciphertext_len);
}

CSILK_INTERNAL int
_csilk_asymmetric_decrypt(csilk_ctx_t*   c,
                          const char*    private_key,
                          size_t         priv_len,
                          const uint8_t* ciphertext,
                          size_t         ciphertext_len,
                          uint8_t*       plaintext,
                          size_t*        plaintext_len)
{
    return _csilk_asymmetric_decrypt_with(ctx_cipher_driver(c),
                                          private_key,
                                          priv_len,
                                          ciphertext,
                                          ciphertext_len,
                                          plaintext,
                                          plaintext_len);
}

CSILK_INTERNAL int
_csilk_sign(csilk_ctx_t*   c,
            const char*    private_key,
            size_t         priv_len,
            const uint8_t* data,
            size_t         data_len,
            uint8_t*       signature,
            size_t*        sig_len)
{
    return _csilk_sign_with(
        ctx_cipher_driver(c), private_key, priv_len, data, data_len, signature, sig_len);
}

CSILK_INTERNAL int
_csilk_verify(csilk_ctx_t*   c,
              const char*    public_key,
              size_t         pub_len,
              const uint8_t* data,
              size_t         data_len,
              const uint8_t* signature,
              size_t         sig_len)
{
    return _csilk_verify_with(
        ctx_cipher_driver(c), public_key, pub_len, data, data_len, signature, sig_len);
}

CSILK_INTERNAL int
_csilk_jwt_sign(csilk_ctx_t*    c,
                const char*     key,
                size_t          key_len,
                const uint8_t*  data,
                size_t          data_len,
                uint8_t*        signature,
                size_t*         sig_len,
                csilk_jwt_alg_t algorithm)
{
    return _csilk_jwt_sign_with(
        ctx_cipher_driver(c), key, key_len, data, data_len, signature, sig_len, algorithm);
}

CSILK_INTERNAL int
_csilk_jwt_verify(csilk_ctx_t*    c,
                  const char*     key,
                  size_t          key_len,
                  const uint8_t*  data,
                  size_t          data_len,
                  const uint8_t*  signature,
                  size_t          sig_len,
                  csilk_jwt_alg_t algorithm)
{
    return _csilk_jwt_verify_with(
        ctx_cipher_driver(c), key, key_len, data, data_len, signature, sig_len, algorithm);
}

/* ------------------------------------------------------------------------
 * Public ctx crypto facades (SOVERSION 5, sv5 C7b).
 *
 * The T2 middleware JWT implementation moved out of T1 Web Core but still
 * needs pluggable-driver crypto dispatch (C4 Option A: the driver VFT is
 * the sole dispatch path).  These public wrappers keep that coupling on
 * the T1 side; every new export carries this convergence note per the
 * New-API rule (docs/dev/gates.md).
 * ------------------------------------------------------------------------ */

void
csilk_ctx_hmac_sha256(csilk_ctx_t*   c,
                      const uint8_t* key,
                      size_t         key_len,
                      const uint8_t* data,
                      size_t         data_len,
                      uint8_t        out[32])
{
    _csilk_hmac_sha256(c, key, key_len, data, data_len, out);
}

int
csilk_ctx_jwt_sign(csilk_ctx_t*    c,
                   const char*     key,
                   size_t          key_len,
                   const uint8_t*  data,
                   size_t          data_len,
                   uint8_t*        signature,
                   size_t*         sig_len,
                   csilk_jwt_alg_t algorithm)
{
    return _csilk_jwt_sign(c, key, key_len, data, data_len, signature, sig_len, algorithm);
}

int
csilk_ctx_jwt_verify(csilk_ctx_t*    c,
                     const char*     key,
                     size_t          key_len,
                     const uint8_t*  data,
                     size_t          data_len,
                     const uint8_t*  signature,
                     size_t          sig_len,
                     csilk_jwt_alg_t algorithm)
{
    return _csilk_jwt_verify(c, key, key_len, data, data_len, signature, sig_len, algorithm);
}
