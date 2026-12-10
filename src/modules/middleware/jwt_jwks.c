/**
 * @file jwt_jwks.c
 * @brief JWKS key-rotation store and JWT verifier SPI (T2 middleware module).
 *
 * Registers CSILK_CAP_JWT_JWKS_OPS. Strictly uses public T1 headers only
 * (zero src/internal/ dependencies): parses JWKS key sets via csilk_json,
 * converts RSA (RS256) and EC P-256 (ES256) JWKs to PEM using OpenSSL
 * OSSL_PARAM_BLD + EVP_PKEY_fromdata, fetches remote JWKS via
 * CSILK_CAP_HTTP_CLIENT_OPS, and verifies tokens via csilk_jwt_verify_ex().
 *
 * @copyright MIT License
 */

#include <errno.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "csilk/core/json/json.h"
#include "csilk/core/log.h"
#include "csilk/core/platform.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/primitives/codec.h"
#include "csilk/core/sync.h"
#include "csilk/crypto/crypto.h"
#include "csilk/middleware/jwt.h"

#define CSILK_JWKS_MAX_KEYS 64
#define CSILK_JWKS_KID_MAX 128
#define CSILK_JWKS_URL_MAX 1024
#define CSILK_JWKS_DEFAULT_TTL_SEC 300u

typedef struct {
    char            kid[CSILK_JWKS_KID_MAX];
    csilk_jwt_alg_t alg;
    char*           pem;
    size_t          pem_len;
} jwks_key_entry_t;

struct csilk_jwks_store_s {
    csilk_mutex_t     mutex;
    char              jwks_url[CSILK_JWKS_URL_MAX];
    unsigned int      refresh_ttl_sec;
    int               allow_private_ips;
    uint64_t          last_refresh_ms;
    char              last_miss_kid[CSILK_JWKS_KID_MAX];
    jwks_key_entry_t* keys;
    size_t            key_count;
};

static csilk_once_t g_jwks_spi_once = CSILK_ONCE_INIT;

static uint64_t _jwks_now_ms(void);
static void     _jwks_entries_free(jwks_key_entry_t* entries, size_t count);
static char*    _jwks_pkey_to_pem(EVP_PKEY* pkey, size_t* out_len);
static char*    _jwks_rsa_to_pem(const char* n_b64, const char* e_b64, size_t* out_len);
static char*    _jwks_ec_p256_to_pem(const char* x_b64, const char* y_b64, size_t* out_len);
static int      _jwks_parse_alg(const char* kty, const char* alg_str, csilk_jwt_alg_t* alg_out);
static int
_jwks_parse_keys(const char* json_str, size_t len, jwks_key_entry_t** out_keys, size_t* out_count);
static int
_jwks_parse_jwt_header(const char* token, char* kid_out, size_t kid_cap, csilk_jwt_alg_t* alg_out);
static const jwks_key_entry_t*
_jwks_find_locked(const csilk_jwks_store_t* store, const char* kid, csilk_jwt_alg_t alg);

static csilk_jwks_store_t*
            _jwks_create(const char* jwks_url, unsigned int refresh_ttl_sec, int allow_private_ips);
static void _jwks_destroy(csilk_jwks_store_t* store);
static int  _jwks_load_json(csilk_jwks_store_t* store, const char* json_str, size_t len);
static int  _jwks_refresh_url(csilk_jwks_store_t* store, unsigned int timeout_ms);
static csilk_json_t*
              _jwks_verify_token(csilk_jwks_store_t* store, csilk_ctx_t* c, const char* token);
static size_t _jwks_key_count(const csilk_jwks_store_t* store);
static void   _jwks_spi_register_once_cb(void);
static void   _jwks_ensure_spi_registered(void);

static const csilk_jwt_jwks_ops_t g_jwks_ops = {
    .create = _jwks_create,
    .destroy = _jwks_destroy,
    .load_json = _jwks_load_json,
    .refresh_url = _jwks_refresh_url,
    .verify_token = _jwks_verify_token,
    .key_count = _jwks_key_count,
};

static uint64_t
_jwks_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void
_jwks_entries_free(jwks_key_entry_t* entries, size_t count)
{
    if (!entries) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        free(entries[i].pem);
    }
    free(entries);
}

