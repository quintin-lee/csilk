#pragma once
/**
 * @file crypto_dispatch.h
 * @brief Internal crypto/cipher dispatch stubs and helpers.
 *
 * Weak-symbol stubs that route cryptographic operations through the server's
 * crypto/cipher driver if one is installed, or fall back to built-in
 * software implementations.  Also provides internal I/O and client accessor
 * helpers used by protocol implementations.
 * @copyright MIT License
 */

#include <stddef.h>
#include <stdint.h>
#include "csilk/core/types.h"
#include "csilk/crypto/crypto.h"
#include "csilk/drivers/cipher.h"

/* Forward declaration — avoids pulling the entire public API via csilk.h. */
typedef struct csilk_ctx_s csilk_ctx_t;

/* ---------------------------------------------------------------------------
 * Driver-based dispatchers (base layer, src/base/crypto/).
 *
 * These know nothing about csilk_ctx_t: callers pass the driver explicitly
 * (NULL selects the built-in implementation).  The ctx-based _csilk_*()
 * wrappers declared further below live in the HTTP layer
 * (src/http/ctx/ctx_crypto.c) and simply forward c->crypto_driver /
 * c->cipher_driver.
 * ------------------------------------------------------------------------- */
CSILK_INTERNAL void _csilk_hmac_sha256_with(const csilk_crypto_driver_t* d,
                                            const uint8_t*               key,
                                            size_t                       key_len,
                                            const uint8_t*               data,
                                            size_t                       data_len,
                                            uint8_t                      out[32]);
CSILK_INTERNAL void _csilk_generate_uuid_with(const csilk_crypto_driver_t* d, char buf[37]);
CSILK_INTERNAL int  _csilk_fill_random_with(const csilk_crypto_driver_t* d, void* out, size_t len);
CSILK_INTERNAL void
_csilk_sha1_with(const csilk_crypto_driver_t* d, const uint8_t* data, size_t len, uint8_t out[20]);
CSILK_INTERNAL void _csilk_bcrypt_hash_with(
    const csilk_crypto_driver_t* d, const char* password, size_t len, int cost, char hash[62]);
/* Built-in bcrypt implementation (T1 fallback; former public csilk_bcrypt_*
 * exports internalized at SOVERSION 5). */
CSILK_INTERNAL void
_csilk_bcrypt_hash_impl(const char* password, size_t len, int cost, char hash[62]);
CSILK_INTERNAL int _csilk_bcrypt_verify_impl(const char* password, size_t len, const char* hash);

CSILK_INTERNAL int _csilk_symmetric_encrypt_with(csilk_cipher_driver_t* d,
                                                 const uint8_t*         key,
                                                 size_t                 key_len,
                                                 const uint8_t*         plaintext,
                                                 size_t                 plaintext_len,
                                                 const uint8_t*         iv,
                                                 size_t                 iv_len,
                                                 uint8_t*               ciphertext,
                                                 size_t*                ciphertext_len,
                                                 uint8_t*               tag,
                                                 size_t                 tag_len);
CSILK_INTERNAL int _csilk_symmetric_decrypt_with(csilk_cipher_driver_t* d,
                                                 const uint8_t*         key,
                                                 size_t                 key_len,
                                                 const uint8_t*         ciphertext,
                                                 size_t                 ciphertext_len,
                                                 const uint8_t*         iv,
                                                 size_t                 iv_len,
                                                 const uint8_t*         tag,
                                                 size_t                 tag_len,
                                                 uint8_t*               plaintext,
                                                 size_t*                plaintext_len);
CSILK_INTERNAL int _csilk_generate_keypair_with(csilk_cipher_driver_t* d,
                                                char*                  public_key,
                                                size_t*                pub_len,
                                                char*                  private_key,
                                                size_t*                priv_len);
CSILK_INTERNAL int _csilk_asymmetric_encrypt_with(csilk_cipher_driver_t* d,
                                                  const char*            public_key,
                                                  size_t                 pub_len,
                                                  const uint8_t*         plaintext,
                                                  size_t                 plaintext_len,
                                                  uint8_t*               ciphertext,
                                                  size_t*                ciphertext_len);
CSILK_INTERNAL int _csilk_asymmetric_decrypt_with(csilk_cipher_driver_t* d,
                                                  const char*            private_key,
                                                  size_t                 priv_len,
                                                  const uint8_t*         ciphertext,
                                                  size_t                 ciphertext_len,
                                                  uint8_t*               plaintext,
                                                  size_t*                plaintext_len);
