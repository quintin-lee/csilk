/**
 * @file test_jwt.c
 * @brief Unit tests for JWT generation and verification.
 * @copyright MIT License
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"

void test_jwt_short_signature(void);

void
test_jwt_core()
{
    printf("Testing JWT core generation and verification...\n");

    csilk_json_t* payload = csilk_json_object();
    csilk_json_add_string(payload, "sub", "1234567890");
    csilk_json_add_string(payload, "name", "John Doe");
    csilk_json_add_number(payload, "iat", 1516239022);

    const char* secret = "supersecretkey12345";

    csilk_ctx_t* c = csilk_test_ctx_new();

    char* token = csilk_jwt_generate(c, payload, secret);
    assert(token != nullptr);
    printf("Generated Token: %s\n", token);

    csilk_json_t* verified_payload = csilk_jwt_verify(c, token, secret);
    assert(verified_payload != nullptr);

    assert(csilk_json_get(verified_payload, "sub"));
    assert(strcmp(csilk_json_get_string(verified_payload, "sub"), "1234567890") == 0);

    // Test invalid secret
    csilk_json_t* invalid_payload = csilk_jwt_verify(c, token, "wrong_secret");
    assert(invalid_payload == nullptr);

    // Test tampered token
    token[strlen(token) - 1] ^= 0xFF; // Flip a bit in signature
    csilk_json_t* tampered_payload = csilk_jwt_verify(c, token, secret);
    assert(tampered_payload == nullptr);

    free(token);
    csilk_json_free(payload);
    csilk_json_free(verified_payload);
    csilk_test_ctx_free(c);
}

void
dummy_handler(csilk_ctx_t* c)
{
    (void)c;
}

void
test_jwt_middleware()
{
    printf("Testing JWT middleware...\n");

    csilk_ctx_t* c = csilk_test_ctx_new();

    // Setup handlers for csilk_next
    csilk_handler_t handlers[] = {dummy_handler, dummy_handler, nullptr};
    csilk_test_ctx_set_handlers(c, handlers);

    const char*   secret = "supersecret-key-1234";
    csilk_json_t* payload = csilk_json_object();
    csilk_json_add_string(payload, "user", "admin");
    char* token = csilk_jwt_generate(c, payload, secret);

    char auth_header[512];
    sprintf(auth_header, "Bearer %s", token);

    // 1. Success case
    csilk_ctx_set_request_header(c, "Authorization", auth_header);
    csilk_jwt_middleware(c, secret);
    assert(csilk_is_aborted(c) == 0);

    csilk_json_t* stored_payload = (csilk_json_t*)csilk_get(c, "jwt_payload");
    assert(stored_payload != nullptr);
    assert(strcmp(csilk_json_get_string(stored_payload, "user"), "admin") == 0);

    // 2. Failure case: missing header
    csilk_test_ctx_free(c);
    c = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(c, handlers);
    csilk_jwt_middleware(c, secret);
    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_UNAUTHORIZED);

    // 3. Failure case: invalid token
    csilk_test_ctx_free(c);
    c = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(c, handlers);
    csilk_ctx_set_request_header(c, "Authorization", "Bearer invalid.token.here");
    csilk_jwt_middleware(c, secret);
    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_UNAUTHORIZED);

    free(token);
    csilk_json_free(payload);
    csilk_test_ctx_free(c);
}

void
test_jwt_expiration()
{
    printf("Testing JWT expiration...\n");

    csilk_ctx_t*    c = csilk_test_ctx_new();
    csilk_handler_t handlers[] = {dummy_handler, nullptr};
    csilk_test_ctx_set_handlers(c, handlers);

    const char*   secret = "supersecretkey12345";
    csilk_json_t* payload = csilk_json_object();
    csilk_json_add_number(payload, "exp",
                          (double)time(nullptr) - 10); // Expired 10s ago

    char* token = csilk_jwt_generate(c, payload, secret);
    char  auth_header[512];
    sprintf(auth_header, "Bearer %s", token);

    csilk_ctx_set_request_header(c, "Authorization", auth_header);
    csilk_jwt_middleware(c, secret);

    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_UNAUTHORIZED);

    free(token);
    csilk_json_free(payload);
    csilk_test_ctx_free(c);
}

static const char* rsa_private_key =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIIEvAIBADANBgkqhkiG9w0BAQEFAASCBKYwggSiAgEAAoIBAQDLYVVQlRfPiyi6\n"
    "PY8ceujxTY1JggzxGeB9atYyeqdSjtooRlbEdtBVDw83Z25c55EyZnuVkB/tm7VE\n"
    "tE+wyI9cL+EQqeVbpdMnvmqMb86ExSXChEtj71Ag423NPD5ngFbYqOUKmXpOzea1\n"
    "/4l633MyEk0PjTLx0w3U3cJ2LUfTTLF1pRANkW8r8zJldyrKgaifz+WUSJSb/HsW\n"
    "C4pIK+Aj4GsdF8YQuqYZYY2xqEPBCnZgHauWxxbCMz6xtdxixVmGvrhLPzlDPkjp\n"
    "Iggkrl/NS+7sX2I5RFZA0LTObIlObzRR4Q6rRmpCIc5POvegtFAc4oQNZcSNPQve\n"
    "lBGdTXk9AgMBAAECggEAIgF+UGD9gDhWcP2GBk8Oz/oVm6rhGxcmkBHjCsGzZHx6\n"
    "Qa2xKFxtbSt9cdgbffFCN9km5NUaYZJddsVnZbnDLrjauvyNWwuZCNYv3pd7Qnvs\n"
    "Wl/gcy86iKU+YMin7opo+wUSdvk+mBqZbujxRdhC3KZuuCD12bVeZK9HqpbboZqu\n"
    "rFS9RM+CE/8k4DYqTmLxCrpZDyHjvjrdpYIZU2lIwRHDV9svJx3A7yK2aiojsJqm\n"
    "7OTlMv+Ea/bzdd4/THGOCxI4U6Jx52BAZcExk/M1LgDhtc9gs+69dJJeUmQURqeg\n"
    "jfvsjGO8LZ+RTKEZqe5RS9k5DKQCDwDYoKILQEGByQKBgQD3PJ4yXLwkFsMhW6vN\n"
    "Sd35fcKHSUNv3fWo+JYGbpaJh9VJ1fgkxaB0K3OyuMuYHPm1si/FY83KDGFTW4ya\n"
    "AIY5W7rEvjzar6Urkbs5RcXtc+Xr8RHlHb6BT/KzqiTk624eHGPDaOraktALMGqV\n"
    "wYmBBgIeSeXtGtqnBMoG4s7IgwKBgQDSlsTC1cYKYb1Wz+EUadsQszzMSwtuSGiR\n"
    "6GL+LzbD72MCB0lUtLlJ4MLhQmR0EZ/45hh2ZDQ7Y0YKn1Zp/U2ZQvqG981NSvxQ\n"
    "jPTpMj64IFjjkSratiUgskLoOFybBlpk/pPlWN83QGcj4YDCDVSxCsNQdfW1pE+e\n"
    "nRRJ8FmLPwKBgCr61cGJj4dykY9+ATrZ6YXSz/t2yAtteaRbOrF5jh/whiqk0NOL\n"
    "q54mY6GhMHuMJfjpNhbJh9/lERJNqv6msq7L/IbxT2DxAfS2C+cj8wmZiVHgAa1j\n"
    "41dVj6qeHHXTW7xOUSWKWrGOri4Tx6OrFn1gjwO28wqqDXLViU1zJmGDAoGAUNig\n"
    "4UvAo+uyDMnx1yxsdZTaGnQVB1m1C47zsjHeDIqyr+ysMmDPYZVwO5qJhiXeDGgJ\n"
    "rCn8A3CxSxKw0i/0won8NCSeJLZM93+l5oDrozSH65Wnph+XUV4eYZiBtOJTgcJa\n"
    "dQoRZ9zJu/SuwdDsWquPICypD/rstjAHwfsL5XECgYBkXV2HktGAUywrnadSUZI6\n"
    "R+CsC4wQDL1dURcKcdr6HpmyYaG7rQWEFTCfyF572lq4RvXjm/vKygd1u0ig4C9M\n"
    "HdQ85wEMRHZy8kYZh62O3LFOpqNIcCEFS54UgKaD7rlVQlRwqUWuJwMhyDUNIta/\n"
    "9el5T28W/BEo0Pz4kYzb4g==\n"
    "-----END PRIVATE KEY-----\n";

static const char* rsa_public_key =
    "-----BEGIN PUBLIC KEY-----\n"
    "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAy2FVUJUXz4souj2PHHro\n"
    "8U2NSYIM8RngfWrWMnqnUo7aKEZWxHbQVQ8PN2duXOeRMmZ7lZAf7Zu1RLRPsMiP\n"
    "XC/hEKnlW6XTJ75qjG/OhMUlwoRLY+9QIONtzTw+Z4BW2KjlCpl6Ts3mtf+Jet9z\n"
    "MhJND40y8dMN1N3Cdi1H00yxdaUQDZFvK/MyZXcqyoGon8/llEiUm/x7FguKSCvg\n"
    "I+BrHRfGELqmGWGNsahDwQp2YB2rlscWwjM+sbXcYsVZhr64Sz85Qz5I6SIIJK5f\n"
    "zUvu7F9iOURWQNC0zmyJTm80UeEOq0ZqQiHOTzr3oLRQHOKEDWXEjT0L3pQRnU15\n"
    "PQIDAQAB\n"
    "-----END PUBLIC KEY-----\n";

static const char* ec_private_key =
    "-----BEGIN PRIVATE KEY-----\n"
    "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgFJbY+0ZvXGNzRGYU\n"
    "WMZ9Js/TnyDw3WV05eaumUQAjhKhRANCAAR9SUnitNedzWPG/HaABeQh7S0qmACG\n"
    "DDciLEPCiraVOzE+OBEl42ZrCBvBscDpzSw+uzBmpl1n/6W6TT+18CvV\n"
    "-----END PRIVATE KEY-----\n";

static const char* ec_public_key =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEfUlJ4rTXnc1jxvx2gAXkIe0tKpgA\n"
    "hgw3IixDwoq2lTsxPjgRJeNmawgbwbHA6c0sPrswZqZdZ/+luk0/tfAr1Q==\n"
    "-----END PUBLIC KEY-----\n";

void
test_jwt_rs256()
{
    printf("Testing JWT RS256 generation and verification...\n");

    csilk_json_t* payload = csilk_json_object();
    csilk_json_add_string(payload, "sub", "admin-rs256");

    csilk_ctx_t* c = csilk_test_ctx_new();

    char* token = csilk_jwt_generate_ex(
        c, payload, rsa_private_key, strlen(rsa_private_key), CSILK_JWT_RS256);
    assert(token != nullptr);

    csilk_json_t* verified_payload =
        csilk_jwt_verify_ex(c, token, rsa_public_key, strlen(rsa_public_key), CSILK_JWT_RS256);
    assert(verified_payload != nullptr);
    assert(csilk_json_get(verified_payload, "sub"));
    assert(strcmp(csilk_json_get_string(verified_payload, "sub"), "admin-rs256") == 0);

    // Test invalid public key
    csilk_json_t* invalid_payload =
        csilk_jwt_verify_ex(c, token, ec_public_key, strlen(ec_public_key), CSILK_JWT_RS256);
    assert(invalid_payload == nullptr);

    free(token);
    csilk_json_free(payload);
    csilk_json_free(verified_payload);
    csilk_test_ctx_free(c);
}

void
test_jwt_es256()
{
    printf("Testing JWT ES256 generation and verification...\n");

    csilk_json_t* payload = csilk_json_object();
    csilk_json_add_string(payload, "sub", "admin-es256");

    csilk_ctx_t* c = csilk_test_ctx_new();

    char* token =
        csilk_jwt_generate_ex(c, payload, ec_private_key, strlen(ec_private_key), CSILK_JWT_ES256);
    assert(token != nullptr);

    csilk_json_t* verified_payload =
        csilk_jwt_verify_ex(c, token, ec_public_key, strlen(ec_public_key), CSILK_JWT_ES256);
    assert(verified_payload != nullptr);
    assert(csilk_json_get(verified_payload, "sub"));
    assert(strcmp(csilk_json_get_string(verified_payload, "sub"), "admin-es256") == 0);

    // Test invalid public key
    csilk_json_t* invalid_payload =
        csilk_jwt_verify_ex(c, token, rsa_public_key, strlen(rsa_public_key), CSILK_JWT_ES256);
    assert(invalid_payload == nullptr);

    free(token);
    csilk_json_free(payload);
    csilk_json_free(verified_payload);
    csilk_test_ctx_free(c);
}

void
test_jwt_options()
{
    printf("Testing JWT middleware options and CSILK_JWT_REQUIRE_EXP...\n");

    csilk_ctx_t*    c = csilk_test_ctx_new();
    csilk_handler_t handlers[] = {dummy_handler, NULL};
    csilk_test_ctx_set_handlers(c, handlers);

    const char*   secret = "supersecretkey12345";
    csilk_json_t* payload = csilk_json_object();
    csilk_json_add_string(payload, "user", "alice");

    /* 1. Token without exp - standard middleware accepts */
    char* token = csilk_jwt_generate(c, payload, secret);
    char  auth_header[512];
    snprintf(auth_header, sizeof(auth_header), "Bearer %s", token);

    csilk_ctx_set_request_header(c, "Authorization", auth_header);
    csilk_jwt_middleware(c, secret);
    assert(csilk_is_aborted(c) == 0);

    /* 2. Token without exp - options middleware with CSILK_JWT_REQUIRE_EXP rejects */
    csilk_test_ctx_free(c);
    c = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(c, handlers);
    csilk_ctx_set_request_header(c, "Authorization", auth_header);

    csilk_jwt_options_t opts = {
        .algorithm = CSILK_JWT_HS256,
        .flags = CSILK_JWT_REQUIRE_EXP,
        .leeway_sec = 0,
    };
    csilk_jwt_middleware_options(c, secret, strlen(secret), &opts);
    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_UNAUTHORIZED);

    /* 3. Token with valid future exp - options middleware accepts */
    csilk_test_ctx_free(c);
    c = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(c, handlers);

    csilk_json_add_number(payload, "exp", (double)time(NULL) + 3600);
    free(token);
    token = csilk_jwt_generate(c, payload, secret);
    snprintf(auth_header, sizeof(auth_header), "Bearer %s", token);
    csilk_ctx_set_request_header(c, "Authorization", auth_header);

    csilk_jwt_middleware_options(c, secret, strlen(secret), &opts);
    assert(csilk_is_aborted(c) == 0);

    free(token);
    csilk_json_free(payload);
    csilk_test_ctx_free(c);
}

