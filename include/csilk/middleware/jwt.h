#pragma once
/**
 * @file jwt.h
 * @brief JWT middleware & token helpers (T2 middleware module).
 *
 * Moved out of T1 Web Core at SOVERSION 5 (sv5 C7b); now exported by
 * libcsilk-middleware and guarded by CSILK_HAS_MIDDLEWARE in the umbrella
 * header.  Types (csilk_jwt_alg_t, csilk_jwt_options_t, ...) remain in the
 * T1 public header csilk/crypto/crypto.h; crypto dispatch goes through the
 * public T1 facades csilk_ctx_{hmac_sha256,jwt_sign,jwt_verify}.
 *
 * @copyright MIT License
 */

#include <stddef.h>
#include <stdint.h>

#include "csilk/core/ctx/context.h"
#include "csilk/core/json/json.h"
#include "csilk/crypto/crypto.h"

/**
 * @brief JWT authentication middleware.
 *
 * Extracts the Bearer token from the Authorization header, verifies it,
 * and stores the decoded payload in the context under the key "jwt_payload".
 * If the token is missing or invalid, responds with 401 Unauthorized and
 * aborts the chain.
 *
 * @param c      The request context.
 * @param secret Secret key for token verification.
 */
void csilk_jwt_middleware(csilk_ctx_t* c, const char* secret);

/* --- JWT Generation and Verification --- */

/**
 * @brief Generate a signed JWT token (HS256).
 *
 * Creates a three-part JWT (header.payload.signature) using HMAC-SHA256.
 * The @p payload is used as-is for the claims.
 *
 * @param c       Request context (for crypto-driver access).
 * @param payload cJSON object containing JWT claims (e.g., {"sub":"123"}).
 *                Not modified; ownership stays with caller.
 * @param secret  Secret key string for HMAC signing.
 * @return A heap-allocated JWT string (caller must free), or NULL on failure.
 */
char* csilk_jwt_generate(csilk_ctx_t* c, csilk_json_t* payload, const char* secret);

/**
 * @brief Verify a JWT token and extract its payload.
 *
 * Validates the signature (HMAC-SHA256), checks the "exp" claim if present,
 * and returns the parsed payload.
 *
 * @param c      Request context (for crypto-driver access).
 * @param token  The JWT string to verify.
 * @param secret Secret key for HMAC verification.
 * @return A heap-allocated cJSON object with the payload claims, or NULL if
 *         the token is invalid or expired.  Caller must free with cJSON_Delete.
 */
csilk_json_t* csilk_jwt_verify(csilk_ctx_t* c, const char* token, const char* secret);

/* --- Extended JWT API (RS256, ES256 support) --- */

/** @brief Generate a signed JWT with an explicit algorithm.
 *  @param c         Request context (for crypto-driver access).
 *  @param payload   cJSON claims object (not modified; caller retains ownership).
 *  @param key       Signing key (HMAC secret or PEM private key).
 *  @param key_len   Length of @p key in bytes.
 *  @param algorithm JWT algorithm (CSILK_JWT_HS256, CSILK_JWT_RS256, etc.).
 *  @return Heap-allocated JWT string (caller must free), or NULL on failure. */
char* csilk_jwt_generate_ex(csilk_ctx_t*    c,
                            csilk_json_t*   payload,
                            const char*     key,
                            size_t          key_len,
                            csilk_jwt_alg_t algorithm);
/** @brief Verify a JWT with an explicit algorithm.
 *  @param c         Request context.
 *  @param token     The JWT string to verify.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param algorithm Expected JWT algorithm.
 *  @return Heap-allocated cJSON payload (caller must cJSON_Delete), or NULL if invalid/expired. */
csilk_json_t* csilk_jwt_verify_ex(
    csilk_ctx_t* c, const char* token, const char* key, size_t key_len, csilk_jwt_alg_t algorithm);

/** @brief Verify a JWT with configurable validation options (algorithm, require_exp policy, leeway).
 *  @param c         Request context.
 *  @param token     The JWT string to verify.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Validation options struct (may be NULL for defaults).
 *  @return Heap-allocated cJSON payload (caller frees), or NULL on verification failure. */
csilk_json_t* csilk_jwt_verify_options(csilk_ctx_t*               c,
                                       const char*                token,
                                       const char*                key,
                                       size_t                     key_len,
                                       const csilk_jwt_options_t* options);

/** @brief JWT middleware with explicit algorithm support (RS256, ES256).
 *  @param c         Request context.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param algorithm Expected JWT algorithm. */
void
csilk_jwt_middleware_ex(csilk_ctx_t* c, const char* key, size_t key_len, csilk_jwt_alg_t algorithm);

/** @brief JWT middleware with configurable validation policy (e.g., CSILK_JWT_REQUIRE_EXP).
 *  @param c         Request context.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Validation options struct (may be NULL for defaults). */
void csilk_jwt_middleware_options(csilk_ctx_t*               c,
                                  const char*                key,
                                  size_t                     key_len,
                                  const csilk_jwt_options_t* options);

/** @brief Verify a JWT with issuer/audience validation (see csilk_jwt_options_ext_t).
 *  @param c         Request context.
 *  @param token     The JWT string to verify.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Extended validation options (must not be NULL).
 *  @return Heap-allocated cJSON payload (caller frees), or NULL on failure. */
csilk_json_t* csilk_jwt_verify_options_ext(csilk_ctx_t*                   c,
                                           const char*                    token,
                                           const char*                    key,
                                           size_t                         key_len,
                                           const csilk_jwt_options_ext_t* options);

/** @brief JWT middleware with issuer/audience validation.
 *  @param c         Request context.
 *  @param key       Verification key (HMAC secret or PEM public key).
 *  @param key_len   Length of @p key in bytes.
 *  @param options   Extended validation options (must not be NULL). */
void csilk_jwt_middleware_options_ext(csilk_ctx_t*                   c,
                                      const char*                    key,
                                      size_t                         key_len,
                                      const csilk_jwt_options_ext_t* options);

/* --- JWT Payload Accessors --- */
/** @brief Get the JWT payload as a raw JSON string.
 *  @param c  Request context (after successful JWT verification).
 *  @return Heap-allocated JSON string of the payload (caller must free), or NULL. */
char* csilk_ctx_get_jwt_payload_json(csilk_ctx_t* c);
/** @brief Free the cached JWT payload string.
 *  @param c  Request context. */
void csilk_ctx_cleanup_jwt_payload(csilk_ctx_t* c);
/** @brief Generate a JWT from a raw JSON payload string.
 *  @param c             Request context.
 *  @param payload_json  NUL-terminated JSON string for the claims.
 *  @param secret        HMAC signing secret.
 *  @return Heap-allocated JWT string (caller must free), or NULL on failure. */
char* csilk_jwt_generate_json(csilk_ctx_t* c, const char* payload_json, const char* secret);
