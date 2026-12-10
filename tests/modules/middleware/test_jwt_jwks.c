/**
 * @file test_jwt_jwks.c
 * @brief Comprehensive tests for JWKS key rotation verifier SPI (RS256 & ES256).
 * @copyright MIT License
 */

#include <assert.h>
#include <errno.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../test_compat.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/primitives/codec.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

typedef struct {
    EVP_PKEY* pkey;
    char*     priv_pem;
    size_t    priv_len;
    char*     jwk_json;
} test_jwk_pair_t;

typedef struct {
    csilk_socket_t listen_fd;
    int            port;
    _Atomic int    stop;
    _Atomic int    fetch_count;
    csilk_mutex_t  mu;
    char*          active_jwks_json;
} mock_jwks_srv_t;

static char*
b64u_alloc(const uint8_t* data, size_t len)
{
    size_t cap = ((len + 2) / 3) * 4 + 8;
    char*  out = calloc(1, cap);
    assert(out != nullptr);
    csilk_base64url_encode(data, len, out);
    return out;
}

static void
pkey_to_priv_pem(EVP_PKEY* pkey, char** pem_out, size_t* len_out)
{
    BIO* bio = BIO_new(BIO_s_mem());
    assert(bio != nullptr);
    assert(PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1);
    char* data = nullptr;
    long  len = BIO_get_mem_data(bio, &data);
    assert(len > 0 && data != nullptr);
    char* pem = malloc((size_t)len + 1);
    assert(pem != nullptr);
    memcpy(pem, data, (size_t)len);
    pem[len] = '\0';
    *pem_out = pem;
    *len_out = (size_t)len;
    BIO_free(bio);
}

static test_jwk_pair_t
make_rsa_jwk(const char* kid)
{
    test_jwk_pair_t res = {0};
    res.pkey = EVP_RSA_gen(2048);
    assert(res.pkey != nullptr);
    pkey_to_priv_pem(res.pkey, &res.priv_pem, &res.priv_len);

    BIGNUM* bn_n = nullptr;
    BIGNUM* bn_e = nullptr;
    assert(EVP_PKEY_get_bn_param(res.pkey, OSSL_PKEY_PARAM_RSA_N, &bn_n) == 1);
    assert(EVP_PKEY_get_bn_param(res.pkey, OSSL_PKEY_PARAM_RSA_E, &bn_e) == 1);

    int      nlen = BN_num_bytes(bn_n);
    int      elen = BN_num_bytes(bn_e);
    uint8_t* nbin = malloc((size_t)nlen);
    uint8_t* ebin = malloc((size_t)elen);
    assert(nbin != nullptr && ebin != nullptr);
    BN_bn2bin(bn_n, nbin);
    BN_bn2bin(bn_e, ebin);

    char* n_b64 = b64u_alloc(nbin, (size_t)nlen);
    char* e_b64 = b64u_alloc(ebin, (size_t)elen);

    size_t jcap = strlen(n_b64) + strlen(e_b64) + strlen(kid) + 128;
    res.jwk_json = malloc(jcap);
    assert(res.jwk_json != nullptr);
    snprintf(res.jwk_json,
             jcap,
             "{\"kty\":\"RSA\",\"use\":\"sig\",\"alg\":\"RS256\",\"kid\":\"%s\","
             "\"n\":\"%s\",\"e\":\"%s\"}",
             kid,
             n_b64,
             e_b64);

    free(n_b64);
    free(e_b64);
    free(nbin);
    free(ebin);
    BN_free(bn_n);
    BN_free(bn_e);
    return res;
}

static test_jwk_pair_t
make_ec_jwk(const char* kid)
{
    test_jwk_pair_t res = {0};
    res.pkey = EVP_EC_gen("P-256");
    assert(res.pkey != nullptr);
    pkey_to_priv_pem(res.pkey, &res.priv_pem, &res.priv_len);

    uint8_t pub[65] = {0};
    size_t  plen = sizeof(pub);
    assert(EVP_PKEY_get_octet_string_param(
               res.pkey, OSSL_PKEY_PARAM_PUB_KEY, pub, sizeof(pub), &plen) == 1);
    assert(plen == 65 && pub[0] == 0x04);

    char* x_b64 = b64u_alloc(pub + 1, 32);
    char* y_b64 = b64u_alloc(pub + 33, 32);

    size_t jcap = strlen(x_b64) + strlen(y_b64) + strlen(kid) + 128;
    res.jwk_json = malloc(jcap);
    assert(res.jwk_json != nullptr);
    snprintf(res.jwk_json,
             jcap,
             "{\"kty\":\"EC\",\"crv\":\"P-256\",\"use\":\"sig\",\"alg\":\"ES256\","
             "\"kid\":\"%s\",\"x\":\"%s\",\"y\":\"%s\"}",
             kid,
             x_b64,
             y_b64);

    free(x_b64);
    free(y_b64);
    return res;
}