CSILK_INTERNAL int _csilk_sign_with(csilk_cipher_driver_t* d,
                                    const char*            private_key,
                                    size_t                 priv_len,
                                    const uint8_t*         data,
                                    size_t                 data_len,
                                    uint8_t*               signature,
                                    size_t*                sig_len);
CSILK_INTERNAL int _csilk_verify_with(csilk_cipher_driver_t* d,
                                      const char*            public_key,
                                      size_t                 pub_len,
                                      const uint8_t*         data,
                                      size_t                 data_len,
                                      const uint8_t*         signature,
                                      size_t                 sig_len);
CSILK_INTERNAL int _csilk_jwt_sign_with(csilk_cipher_driver_t* d,
                                        const char*            key,
                                        size_t                 key_len,
                                        const uint8_t*         data,
                                        size_t                 data_len,
                                        uint8_t*               signature,
                                        size_t*                sig_len,
                                        csilk_jwt_alg_t        algorithm);
CSILK_INTERNAL int _csilk_jwt_verify_with(csilk_cipher_driver_t* d,
                                          const char*            key,
                                          size_t                 key_len,
                                          const uint8_t*         data,
                                          size_t                 data_len,
                                          const uint8_t*         signature,
                                          size_t                 sig_len,
                                          csilk_jwt_alg_t        algorithm);

/* ---------------------------------------------------------------------------
 * Context-based wrappers and connection helpers (HTTP layer).
 * ------------------------------------------------------------------------- */

/**
 * @brief Internal: Trigger the response send path.
 *
 * Weak symbol so that tests or custom builds can override it.  Called
 * when an async handler finishes and the response should be flushed.
 *
 * @param c  Request context.
 */
CSILK_INTERNAL void _csilk_send_response(csilk_ctx_t* c);

/**
 * @brief Internal: Send data through the appropriate I/O path.
 *
 * Routes data through the TLS wrapper if TLS is enabled, or writes directly
 * to the TCP socket otherwise.
 *
 * @param c    Request context.
 * @param data Bytes to send.
 * @param len  Number of bytes to send.
 */
CSILK_INTERNAL void _csilk_send_data(csilk_ctx_t* c, const uint8_t* data, size_t len);

/**
 * @brief Internal: Compute HMAC-SHA256 using the server's crypto driver (if
 * set) or the built-in software implementation.
 *
 * @param c        Request context (for driver lookup).
 * @param key      HMAC key.
 * @param key_len  Key length.
 * @param data     Input data.
 * @param data_len Input length.
 * @param[out] out 32-byte HMAC output.
 */
CSILK_INTERNAL void _csilk_hmac_sha256(csilk_ctx_t*   c,
                                       const uint8_t* key,
                                       size_t         key_len,
                                       const uint8_t* data,
                                       size_t         data_len,
                                       uint8_t        out[32]);

/**
 * @brief Internal: Generate a random UUID v4 string using the crypto driver
 * (if set) or the built-in /dev/urandom-based implementation.
 *
 * @param c   Request context (for driver lookup).
 * @param[out] buf  Output buffer of at least 37 bytes.  Receives a
 *                  NUL-terminated UUID string (e.g.,
 *                  "f81d4fae-7dec-11d0-a765-00a0c91e6bf6").
 */
CSILK_INTERNAL void _csilk_generate_uuid(csilk_ctx_t* c, char buf[37]);

/**
 * @brief Internal: Fill a buffer with cryptographically secure random bytes
 * using the crypto driver (if set) or the built-in implementation.
 *
 * @param c    Request context (for driver lookup, may be NULL).
 * @param out  Buffer to fill.
 * @param len  Number of bytes to generate.
 * @return 0 on success, -1 on failure.
 */
CSILK_INTERNAL int _csilk_fill_random(csilk_ctx_t* c, void* out, size_t len);

/**
 * @brief Internal: Compute SHA-1 of @p data using the crypto driver or the
 * built-in implementation.
 * @param c        Request context (for driver lookup).
 * @param data     Input data.
 * @param len      Input length.
 * @param[out] out 20-byte SHA-1 output.
 */
CSILK_INTERNAL void _csilk_sha1(csilk_ctx_t* c, const uint8_t* data, size_t len, uint8_t out[20]);

/**
 * @brief Internal: Compute a bcrypt hash of @p password.
 * @param c        Request context (for driver lookup).
 * @param password Password bytes.
 * @param len      Password length.
 * @param cost     bcrypt cost factor (work factor).
 * @param[out] hash 62-byte buffer receiving the NUL-terminated hash.
 */
CSILK_INTERNAL void
_csilk_bcrypt_hash(csilk_ctx_t* c, const char* password, size_t len, int cost, char hash[62]);