static void
test_jwt_iss_aud(void)
{
    printf("Testing JWT issuer/audience validation...\n");

    const char*   secret = "supersecretkey12345";
    csilk_ctx_t*  c = csilk_test_ctx_new();
    csilk_json_t* payload = csilk_json_object();
    csilk_json_add_string(payload, "sub", "alice");
    csilk_json_add_string(payload, "iss", "https://auth.example.com");
    csilk_json_add_string(payload, "aud", "api");

    char* token = csilk_jwt_generate(c, payload, secret);
    assert(token != nullptr);

    csilk_jwt_options_ext_t opts = {
        .base =
            {
                   .algorithm = CSILK_JWT_HS256,
                   .flags = CSILK_JWT_REQUIRE_ISS | CSILK_JWT_REQUIRE_AUD,
                   .leeway_sec = 0,
                   },
        .expected_issuer = "https://auth.example.com",
        .expected_audience = "api",
    };

    /* Matching issuer + audience succeeds. */
    csilk_json_t* verified = csilk_jwt_verify_options_ext(c, token, secret, strlen(secret), &opts);
    assert(verified != nullptr);
    csilk_json_free(verified);

    /* Wrong issuer is rejected. */
    csilk_jwt_options_ext_t bad_iss = opts;
    bad_iss.expected_issuer = "https://evil.example.com";
    verified = csilk_jwt_verify_options_ext(c, token, secret, strlen(secret), &bad_iss);
    assert(verified == nullptr);

    /* Wrong audience is rejected. */
    csilk_jwt_options_ext_t bad_aud = opts;
    bad_aud.expected_audience = "other-api";
    verified = csilk_jwt_verify_options_ext(c, token, secret, strlen(secret), &bad_aud);
    assert(verified == nullptr);

    /* Tokens without iss/aud are rejected when the flags require them. */
    csilk_json_t* bare = csilk_json_object();
    csilk_json_add_string(bare, "sub", "alice");
    char* bare_token = csilk_jwt_generate(c, bare, secret);
    assert(bare_token != nullptr);

    csilk_jwt_options_ext_t require_iss = {
        .base = {.algorithm = CSILK_JWT_HS256, .flags = CSILK_JWT_REQUIRE_ISS},
    };
    verified = csilk_jwt_verify_options_ext(c, bare_token, secret, strlen(secret), &require_iss);
    assert(verified == nullptr);

    csilk_jwt_options_ext_t require_aud = {
        .base = {.algorithm = CSILK_JWT_HS256, .flags = CSILK_JWT_REQUIRE_AUD},
    };
    verified = csilk_jwt_verify_options_ext(c, bare_token, secret, strlen(secret), &require_aud);
    assert(verified == nullptr);

    /* Middleware path: matching options accept, mismatched audience aborts. */
    csilk_handler_t handlers[] = {dummy_handler, NULL};
    char            auth_header[512];
    snprintf(auth_header, sizeof(auth_header), "Bearer %s", token);

    csilk_ctx_t* mc = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(mc, handlers);
    csilk_ctx_set_request_header(mc, "Authorization", auth_header);
    csilk_jwt_middleware_options_ext(mc, secret, strlen(secret), &opts);
    assert(csilk_is_aborted(mc) == 0);
    csilk_test_ctx_free(mc);

    mc = csilk_test_ctx_new();
    csilk_test_ctx_set_handlers(mc, handlers);
    csilk_ctx_set_request_header(mc, "Authorization", auth_header);
    csilk_jwt_middleware_options_ext(mc, secret, strlen(secret), &bad_aud);
    assert(csilk_is_aborted(mc) == 1);
    assert(csilk_ctx_get_status(mc) == CSILK_STATUS_UNAUTHORIZED);
    csilk_test_ctx_free(mc);

    free(bare_token);
    csilk_json_free(bare);
    free(token);
    csilk_json_free(payload);
    csilk_test_ctx_free(c);
}