static char*
_jwks_pkey_to_pem(EVP_PKEY* pkey, size_t* out_len)
{
    if (!pkey || !out_len) {
        return NULL;
    }
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) {
        return NULL;
    }
    if (PEM_write_bio_PUBKEY(bio, pkey) != 1) {
        BIO_free(bio);
        return NULL;
    }
    char* data = NULL;
    long  len = BIO_get_mem_data(bio, &data);
    if (len <= 0 || !data) {
        BIO_free(bio);
        return NULL;
    }
    char* pem = malloc((size_t)len + 1);
    if (!pem) {
        BIO_free(bio);
        return NULL;
    }
    memcpy(pem, data, (size_t)len);
    pem[len] = '\0';
    *out_len = (size_t)len;
    BIO_free(bio);
    return pem;
}

static char*
_jwks_rsa_to_pem(const char* n_b64, const char* e_b64, size_t* out_len)
{
    if (!n_b64 || !e_b64 || n_b64[0] == '\0' || e_b64[0] == '\0') {
        return NULL;
    }
    size_t n_cap = strlen(n_b64) + 1;
    size_t e_cap = strlen(e_b64) + 1;
    if (n_cap > 2048 || e_cap > 128) {
        return NULL;
    }
    uint8_t n_bin[2048];
    uint8_t e_bin[128];
    int     n_len = csilk_base64url_decode(n_b64, n_bin, sizeof(n_bin));
    int     e_len = csilk_base64url_decode(e_b64, e_bin, sizeof(e_bin));
    if (n_len <= 0 || e_len <= 0) {
        return NULL;
    }

    BIGNUM*         bn_n = BN_bin2bn(n_bin, n_len, NULL);
    BIGNUM*         bn_e = BN_bin2bn(e_bin, e_len, NULL);
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM*     params = NULL;
    EVP_PKEY_CTX*   pctx = NULL;
    EVP_PKEY*       pkey = NULL;
    char*           pem = NULL;

    if (bn_n && bn_e && bld && OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_N, bn_n) == 1 &&
        OSSL_PARAM_BLD_push_BN(bld, OSSL_PKEY_PARAM_RSA_E, bn_e) == 1) {
        params = OSSL_PARAM_BLD_to_param(bld);
    }
    if (params) {
        pctx = EVP_PKEY_CTX_new_from_name(NULL, "RSA", NULL);
        if (pctx && EVP_PKEY_fromdata_init(pctx) == 1 &&
            EVP_PKEY_fromdata(pctx, &pkey, EVP_PKEY_PUBLIC_KEY, params) == 1) {
            pem = _jwks_pkey_to_pem(pkey, out_len);
        }
    }

    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(pctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    BN_free(bn_n);
    BN_free(bn_e);
    return pem;
}

static char*
_jwks_ec_p256_to_pem(const char* x_b64, const char* y_b64, size_t* out_len)
{
    if (!x_b64 || !y_b64 || strlen(x_b64) > 64 || strlen(y_b64) > 64) {
        return NULL;
    }
    uint8_t x_raw[64] = {0};
    uint8_t y_raw[64] = {0};
    int     x_len = csilk_base64url_decode(x_b64, x_raw, sizeof(x_raw));
    int     y_len = csilk_base64url_decode(y_b64, y_raw, sizeof(y_raw));
    if (x_len <= 0 || x_len > 32 || y_len <= 0 || y_len > 32) {
        return NULL;
    }

    uint8_t pub[65] = {0};
    pub[0] = 0x04;
    memcpy(pub + 1 + (32 - x_len), x_raw, (size_t)x_len);
    memcpy(pub + 33 + (32 - y_len), y_raw, (size_t)y_len);

    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    OSSL_PARAM*     params = NULL;
    EVP_PKEY_CTX*   pctx = NULL;
    EVP_PKEY*       pkey = NULL;
    char*           pem = NULL;

    if (bld &&
        OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) == 1 &&
        OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pub, sizeof(pub)) == 1) {
        params = OSSL_PARAM_BLD_to_param(bld);
    }
    if (params) {
        pctx = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
        if (pctx && EVP_PKEY_fromdata_init(pctx) == 1 &&
            EVP_PKEY_fromdata(pctx, &pkey, EVP_PKEY_PUBLIC_KEY, params) == 1) {
            pem = _jwks_pkey_to_pem(pkey, out_len);
        }
    }

    EVP_PKEY_free(pkey);
    EVP_PKEY_CTX_free(pctx);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(bld);
    return pem;
}

