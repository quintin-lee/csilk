#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/middleware/jwt.h"
#include "csilk/core/primitives/codec.h"
#include "internal/internal.h"
#include "internal/ctx_internal.h"

static const char k_hs256_secret[] = "csilk-fuzz-hmac-secret-key-32bytes!";

static const char k_rsa_public_key[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAy2FVUJUXz4souj2PHHro\n"
    "8U2NSYIM8RngfWrWMnqnUo7aKEZWxHbQVQ8PN2duXOeRMmZ7lZAf7Zu1RLRPsMiP\n"
    "XC/hEKnlW6XTJ75qjG/OhMUlwoRLY+9QIONtzTw+Z4BW2KjlCpl6Ts3mtf+Jet9z\n"
    "MhJND40y8dMN1N3Cdi1H00yxdaUQDZFvK/MyZXcqyoGon8/llEiUm/x7FguKSCvg\n"
    "I+BrHRfGELqmGWGNsahDwQp2YB2rlscWwjM+sbXcYsVZhr64Sz85Qz5I6SIIJK5f\n"
    "zUvu7F9iOURWQNC0zmyJTm80UeEOq0ZqQiHOTzr3oLRQHOKEDWXEjT0L3pQRnU15\n"
    "PQIDAQAB\n"
    "-----END PUBLIC KEY-----\n";

static const char k_ec_public_key[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEfUlJ4rTXnc1jxvx2gAXkIe0tKpgA\n"
    "hgw3IixDwoq2lTsxPjgRJeNmawgbwbHA6c0sPrswZqZdZ/+luk0/tfAr1Q==\n"
    "-----END PUBLIC KEY-----\n";

static const char k_hs256_hdr_b64[] = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9";

int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size == 0 || size > 16384) {
        return 0;
    }

    char* token = malloc(size + 1);
    if (!token) {
        return 0;
    }
    memcpy(token, data, size);
    token[size] = '\0';

    csilk_ctx_t ctx;
    _csilk_ctx_init(&ctx, nullptr, nullptr);
    ctx.arena = csilk_arena_new(4096);
    if (!ctx.arena) {
        free(token);
        return 0;
    }
    ctx.request.path = csilk_arena_strdup(ctx.arena, "/api/protected");

    /* Part A: raw token verification across algs, flags, and middleware */
    csilk_json_t* p1 = csilk_jwt_verify(&ctx, token, k_hs256_secret);
    if (p1) {
        csilk_json_free(p1);
    }

    csilk_jwt_alg_t alg = (csilk_jwt_alg_t)(data[0] % 3);
    const char*     key = k_hs256_secret;
    size_t          key_len = sizeof(k_hs256_secret) - 1;
    if (alg == CSILK_JWT_RS256) {
        key = k_rsa_public_key;
        key_len = sizeof(k_rsa_public_key) - 1;
    } else if (alg == CSILK_JWT_ES256) {
        key = k_ec_public_key;
        key_len = sizeof(k_ec_public_key) - 1;
    }

    csilk_jwt_options_ext_t ext_opts = {
        .base =
            {
                   .algorithm = alg,
                   .flags = (uint32_t)(data[0] & 0x1F),
                   .leeway_sec = (int64_t)(int8_t)data[0],
                   },
        .expected_issuer = (data[0] & 0x20) ? "csilk" : nullptr,
        .expected_audience = (data[0] & 0x40) ? "api" : nullptr,
    };

    csilk_json_t* p2 = csilk_jwt_verify_ex(&ctx, token, key, key_len, alg);
    if (p2) {
        csilk_json_free(p2);
    }

    csilk_json_t* p3 = csilk_jwt_verify_options_ext(&ctx, token, key, key_len, &ext_opts);
    if (p3) {
        csilk_json_free(p3);
    }

    size_t auth_cap = size + 8;
    char*  auth_hdr = malloc(auth_cap);
    if (auth_hdr) {
        if (data[0] & 0x80) {
            memcpy(auth_hdr, token, size + 1);
        } else {
            snprintf(auth_hdr, auth_cap, "Bearer %s", token);
        }
        csilk_ctx_set_request_header(&ctx, "Authorization", auth_hdr);
        csilk_jwt_middleware(&ctx, k_hs256_secret);
        char* payload_json = csilk_ctx_get_jwt_payload_json(&ctx);
        free(payload_json);
        csilk_ctx_cleanup_jwt_payload(&ctx);
        free(auth_hdr);
    }

    /* Part B: validly signed HS256 token with fuzzed payload to reach JSON/claim validation */
    size_t payload_b64_cap = ((size + 2) / 3) * 4 + 1;
    char*  payload_b64 = malloc(payload_b64_cap);
    if (payload_b64) {
        csilk_base64url_encode(data, size, payload_b64);
        size_t hdr_len = sizeof(k_hs256_hdr_b64) - 1;
        size_t pb_len = strlen(payload_b64);
        size_t si_len = hdr_len + 1 + pb_len;
        char*  signed_tok = malloc(si_len + 1 + 64 + 1);
        if (signed_tok) {
            memcpy(signed_tok, k_hs256_hdr_b64, hdr_len);
            signed_tok[hdr_len] = '.';
            memcpy(signed_tok + hdr_len + 1, payload_b64, pb_len);
            signed_tok[si_len] = '\0';

            uint8_t sig[32];
            csilk_ctx_hmac_sha256(&ctx,
                                  (const uint8_t*)k_hs256_secret,
                                  sizeof(k_hs256_secret) - 1,
                                  (const uint8_t*)signed_tok,
                                  si_len,
                                  sig);
            char sig_b64[64];
            csilk_base64url_encode(sig, sizeof(sig), sig_b64);
            signed_tok[si_len] = '.';
            snprintf(signed_tok + si_len + 1, 64, "%s", sig_b64);

            csilk_jwt_options_ext_t hs_opts = ext_opts;
            hs_opts.base.algorithm = CSILK_JWT_HS256;
            csilk_json_t* p4 = csilk_jwt_verify_options_ext(
                &ctx, signed_tok, k_hs256_secret, sizeof(k_hs256_secret) - 1, &hs_opts);
            if (p4) {
                csilk_json_free(p4);
            }
            free(signed_tok);
        }
        free(payload_b64);
    }

    char* generated = csilk_jwt_generate_json(&ctx, token, k_hs256_secret);
    if (generated) {
        csilk_json_t* p5 = csilk_jwt_verify(&ctx, generated, k_hs256_secret);
        if (p5) {
            csilk_json_free(p5);
        }
        free(generated);
    }

    csilk_ctx_cleanup(&ctx);
    csilk_arena_free(ctx.arena);
    free(token);
    return 0;
}