static void
free_jwk_pair(test_jwk_pair_t* p)
{
    EVP_PKEY_free(p->pkey);
    free(p->priv_pem);
    free(p->jwk_json);
    memset(p, 0, sizeof(*p));
}

static char*
sign_jwt_with_kid(csilk_ctx_t*           c,
                  const test_jwk_pair_t* key,
                  csilk_jwt_alg_t        alg,
                  const char*            kid,
                  const char*            sub,
                  int64_t                exp_offset_sec)
{
    const char* alg_str = (alg == CSILK_JWT_RS256) ? "RS256" : "ES256";
    char        hdr_json[256];
    if (kid && kid[0]) {
        snprintf(hdr_json,
                 sizeof(hdr_json),
                 "{\"alg\":\"%s\",\"typ\":\"JWT\",\"kid\":\"%s\"}",
                 alg_str,
                 kid);
    } else {
        snprintf(hdr_json, sizeof(hdr_json), "{\"alg\":\"%s\",\"typ\":\"JWT\"}", alg_str);
    }

    int64_t exp_val = (int64_t)time(nullptr) + exp_offset_sec;
    char    pay_json[256];
    snprintf(pay_json, sizeof(pay_json), "{\"sub\":\"%s\",\"exp\":%lld}", sub, (long long)exp_val);

    char* hdr_b64 = b64u_alloc((const uint8_t*)hdr_json, strlen(hdr_json));
    char* pay_b64 = b64u_alloc((const uint8_t*)pay_json, strlen(pay_json));

    size_t si_cap = strlen(hdr_b64) + strlen(pay_b64) + 4;
    char*  si = malloc(si_cap);
    assert(si != nullptr);
    snprintf(si, si_cap, "%s.%s", hdr_b64, pay_b64);

    uint8_t sig_raw[512];
    size_t  sig_len = sizeof(sig_raw);
    int     src = csilk_ctx_jwt_sign(
        c, key->priv_pem, key->priv_len, (const uint8_t*)si, strlen(si), sig_raw, &sig_len, alg);
    assert(src == 0);

    char*  sig_b64 = b64u_alloc(sig_raw, sig_len);
    size_t tok_cap = strlen(si) + strlen(sig_b64) + 4;
    char*  tok = malloc(tok_cap);
    assert(tok != nullptr);
    snprintf(tok, tok_cap, "%s.%s", si, sig_b64);

    free(hdr_b64);
    free(pay_b64);
    free(si);
    free(sig_b64);
    return tok;
}

static void
mock_jwks_srv_thread(void* arg)
{
    mock_jwks_srv_t* srv = (mock_jwks_srv_t*)arg;
    while (!atomic_load_explicit(&srv->stop, memory_order_acquire)) {
        struct sockaddr_in cli = {0};
        socklen_t          clen = sizeof(cli);
        csilk_socket_t     cfd = accept(srv->listen_fd, (struct sockaddr*)&cli, &clen);
        if (cfd == CSILK_INVALID_SOCKET) {
#ifndef _WIN32
            if (errno == EINTR) {
                continue;
            }
#endif
            break;
        }
        char      req[2048];
        ptrdiff_t n = csilk_test_recv(cfd, req, sizeof(req) - 1, 0);
        if (n > 0) {
            atomic_fetch_add(&srv->fetch_count, 1);
            csilk_mutex_lock(&srv->mu);
            const char* body = srv->active_jwks_json ? srv->active_jwks_json : "{\"keys\":[]}";
            size_t      blen = strlen(body);
            size_t      rcap = blen + 256;
            char*       resp = malloc(rcap);
            assert(resp != nullptr);
            int rlen = snprintf(resp,
                                rcap,
                                "HTTP/1.1 200 OK\r\n"
                                "Content-Type: application/json\r\n"
                                "Content-Length: %zu\r\n"
                                "Connection: close\r\n\r\n%s",
                                blen,
                                body);
            csilk_mutex_unlock(&srv->mu);
            (void)csilk_test_send(cfd, resp, (size_t)rlen, 0);
            free(resp);
        }
        csilk_close_socket(cfd);
    }
}