static int
_jwks_parse_alg(const char* kty, const char* alg_str, csilk_jwt_alg_t* alg_out)
{
    if (!kty || !alg_out) {
        return -1;
    }
    if (strcmp(kty, "RSA") == 0) {
        if (alg_str && strcmp(alg_str, "RS256") != 0) {
            return -1;
        }
        *alg_out = CSILK_JWT_RS256;
        return 0;
    }
    if (strcmp(kty, "EC") == 0) {
        if (alg_str && strcmp(alg_str, "ES256") != 0) {
            return -1;
        }
        *alg_out = CSILK_JWT_ES256;
        return 0;
    }
    return -1;
}

static int
_jwks_parse_keys(const char* json_str, size_t len, jwks_key_entry_t** out_keys, size_t* out_count)
{
    if (!json_str || len == 0 || !out_keys || !out_count) {
        return -EINVAL;
    }
    csilk_json_t* root = csilk_json_parse_len(json_str, len);
    if (!root) {
        return -EINVAL;
    }
    csilk_json_t* arr = csilk_json_get_array(root, "keys");
    if (!arr) {
        csilk_json_free(root);
        return -EINVAL;
    }
    size_t n = csilk_json_array_size(arr);
    if (n == 0) {
        csilk_json_free(root);
        return -EINVAL;
    }
    if (n > CSILK_JWKS_MAX_KEYS) {
        n = CSILK_JWKS_MAX_KEYS;
    }

    jwks_key_entry_t* entries = calloc(n, sizeof(*entries));
    if (!entries) {
        csilk_json_free(root);
        return -ENOMEM;
    }

    size_t valid = 0;
    for (size_t i = 0; i < n; i++) {
        csilk_json_t* item = csilk_json_array_get(arr, i);
        if (!item || !csilk_json_is_object(item)) {
            continue;
        }
        const char* use = csilk_json_get_string(item, "use");
        if (use && strcmp(use, "sig") != 0) {
            continue;
        }
        const char*     kty = csilk_json_get_string(item, "kty");
        const char*     alg_s = csilk_json_get_string(item, "alg");
        const char*     kid = csilk_json_get_string(item, "kid");
        csilk_jwt_alg_t alg = CSILK_JWT_RS256;
        if (_jwks_parse_alg(kty, alg_s, &alg) != 0) {
            continue;
        }

        char*  pem = NULL;
        size_t pem_len = 0;
        if (strcmp(kty, "RSA") == 0) {
            pem = _jwks_rsa_to_pem(
                csilk_json_get_string(item, "n"), csilk_json_get_string(item, "e"), &pem_len);
        } else {
            const char* crv = csilk_json_get_string(item, "crv");
            if (crv && strcmp(crv, "P-256") == 0) {
                pem = _jwks_ec_p256_to_pem(
                    csilk_json_get_string(item, "x"), csilk_json_get_string(item, "y"), &pem_len);
            }
        }
        if (!pem || pem_len == 0) {
            free(pem);
            continue;
        }

        if (kid && strlen(kid) < CSILK_JWKS_KID_MAX) {
            snprintf(entries[valid].kid, CSILK_JWKS_KID_MAX, "%s", kid);
        }
        entries[valid].alg = alg;
        entries[valid].pem = pem;
        entries[valid].pem_len = pem_len;
        valid++;
    }

    csilk_json_free(root);
    if (valid == 0) {
        free(entries);
        return -EINVAL;
    }
    *out_keys = entries;
    *out_count = valid;
    return 0;
}