static void
test_jwt_middleware_null_key(void)
{
    printf("Testing JWT middleware with NULL key...\n");
    csilk_ctx_t*    c = csilk_test_ctx_new();
    csilk_handler_t handlers[] = {nullptr};
    csilk_test_ctx_set_handlers(c, handlers);
    csilk_jwt_middleware(c, NULL);
    assert(csilk_is_aborted(c) == 1);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_INTERNAL_SERVER_ERROR);
    csilk_test_ctx_free(c);
    printf("  passed\n");
}

int
main()
{
    test_jwt_core();
    test_jwt_middleware();
    test_jwt_expiration();
    test_jwt_options();
    test_jwt_iss_aud();
    test_jwt_rs256();
    test_jwt_es256();
    test_jwt_middleware_null_key();
    test_jwt_short_signature();
    printf("All JWT tests passed!\n");
    return 0;
}

void
test_jwt_short_signature(void)
{
    printf("Testing JWT short HS256 signature safety...\n");
    const char* short_tok = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJ1c2VyIjoiYSJ9.x";
    size_t      tok_sz = strlen(short_tok) + 1;
    char*       heap_tok = malloc(tok_sz);
    assert(heap_tok != nullptr);
    memcpy(heap_tok, short_tok, tok_sz);

    csilk_ctx_t*  c = csilk_test_ctx_new();
    csilk_json_t* verified = csilk_jwt_verify(c, heap_tok, "supersecret-key-1234");
    assert(verified == nullptr);

    csilk_test_ctx_free(c);
    free(heap_tok);
}