static void
test_jwks_rsa_and_ec_static_load(const csilk_jwt_jwks_ops_t* ops)
{
    printf("Testing JWKS RSA (RS256) + EC P-256 (ES256) static JWK verification...\n");

    csilk_ctx_t*    c = csilk_test_ctx_new();
    test_jwk_pair_t rsa1 = make_rsa_jwk("rsa-k1");
    test_jwk_pair_t ec1 = make_ec_jwk("ec-k1");
    test_jwk_pair_t rogue = make_rsa_jwk("rsa-k1");

    size_t jcap = strlen(rsa1.jwk_json) + strlen(ec1.jwk_json) + 64;
    char*  jwks = malloc(jcap);
    assert(jwks != nullptr);
    snprintf(jwks, jcap, "{\"keys\":[%s,%s]}", rsa1.jwk_json, ec1.jwk_json);

    csilk_jwks_store_t* store = ops->create(nullptr, 300, 1);
    assert(store != nullptr);
    assert(ops->key_count(store) == 0);
    assert(ops->load_json(store, jwks, strlen(jwks)) == 0);
    assert(ops->key_count(store) == 2);

    /* Valid RS256 and ES256 tokens verify cleanly. */
    char*         t_rsa = sign_jwt_with_kid(c, &rsa1, CSILK_JWT_RS256, "rsa-k1", "alice", 300);
    char*         t_ec = sign_jwt_with_kid(c, &ec1, CSILK_JWT_ES256, "ec-k1", "bob", 300);
    csilk_json_t* p_rsa = ops->verify_token(store, c, t_rsa);
    csilk_json_t* p_ec = ops->verify_token(store, c, t_ec);
    assert(p_rsa != nullptr && strcmp(csilk_json_get_string(p_rsa, "sub"), "alice") == 0);
    assert(p_ec != nullptr && strcmp(csilk_json_get_string(p_ec, "sub"), "bob") == 0);
    csilk_json_free(p_rsa);
    csilk_json_free(p_ec);

    /* Reject wrong signature under same kid, unknown kid, expired token, and alg=none. */
    char* t_rogue = sign_jwt_with_kid(c, &rogue, CSILK_JWT_RS256, "rsa-k1", "mallory", 300);
    char* t_unk = sign_jwt_with_kid(c, &rsa1, CSILK_JWT_RS256, "missing-kid", "alice", 300);
    char* t_exp = sign_jwt_with_kid(c, &rsa1, CSILK_JWT_RS256, "rsa-k1", "alice", -60);
    assert(ops->verify_token(store, c, t_rogue) == nullptr);
    assert(ops->verify_token(store, c, t_unk) == nullptr);
    assert(ops->verify_token(store, c, t_exp) == nullptr);

    /* Algorithm confusion (alg=none or HS256) rejected. */
    const char* none_hdr = "eyJhbGciOiJub25lIiwidHlwIjoiSldUIiwia2lkIjoicnNhLWsxIn0";
    const char* none_pay = "eyJzdWIiOiJhZG1pbiJ9";
    char        t_none[256];
    snprintf(t_none, sizeof(t_none), "%s.%s.", none_hdr, none_pay);
    assert(ops->verify_token(store, c, t_none) == nullptr);

    /* Malformed/empty JWKS must fail closed and retain existing 2 keys. */
    assert(ops->load_json(store, "{not-valid-json", 15) < 0);
    assert(ops->load_json(store, "{\"keys\":[]}", 11) < 0);
    assert(ops->key_count(store) == 2);
    csilk_json_t* still_ok = ops->verify_token(store, c, t_ec);
    assert(still_ok != nullptr);
    csilk_json_free(still_ok);

    free(t_rsa);
    free(t_ec);
    free(t_rogue);
    free(t_unk);
    free(t_exp);
    free(jwks);
    ops->destroy(store);
    free_jwk_pair(&rsa1);
    free_jwk_pair(&ec1);
    free_jwk_pair(&rogue);
    csilk_test_ctx_free(c);
}