static int
_jwks_parse_jwt_header(const char* token, char* kid_out, size_t kid_cap, csilk_jwt_alg_t* alg_out)
{
    if (!token || !kid_out || kid_cap == 0 || !alg_out) {
        return -EINVAL;
    }
    kid_out[0] = '\0';
    const char* dot1 = strchr(token, '.');
    if (!dot1 || dot1 == token) {
        return -EINVAL;
    }
    size_t hlen = (size_t)(dot1 - token);
    if (hlen > 1024) {
        return -EINVAL;
    }
    char h_b64[1025];
    memcpy(h_b64, token, hlen);
    h_b64[hlen] = '\0';

    uint8_t h_json[1025];
    int     dec_len = csilk_base64url_decode(h_b64, h_json, sizeof(h_json) - 1);
    if (dec_len <= 0) {
        return -EINVAL;
    }
    h_json[dec_len] = '\0';

    csilk_json_t* hdr = csilk_json_parse_len((const char*)h_json, (size_t)dec_len);
    if (!hdr) {
        return -EINVAL;
    }

    const char* alg_s = csilk_json_get_string(hdr, "alg");
    int         rc = 0;
    if (alg_s && strcmp(alg_s, "RS256") == 0) {
        *alg_out = CSILK_JWT_RS256;
    } else if (alg_s && strcmp(alg_s, "ES256") == 0) {
        *alg_out = CSILK_JWT_ES256;
    } else {
        rc = -EINVAL;
    }

    const char* kid = csilk_json_get_string(hdr, "kid");
    if (kid) {
        if (strlen(kid) >= kid_cap) {
            rc = -ENAMETOOLONG;
        } else {
            snprintf(kid_out, kid_cap, "%s", kid);
        }
    }

    csilk_json_free(hdr);
    return rc;
}

static const jwks_key_entry_t*
_jwks_find_locked(const csilk_jwks_store_t* store, const char* kid, csilk_jwt_alg_t alg)
{
    for (size_t i = 0; i < store->key_count; i++) {
        const jwks_key_entry_t* k = &store->keys[i];
        if (k->alg != alg) {
            continue;
        }
        if (kid && kid[0] != '\0') {
            if (strcmp(k->kid, kid) == 0) {
                return k;
            }
        } else {
            return k;
        }
    }
    return NULL;
}

static csilk_jwks_store_t*
_jwks_create(const char* jwks_url, unsigned int refresh_ttl_sec, int allow_private_ips)
{
    csilk_jwks_store_t* store = calloc(1, sizeof(*store));
    if (!store) {
        return NULL;
    }
    if (csilk_mutex_init(&store->mutex) != 0) {
        free(store);
        return NULL;
    }
    if (jwks_url && jwks_url[0] != '\0') {
        if (strlen(jwks_url) >= sizeof(store->jwks_url)) {
            csilk_mutex_destroy(&store->mutex);
            free(store);
            return NULL;
        }
        snprintf(store->jwks_url, sizeof(store->jwks_url), "%s", jwks_url);
    }
    store->refresh_ttl_sec = refresh_ttl_sec ? refresh_ttl_sec : CSILK_JWKS_DEFAULT_TTL_SEC;
    store->allow_private_ips = allow_private_ips ? 1 : 0;
    return store;
}

static void
_jwks_destroy(csilk_jwks_store_t* store)
{
    if (!store) {
        return;
    }
    csilk_mutex_lock(&store->mutex);
    _jwks_entries_free(store->keys, store->key_count);
    store->keys = NULL;
    store->key_count = 0;
    csilk_mutex_unlock(&store->mutex);
    csilk_mutex_destroy(&store->mutex);
    free(store);
}

static int
_jwks_load_json(csilk_jwks_store_t* store, const char* json_str, size_t len)
{
    if (!store || !json_str || len == 0) {
        return -EINVAL;
    }
    jwks_key_entry_t* new_keys = NULL;
    size_t            new_count = 0;
    int               rc = _jwks_parse_keys(json_str, len, &new_keys, &new_count);
    if (rc != 0) {
        return rc;
    }

    csilk_mutex_lock(&store->mutex);
    jwks_key_entry_t* old_keys = store->keys;
    size_t            old_count = store->key_count;
    store->keys = new_keys;
    store->key_count = new_count;
    store->last_refresh_ms = _jwks_now_ms();
    store->last_miss_kid[0] = '\0';
    csilk_mutex_unlock(&store->mutex);

    _jwks_entries_free(old_keys, old_count);
    return 0;
}