/** @brief Get the internal client connection object.
 *
 * Opaque pointer used by protocol implementations (WebSocket, SSE).
 *
 * @param c  Request context.
 * @return Internal client handle. */
CSILK_INTERNAL void* _csilk_get_internal_client(csilk_ctx_t* c);

/** @brief Set the internal client connection object.
 *
 * @param c       Request context.
 * @param client  Pointer to csilk_client_t (or mock marker). */
CSILK_INTERNAL void _csilk_set_internal_client(csilk_ctx_t* c, void* client);

/**
 * @brief Internal: Symmetric encrypt using the context's cipher driver
 * or the built-in OpenSSL AES-256-GCM implementation.
 *
 * @param c              Request context (for driver lookup, may be NULL).
 * @param key            Encryption key (must be 32 bytes for AES-256).
 * @param key_len        Key length.
 * @param plaintext      Data to encrypt.
 * @param plaintext_len  Plaintext length.
 * @param iv             12-byte initialisation vector (nonce).
 * @param iv_len         IV length (must be 12 for GCM).
 * @param[out] ciphertext  Output buffer (must be at least plaintext_len bytes).
 * @param[in,out] ciphertext_len  In: capacity, Out: actual ciphertext length.
 * @param[out] tag       16-byte authentication tag buffer.
 * @param tag_len        Tag buffer size (must be 16).
 * @return 0 on success, -1 on failure.
 */
CSILK_INTERNAL int _csilk_symmetric_encrypt(csilk_ctx_t*   c,
                                            const uint8_t* key,
                                            size_t         key_len,
                                            const uint8_t* plaintext,
                                            size_t         plaintext_len,
                                            const uint8_t* iv,
                                            size_t         iv_len,
                                            uint8_t*       ciphertext,
                                            size_t*        ciphertext_len,
                                            uint8_t*       tag,
                                            size_t         tag_len);

/**
 * @brief Internal: Symmetric decrypt using the context's cipher driver
 * or the built-in OpenSSL AES-256-GCM implementation.
 *
 * @param c              Request context (for driver lookup, may be NULL).
 * @param key            Decryption key (must be 32 bytes for AES-256).
 * @param key_len        Key length.
 * @param ciphertext     Data to decrypt.
 * @param ciphertext_len Ciphertext length.
 * @param iv             12-byte initialisation vector (nonce).
 * @param iv_len         IV length (must be 12 for GCM).
 * @param tag            16-byte authentication tag.
 * @param tag_len        Tag length (must be 16).
 * @param[out] plaintext   Output buffer (must be at least ciphertext_len
 * bytes).
 * @param[in,out] plaintext_len  In: capacity, Out: actual plaintext length.
 * @return 0 on success, -1 on failure (including tag mismatch).
 */
CSILK_INTERNAL int _csilk_symmetric_decrypt(csilk_ctx_t*   c,
                                            const uint8_t* key,
                                            size_t         key_len,
                                            const uint8_t* ciphertext,
                                            size_t         ciphertext_len,
                                            const uint8_t* iv,
                                            size_t         iv_len,
                                            const uint8_t* tag,
                                            size_t         tag_len,
                                            uint8_t*       plaintext,
                                            size_t*        plaintext_len);

/**
 * @brief Internal: Generate an RSA-2048 key pair using the context's cipher
 * driver or the built-in OpenSSL implementation.
 *
 * Keys are output as PEM-encoded strings.
 *
 * @param c            Request context (for driver lookup, may be NULL).
 * @param[out] public_key   PEM public key buffer.
 * @param[in,out] pub_len   In: capacity, Out: actual PEM length (incl. NUL).
 * @param[out] private_key  PEM private key buffer.
 * @param[in,out] priv_len  In: capacity, Out: actual PEM length (incl. NUL).
 * @return 0 on success, -1 on failure.
 */
CSILK_INTERNAL int _csilk_generate_keypair(
    csilk_ctx_t* c, char* public_key, size_t* pub_len, char* private_key, size_t* priv_len);

/**
 * @brief Internal: Asymmetric encrypt using the context's cipher driver
 * or the built-in OpenSSL RSA-OAEP implementation.
 *
 * @param c              Request context (for driver lookup, may be NULL).
 * @param public_key     PEM-encoded RSA public key.
 * @param pub_len        Public key length.
 * @param plaintext      Data to encrypt (max ~190 bytes for RSA-2048).
 * @param plaintext_len  Plaintext length.
 * @param[out] ciphertext  256-byte output buffer.
 * @param[in,out] ciphertext_len  In: capacity, Out: actual length.
 * @return 0 on success, -1 on failure.
 */