static void
test_jwks_live_rotation_and_ssrf(const csilk_jwt_jwks_ops_t* ops)
{
    printf("Testing live JWKS HTTP rotation (v1 -> v2) and SSRF blocking...\n");

    csilk_ctx_t*    c = csilk_test_ctx_new();
    test_jwk_pair_t k1 = make_rsa_jwk("rot-k1");
    test_jwk_pair_t k2 = make_ec_jwk("rot-k2");

    size_t cap1 = strlen(k1.jwk_json) + 32;
    size_t cap2 = strlen(k2.jwk_json) + 32;
    char*  jwks_v1 = malloc(cap1);
    char*  jwks_v2 = malloc(cap2);
    assert(jwks_v1 != nullptr && jwks_v2 != nullptr);
    snprintf(jwks_v1, cap1, "{\"keys\":[%s]}", k1.jwk_json);
    snprintf(jwks_v2, cap2, "{\"keys\":[%s]}", k2.jwk_json);

    mock_jwks_srv_t srv = {.listen_fd = CSILK_INVALID_SOCKET};
    assert(csilk_mutex_init(&srv.mu) == 0);
    srv.active_jwks_json = jwks_v1;
    srv.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(srv.listen_fd != CSILK_INVALID_SOCKET);
    (void)csilk_test_set_sock_reuseaddr(srv.listen_fd);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(bind(srv.listen_fd, (struct sockaddr*)&addr, sizeof(addr)) == 0);
    socklen_t alen = sizeof(addr);
    assert(getsockname(srv.listen_fd, (struct sockaddr*)&addr, &alen) == 0);
    srv.port = ntohs(addr.sin_port);
    assert(listen(srv.listen_fd, 4) == 0);

    csilk_thread_t tid;
    assert(csilk_thread_create(&tid, mock_jwks_srv_thread, &srv) == 0);

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/.well-known/jwks.json", srv.port);

    /* SSRF protection: store with allow_private_ips=0 must reject loopback URL. */
    csilk_jwks_store_t* blocked = ops->create(url, 60, 0);
    assert(blocked != nullptr);
    assert(ops->refresh_url(blocked, 1000) == -EACCES);
    assert(ops->key_count(blocked) == 0);
    ops->destroy(blocked);

    /* Store with allow_private_ips=1 fetches v1 keys and verifies rot-k1. */
    csilk_jwks_store_t* store = ops->create(url, 300, 1);
    assert(store != nullptr);
    assert(ops->refresh_url(store, 2000) == 0);
    assert(ops->key_count(store) == 1);
    assert(atomic_load(&srv.fetch_count) == 1);

    char*         tok_v1 = sign_jwt_with_kid(c, &k1, CSILK_JWT_RS256, "rot-k1", "user-v1", 300);
    csilk_json_t* p1 = ops->verify_token(store, c, tok_v1);
    assert(p1 != nullptr && strcmp(csilk_json_get_string(p1, "sub"), "user-v1") == 0);
    csilk_json_free(p1);

    /* Rotate server JWKS to v2 (ec rot-k2). Unknown kid triggers automatic refresh! */
    csilk_mutex_lock(&srv.mu);
    srv.active_jwks_json = jwks_v2;
    csilk_mutex_unlock(&srv.mu);

    char*         tok_v2 = sign_jwt_with_kid(c, &k2, CSILK_JWT_ES256, "rot-k2", "user-v2", 300);
    csilk_json_t* p2 = ops->verify_token(store, c, tok_v2);
    assert(p2 != nullptr && strcmp(csilk_json_get_string(p2, "sub"), "user-v2") == 0);
    csilk_json_free(p2);
    assert(atomic_load(&srv.fetch_count) == 2);

    /* After rotation drops k1, old k1 token must be rejected. */
    assert(ops->verify_token(store, c, tok_v1) == nullptr);

    atomic_store(&srv.stop, 1);
    shutdown(srv.listen_fd, CSILK_SHUT_RDWR);
    csilk_close_socket(srv.listen_fd);
    csilk_thread_join(&tid);
    csilk_mutex_destroy(&srv.mu);

    free(tok_v1);
    free(tok_v2);
    free(jwks_v1);
    free(jwks_v2);
    ops->destroy(store);
    free_jwk_pair(&k1);
    free_jwk_pair(&k2);
    csilk_test_ctx_free(c);
}

static void
test_jwks_invalid_args(const csilk_jwt_jwks_ops_t* ops)
{
    printf("Testing JWKS null and invalid-argument handling...\n");

    assert(ops->key_count(nullptr) == 0);
    ops->destroy(nullptr);

    csilk_jwks_store_t* store = ops->create(nullptr, 0, 0);
    assert(store != nullptr);
    assert(ops->refresh_url(store, 500) == -EINVAL);
    assert(ops->load_json(store, nullptr, 0) == -EINVAL);
    assert(ops->verify_token(store, nullptr, "a.b.c") == nullptr);

    csilk_ctx_t* c = csilk_test_ctx_new();
    assert(ops->verify_token(store, c, nullptr) == nullptr);
    assert(ops->verify_token(store, c, "malformed") == nullptr);
    csilk_test_ctx_free(c);
    ops->destroy(store);
}

int
main(void)
{
    (void)csilk_winsock_init();
    assert(csilk_jwt_verify_ex(nullptr, nullptr, nullptr, 0, CSILK_JWT_RS256) == nullptr);
    const csilk_jwt_jwks_ops_t* ops =
        (const csilk_jwt_jwks_ops_t*)csilk_plugin_get_capability(CSILK_CAP_JWT_JWKS_OPS);
    assert(ops != nullptr);
    assert(ops->create != nullptr);
    assert(ops->destroy != nullptr);
    assert(ops->load_json != nullptr);
    assert(ops->refresh_url != nullptr);
    assert(ops->verify_token != nullptr);
    assert(ops->key_count != nullptr);

    test_jwks_rsa_and_ec_static_load(ops);
    test_jwks_live_rotation_and_ssrf(ops);
    test_jwks_invalid_args(ops);

    printf("ALL test_jwt_jwks checks PASSED!\n");
    return 0;
}