static int
_jwks_refresh_url(csilk_jwks_store_t* store, unsigned int timeout_ms)
{
    if (!store || store->jwks_url[0] == '\0') {
        return -EINVAL;
    }
    const csilk_http_client_ops_t* hc_ops =
        (const csilk_http_client_ops_t*)csilk_plugin_get_capability(CSILK_CAP_HTTP_CLIENT_OPS);
    if (!hc_ops || !hc_ops->create || !hc_ops->request) {
        return -ENOTSUP;
    }

    csilk_http_client_t* cli = hc_ops->create(1, 5000);
    if (!cli) {
        return -ENOMEM;
    }

    csilk_http_client_req_t req = {
        .method = "GET",
        .url = store->jwks_url,
        .timeout_ms = timeout_ms ? timeout_ms : 3000u,
        .allow_private_ips = store->allow_private_ips,
    };
    csilk_http_client_resp_t resp = {0};
    int                      rc = hc_ops->request(cli, &req, &resp);
    hc_ops->destroy(cli);
    if (rc < 0) {
        hc_ops->response_free(&resp);
        return rc;
    }
    if (resp.status != 200 || !resp.body || resp.body_len == 0) {
        hc_ops->response_free(&resp);
        return -EPROTO;
    }
    rc = _jwks_load_json(store, resp.body, resp.body_len);
    hc_ops->response_free(&resp);
    return rc;
}

static csilk_json_t*
_jwks_verify_token(csilk_jwks_store_t* store, csilk_ctx_t* c, const char* token)
{
    if (!store || !c || !token) {
        return NULL;
    }
    char            kid[CSILK_JWKS_KID_MAX] = {0};
    csilk_jwt_alg_t alg = CSILK_JWT_RS256;
    if (_jwks_parse_jwt_header(token, kid, sizeof(kid), &alg) != 0) {
        return NULL;
    }

    int      need_refresh = 0;
    uint64_t now = _jwks_now_ms();
    uint64_t ttl_ms = (uint64_t)store->refresh_ttl_sec * 1000ULL;

    csilk_mutex_lock(&store->mutex);
    const jwks_key_entry_t* found = _jwks_find_locked(store, kid, alg);
    if (store->jwks_url[0] != '\0') {
        if (!found && (kid[0] == '\0' || strcmp(store->last_miss_kid, kid) != 0)) {
            need_refresh = 1;
            snprintf(store->last_miss_kid, sizeof(store->last_miss_kid), "%s", kid);
        } else if (store->last_refresh_ms > 0 && ttl_ms > 0 &&
                   (now - store->last_refresh_ms) >= ttl_ms) {
            need_refresh = 1;
        }
    }
    csilk_mutex_unlock(&store->mutex);

    if (need_refresh) {
        (void)_jwks_refresh_url(store, 3000u);
    }

    char*  pem_copy = NULL;
    size_t pem_len = 0;

    csilk_mutex_lock(&store->mutex);
    found = _jwks_find_locked(store, kid, alg);
    if (found && found->pem && found->pem_len > 0) {
        pem_copy = malloc(found->pem_len + 1);
        if (pem_copy) {
            memcpy(pem_copy, found->pem, found->pem_len + 1);
            pem_len = found->pem_len;
        }
    }
    csilk_mutex_unlock(&store->mutex);

    if (!pem_copy) {
        CSILK_LOG_W("JWKS: No matching key for kid='%s'", kid);
        return NULL;
    }

    csilk_json_t* claims = csilk_jwt_verify_ex(c, token, pem_copy, pem_len, alg);
    free(pem_copy);
    return claims;
}

static size_t
_jwks_key_count(const csilk_jwks_store_t* store)
{
    if (!store) {
        return 0;
    }
    csilk_jwks_store_t* mstore = (csilk_jwks_store_t*)store;
    csilk_mutex_lock(&mstore->mutex);
    size_t n = mstore->key_count;
    csilk_mutex_unlock(&mstore->mutex);
    return n;
}

static void
_jwks_spi_register_once_cb(void)
{
    (void)csilk_plugin_register_capability(CSILK_CAP_JWT_JWKS_OPS, &g_jwks_ops);
}

static void
_jwks_ensure_spi_registered(void)
{
    csilk_once(&g_jwks_spi_once, _jwks_spi_register_once_cb);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor(150))) static void
_csilk_jwks_spi_ctor(void)
{
    _jwks_ensure_spi_registered();
}
#endif

void
_csilk_jwks_spi_register(void)
{
    _jwks_ensure_spi_registered();
}