CSILK_INTERNAL int _csilk_asymmetric_encrypt(csilk_ctx_t*   c,
                                             const char*    public_key,
                                             size_t         pub_len,
                                             const uint8_t* plaintext,
                                             size_t         plaintext_len,
                                             uint8_t*       ciphertext,
                                             size_t*        ciphertext_len);

/**
 * @brief Internal: Asymmetric decrypt using the context's cipher driver
 * or the built-in OpenSSL RSA-OAEP implementation.
 *
 * @param c              Request context (for driver lookup, may be NULL).
 * @param private_key    PEM-encoded RSA private key.
 * @param priv_len       Private key length.
 * @param ciphertext     Data to decrypt (typically 256 bytes for RSA-2048).
 * @param ciphertext_len Ciphertext length.
 * @param[out] plaintext   Output buffer.
 * @param[in,out] plaintext_len  In: capacity, Out: actual length.
 * @return 0 on success, -1 on failure.
 */
CSILK_INTERNAL int _csilk_asymmetric_decrypt(csilk_ctx_t*   c,
                                             const char*    private_key,
                                             size_t         priv_len,
                                             const uint8_t* ciphertext,
                                             size_t         ciphertext_len,
                                             uint8_t*       plaintext,
                                             size_t*        plaintext_len);

/**
 * @brief Internal: Sign data using the context's cipher driver
 * or the built-in OpenSSL RSA-PSS implementation.
 *
 * @param c            Request context (for driver lookup, may be NULL).
 * @param private_key  PEM-encoded RSA private key.
 * @param priv_len     Private key length.
 * @param data         Data to sign.
 * @param data_len     Data length.
 * @param[out] signature  256-byte signature buffer.
 * @param[in,out] sig_len  In: capacity, Out: actual signature length.
 * @return 0 on success, -1 on failure.
 */
CSILK_INTERNAL int _csilk_sign(csilk_ctx_t*   c,
                               const char*    private_key,
                               size_t         priv_len,
                               const uint8_t* data,
                               size_t         data_len,
                               uint8_t*       signature,
                               size_t*        sig_len);

/**
 * @brief Internal: Verify a signature using the context's cipher driver
 * or the built-in OpenSSL RSA-PSS implementation.
 *
 * @param c           Request context (for driver lookup, may be NULL).
 * @param public_key  PEM-encoded RSA public key.
 * @param pub_len     Public key length.
 * @param data        Original signed data.
 * @param data_len    Data length.
 * @param signature   Signature to verify.
 * @param sig_len     Signature length.
 * @return 0 on valid signature, -1 on invalid or error.
 */
CSILK_INTERNAL int _csilk_verify(csilk_ctx_t*   c,
                                 const char*    public_key,
                                 size_t         pub_len,
                                 const uint8_t* data,
                                 size_t         data_len,
                                 const uint8_t* signature,
                                 size_t         sig_len);

/**
 * @brief Internal: Sign data producing a JWT using the context's cipher
 * driver or the built-in implementation.
 * @param c            Request context (for driver lookup, may be NULL).
 * @param key          Signing key.
 * @param key_len      Key length.
 * @param data         Data to sign.
 * @param data_len     Data length.
 * @param[out] signature  Output signature buffer.
 * @param[in,out] sig_len  In: capacity, Out: actual signature length.
 * @param algorithm    JWT algorithm selector.
 * @return 0 on success, -1 on failure.
 */
CSILK_INTERNAL int _csilk_jwt_sign(csilk_ctx_t*    c,
                                   const char*     key,
                                   size_t          key_len,
                                   const uint8_t*  data,
                                   size_t          data_len,
                                   uint8_t*        signature,
                                   size_t*         sig_len,
                                   csilk_jwt_alg_t algorithm);

/**
 * @brief Internal: Verify a JWT signature using the context's cipher
 * driver or the built-in implementation.
 * @param c            Request context (for driver lookup, may be NULL).
 * @param key          Verification key.
 * @param key_len      Key length.
 * @param data         Original signed data.
 * @param data_len     Data length.
 * @param signature    Signature to verify.
 * @param sig_len      Signature length.
 * @param algorithm    JWT algorithm selector.
 * @return 0 on valid signature, -1 on invalid or error.
 */
CSILK_INTERNAL int _csilk_jwt_verify(csilk_ctx_t*    c,
                                     const char*     key,
                                     size_t          key_len,
                                     const uint8_t*  data,
                                     size_t          data_len,
                                     const uint8_t*  signature,
                                     size_t          sig_len,
                                     csilk_jwt_alg_t algorithm);
