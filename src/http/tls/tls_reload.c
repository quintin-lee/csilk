/**
 * @file tls_reload.c
 * @brief Zero-downtime TLS context initialization, hot reload, and SNI routing.
 *
 * Builds immutable OpenSSL SSL_CTX bundles (default context + SNI contexts) and
 * swaps them atomically via OpenSSL's internal reference counting so active
 * connections complete undisturbed while new handshakes use the updated certs.
 * @copyright MIT License
 */

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <stdlib.h>
#include <string.h>

#include "http/tls/tls_internal.h"
#include "internal/internal.h"
#include "internal/srv_impl.h"
#include "internal/srv_internal.h"

/* --- File-scope types & state --- */

enum { CSILK_SNI_MAX_HOST_LEN = 253 };

typedef struct {
    char* pattern;
    bool  is_wildcard;
    char* cert_path;
    char* key_path;
} csilk_sni_spec_t;

typedef struct {
    char*             cert_path;
    char*             key_path;
    char*             ca_path;
    int               verify_peer;
    csilk_sni_spec_t* sni_specs;
    size_t            sni_count;
} csilk_tls_state_t;

typedef struct {
    char*    pattern;
    bool     is_wildcard;
    SSL_CTX* ssl_ctx;
} csilk_tls_bundle_entry_t;

typedef struct {
    csilk_tls_bundle_entry_t* entries;
    size_t                    count;
} csilk_tls_bundle_t;

static csilk_once_t g_tls_ex_once = CSILK_ONCE_INIT;
static int          g_tls_bundle_ex_idx = -1;

/* --- Helpers --- */

static char
ascii_tolower(unsigned char ch)
{
    if (ch >= 'A' && ch <= 'Z') {
        return (char)(ch + ('a' - 'A'));
    }
    return (char)ch;
}

static void
tls_bundle_free(csilk_tls_bundle_t* bundle)
{
    if (!bundle) {
        return;
    }
    if (bundle->entries) {
        for (size_t i = 0; i < bundle->count; i++) {
            free(bundle->entries[i].pattern);
            if (bundle->entries[i].ssl_ctx) {
                SSL_CTX_free(bundle->entries[i].ssl_ctx);
            }
        }
        free(bundle->entries);
    }
    free(bundle);
}

static void
tls_bundle_ex_free(void* parent, void* ptr, CRYPTO_EX_DATA* ad, int idx, long argl, void* argp)
{
    (void)parent;
    (void)ad;
    (void)idx;
    (void)argl;
    (void)argp;
    tls_bundle_free((csilk_tls_bundle_t*)ptr);
}

static void
tls_init_ex_idx_once(void)
{
    g_tls_bundle_ex_idx = SSL_CTX_get_ex_new_index(0, NULL, NULL, NULL, tls_bundle_ex_free);
}

static int
get_tls_bundle_ex_idx(void)
{
    csilk_once(&g_tls_ex_once, tls_init_ex_idx_once);
    return g_tls_bundle_ex_idx;
}

static void
sni_spec_clear(csilk_sni_spec_t* spec)
{
    if (!spec) {
        return;
    }
    free(spec->pattern);
    free(spec->cert_path);
    free(spec->key_path);
    memset(spec, 0, sizeof(*spec));
}

static void
free_sni_specs(csilk_sni_spec_t* specs, size_t count)
{
    if (!specs) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        sni_spec_clear(&specs[i]);
    }
    free(specs);
}

static void
tls_state_free(csilk_tls_state_t* st)
{
    if (!st) {
        return;
    }
    free(st->cert_path);
    free(st->key_path);
    free(st->ca_path);
    free_sni_specs(st->sni_specs, st->sni_count);
    free(st);
}

static csilk_sni_spec_t*
clone_sni_specs(const csilk_sni_spec_t* src, size_t count, size_t extra_cap, size_t* out_cap)
{
    size_t cap = count + extra_cap;
    if (cap == 0) {
        *out_cap = 0;
        return NULL;
    }
    csilk_sni_spec_t* dst = calloc(cap, sizeof(csilk_sni_spec_t));
    if (!dst) {
        return NULL;
    }
    for (size_t i = 0; i < count; i++) {
        dst[i].is_wildcard = src[i].is_wildcard;
        dst[i].pattern = strdup(src[i].pattern);
        dst[i].cert_path = strdup(src[i].cert_path);
        dst[i].key_path = strdup(src[i].key_path);
        if (!dst[i].pattern || !dst[i].cert_path || !dst[i].key_path) {
            free_sni_specs(dst, count);
            return NULL;
        }
    }
    *out_cap = cap;
    return dst;
}

static int
normalize_sni_pattern(const char* raw, char** out_pattern, bool* out_is_wildcard)
{
    if (!raw || !out_pattern || !out_is_wildcard || raw[0] == '\0') {
        return -1;
    }

    size_t len = strlen(raw);
    if (len > 1U && raw[len - 1U] == '.') {
        len--;
    }
    if (len == 0 || len > (size_t)CSILK_SNI_MAX_HOST_LEN) {
        return -1;
    }

    for (size_t i = 0; i < len; i++) {
        unsigned char uc = (unsigned char)raw[i];
        if (uc <= 0x20U || uc == 0x7fU || uc == '/' || uc == '\\') {
            return -1;
        }
    }

    bool   is_wc = false;
    size_t domain_start = 0;
    if (len >= 2U && raw[0] == '*' && raw[1] == '.') {
        is_wc = true;
        domain_start = 2U;
        if (len <= domain_start) {
            return -1;
        }
        /* Require at least one dot in the base domain (e.g. *.example.com). */
        if (memchr(raw + domain_start, '.', len - domain_start) == NULL) {
            return -1;
        }
    }

    for (size_t i = domain_start; i < len; i++) {
        if (raw[i] == '*') {
            return -1;
        }
        if (i == domain_start && raw[i] == '.') {
            return -1;
        }
        if (raw[i] == '.' && i + 1U < len && raw[i + 1U] == '.') {
            return -1;
        }
    }
    if (raw[len - 1U] == '.') {
        return -1;
    }

    char* norm = malloc(len + 1U);
    if (!norm) {
        return -1;
    }
    for (size_t i = 0; i < len; i++) {
        norm[i] = ascii_tolower((unsigned char)raw[i]);
    }
    norm[len] = '\0';

    *out_pattern = norm;
    *out_is_wildcard = is_wc;
    return 0;
}

static int
sni_select_cb(SSL* ssl, int* al, void* arg)
{
    (void)al;
    const csilk_tls_bundle_t* bundle = (const csilk_tls_bundle_t*)arg;
    if (!bundle || bundle->count == 0) {
        return SSL_TLSEXT_ERR_NOACK;
    }

    const char* servername = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    if (!servername || servername[0] == '\0') {
        return SSL_TLSEXT_ERR_NOACK;
    }

    size_t len = strlen(servername);
    if (len > 1U && servername[len - 1U] == '.') {
        len--;
    }
    if (len == 0 || len > (size_t)CSILK_SNI_MAX_HOST_LEN) {
        return SSL_TLSEXT_ERR_NOACK;
    }

    char host[CSILK_SNI_MAX_HOST_LEN + 1];
    for (size_t i = 0; i < len; i++) {
        host[i] = ascii_tolower((unsigned char)servername[i]);
    }
    host[len] = '\0';

    /* Pass 1: exact hostname match. */
    for (size_t i = 0; i < bundle->count; i++) {
        const csilk_tls_bundle_entry_t* e = &bundle->entries[i];
        if (!e->is_wildcard && strcmp(host, e->pattern) == 0) {
            SSL_CTX* target = e->ssl_ctx;
            SSL_set_SSL_CTX(ssl, target);
            return SSL_TLSEXT_ERR_OK;
        }
    }

    /* Pass 2: RFC 6125 single-label wildcard (*.domain matches sub.domain only). */
    const char* first_dot = strchr(host, '.');
    if (first_dot && first_dot != host) {
        for (size_t i = 0; i < bundle->count; i++) {
            const csilk_tls_bundle_entry_t* e = &bundle->entries[i];
            if (e->is_wildcard && strcmp(first_dot, e->pattern + 1) == 0) {
                SSL_CTX* target = e->ssl_ctx;
                SSL_set_SSL_CTX(ssl, target);
                return SSL_TLSEXT_ERR_OK;
            }
        }
    }

    return SSL_TLSEXT_ERR_NOACK;
}

static void
log_openssl_error(const char* context)
{
    unsigned long err = ERR_get_error();
    if (err != 0) {
        char buf[256];
        ERR_error_string_n(err, buf, sizeof(buf));
        CSILK_LOG_E("TLS: %s: %s", context, buf);
        ERR_clear_error();
    } else {
        CSILK_LOG_E("TLS: %s", context);
    }
}

static SSL_CTX*
build_single_ssl_ctx(const char* cert_file,
                     const char* key_file,
                     const char* ca_file,
                     int         verify_peer)
{
    if (!cert_file || cert_file[0] == '\0' || !key_file || key_file[0] == '\0') {
        return NULL;
    }

    const SSL_METHOD* method = TLS_server_method();
    SSL_CTX*          ctx = SSL_CTX_new(method);
    if (!ctx) {
        log_openssl_error("SSL_CTX_new failed");
        return NULL;
    }

    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION);
    SSL_CTX_set_cipher_list(ctx,
                            "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
                            "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
                            "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305:"
                            "DHE-RSA-AES128-GCM-SHA256:DHE-RSA-AES256-GCM-SHA384");

    SSL_CTX_set_alpn_select_cb(ctx, _csilk_tls_alpn_select_cb, NULL);

    if (SSL_CTX_use_certificate_chain_file(ctx, cert_file) <= 0) {
        log_openssl_error("failed to load certificate chain");
        goto fail;
    }
    if (SSL_CTX_use_PrivateKey_file(ctx, key_file, SSL_FILETYPE_PEM) <= 0) {
        log_openssl_error("failed to load private key");
        goto fail;
    }
    if (SSL_CTX_check_private_key(ctx) != 1) {
        CSILK_LOG_E("TLS: certificate and private key mismatch (%s / %s)", cert_file, key_file);
        goto fail;
    }

    if (ca_file && ca_file[0] != '\0') {
        if (SSL_CTX_load_verify_locations(ctx, ca_file, NULL) <= 0) {
            log_openssl_error("failed to load CA verify locations");
            goto fail;
        }
    }

    if (verify_peer) {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
    }

    return ctx;

fail:
    SSL_CTX_free(ctx);
    return NULL;
}

static SSL_CTX*
build_tls_bundle(const char*             cert_file,
                 const char*             key_file,
                 const char*             ca_file,
                 int                     verify_peer,
                 const csilk_sni_spec_t* sni_specs,
                 size_t                  sni_count)
{
    int ex_idx = get_tls_bundle_ex_idx();
    if (ex_idx < 0) {
        return NULL;
    }

    SSL_CTX* default_ctx = build_single_ssl_ctx(cert_file, key_file, ca_file, verify_peer);
    if (!default_ctx) {
        return NULL;
    }

    csilk_tls_bundle_t* bundle = calloc(1, sizeof(csilk_tls_bundle_t));
    if (!bundle) {
        SSL_CTX_free(default_ctx);
        return NULL;
    }

    if (sni_count > 0) {
        bundle->entries = calloc(sni_count, sizeof(csilk_tls_bundle_entry_t));
        if (!bundle->entries) {
            tls_bundle_free(bundle);
            SSL_CTX_free(default_ctx);
            return NULL;
        }
        for (size_t i = 0; i < sni_count; i++) {
            bundle->entries[i].is_wildcard = sni_specs[i].is_wildcard;
            bundle->entries[i].pattern = strdup(sni_specs[i].pattern);
            bundle->entries[i].ssl_ctx = build_single_ssl_ctx(
                sni_specs[i].cert_path, sni_specs[i].key_path, ca_file, verify_peer);
            if (!bundle->entries[i].pattern || !bundle->entries[i].ssl_ctx) {
                bundle->count = i + 1U;
                tls_bundle_free(bundle);
                SSL_CTX_free(default_ctx);
                return NULL;
            }
        }
        bundle->count = sni_count;
    }

    if (SSL_CTX_set_ex_data(default_ctx, ex_idx, bundle) != 1) {
        tls_bundle_free(bundle);
        SSL_CTX_free(default_ctx);
        return NULL;
    }

    SSL_CTX_set_tlsext_servername_callback(default_ctx, sni_select_cb);
    SSL_CTX_set_tlsext_servername_arg(default_ctx, bundle);
    return default_ctx;
}

static void
publish_ssl_ctx(csilk_server_t* s, SSL_CTX* new_ctx)
{
    csilk_mutex_lock(&s->tls_mutex);
    SSL_CTX* old_ctx = s->ssl_ctx;
    s->ssl_ctx = new_ctx;
    atomic_store_explicit(&s->tls_enabled, new_ctx != NULL ? 1 : 0, memory_order_release);
    csilk_mutex_unlock(&s->tls_mutex);

    if (old_ctx) {
        SSL_CTX_free(old_ctx);
    }
}

static csilk_tls_state_t*
ensure_tls_state(csilk_server_t* s)
{
    csilk_tls_state_t* st = (csilk_tls_state_t*)s->tls_state;
    if (!st) {
        st = calloc(1, sizeof(csilk_tls_state_t));
        s->tls_state = st;
    }
    return st;
}

/* --- Internal Lock & Lifecycle Hooks --- */

void
_csilk_tls_init_locks(csilk_server_t* s)
{
    if (!s) {
        return;
    }
    atomic_init(&s->tls_enabled, 0);
    csilk_mutex_init(&s->tls_mutex);
    csilk_mutex_init(&s->tls_reload_mutex);
    s->tls_state = NULL;
}

void
_csilk_tls_destroy_locks(csilk_server_t* s)
{
    if (!s) {
        return;
    }
    csilk_mutex_destroy(&s->tls_reload_mutex);
    csilk_mutex_destroy(&s->tls_mutex);
}

SSL_CTX*
_csilk_tls_acquire_ctx(csilk_server_t* s)
{
    if (!s) {
        return NULL;
    }
    csilk_mutex_lock(&s->tls_mutex);
    SSL_CTX* ctx = s->ssl_ctx;
    if (ctx && SSL_CTX_up_ref(ctx) != 1) {
        ctx = NULL;
    }
    csilk_mutex_unlock(&s->tls_mutex);
    return ctx;
}

void
init_tls(csilk_server_t* s)
{
    if (!s) {
        return;
    }

    csilk_mutex_lock(&s->tls_reload_mutex);
    if (!s->config.tls_cert_file || !s->config.tls_key_file) {
        CSILK_LOG_E("TLS: TLS enabled but cert/key files missing");
        csilk_mutex_unlock(&s->tls_reload_mutex);
        return;
    }

    csilk_tls_state_t* st = ensure_tls_state(s);
    if (!st) {
        csilk_mutex_unlock(&s->tls_reload_mutex);
        return;
    }

    char* new_cert = strdup(s->config.tls_cert_file);
    char* new_key = strdup(s->config.tls_key_file);
    char* new_ca = s->config.tls_ca_file ? strdup(s->config.tls_ca_file) : NULL;
    if (!new_cert || !new_key || (s->config.tls_ca_file && !new_ca)) {
        free(new_cert);
        free(new_key);
        free(new_ca);
        csilk_mutex_unlock(&s->tls_reload_mutex);
        return;
    }

    SSL_CTX* ctx = build_tls_bundle(
        new_cert, new_key, new_ca, s->config.tls_verify_peer, st->sni_specs, st->sni_count);
    if (!ctx) {
        free(new_cert);
        free(new_key);
        free(new_ca);
        csilk_mutex_unlock(&s->tls_reload_mutex);
        return;
    }

    free(st->cert_path);
    free(st->key_path);
    free(st->ca_path);
    st->cert_path = new_cert;
    st->key_path = new_key;
    st->ca_path = new_ca;
    st->verify_peer = s->config.tls_verify_peer;

    publish_ssl_ctx(s, ctx);
    csilk_mutex_unlock(&s->tls_reload_mutex);
}

void
cleanup_tls(csilk_server_t* s)
{
    if (!s) {
        return;
    }
    csilk_mutex_lock(&s->tls_reload_mutex);
    publish_ssl_ctx(s, NULL);
    tls_state_free((csilk_tls_state_t*)s->tls_state);
    s->tls_state = NULL;
    csilk_mutex_unlock(&s->tls_reload_mutex);
}

/* --- Public TLS Operational API --- */

int
csilk_server_reload_tls(csilk_server_t* server,
                        const char*     cert_file,
                        const char*     key_file,
                        const char*     ca_file)
{
    if (!server || !cert_file || cert_file[0] == '\0' || !key_file || key_file[0] == '\0') {
        return -1;
    }

    csilk_mutex_lock(&server->tls_reload_mutex);
    csilk_tls_state_t* st = (csilk_tls_state_t*)server->tls_state;
    if (!st || !atomic_load_explicit(&server->tls_enabled, memory_order_acquire)) {
        CSILK_LOG_E("TLS: cannot reload certificates when server TLS is not active");
        csilk_mutex_unlock(&server->tls_reload_mutex);
        return -1;
    }

    const char* eff_ca = ca_file ? ca_file : st->ca_path;
    char*       new_cert = strdup(cert_file);
    char*       new_key = strdup(key_file);
    char*       new_ca = eff_ca ? strdup(eff_ca) : NULL;
    if (!new_cert || !new_key || (eff_ca && !new_ca)) {
        free(new_cert);
        free(new_key);
        free(new_ca);
        csilk_mutex_unlock(&server->tls_reload_mutex);
        return -1;
    }

    SSL_CTX* new_ctx =
        build_tls_bundle(new_cert, new_key, new_ca, st->verify_peer, st->sni_specs, st->sni_count);
    if (!new_ctx) {
        free(new_cert);
        free(new_key);
        free(new_ca);
        csilk_mutex_unlock(&server->tls_reload_mutex);
        return -1;
    }

    free(st->cert_path);
    free(st->key_path);
    free(st->ca_path);
    st->cert_path = new_cert;
    st->key_path = new_key;
    st->ca_path = new_ca;

    publish_ssl_ctx(server, new_ctx);
    csilk_mutex_unlock(&server->tls_reload_mutex);
    return 0;
}

int
csilk_server_set_sni_cert(csilk_server_t* server,
                          const char*     hostname,
                          const char*     cert_file,
                          const char*     key_file)
{
    if (!server || !hostname) {
        return -1;
    }
    bool is_remove = (!cert_file && !key_file);
    if (!is_remove && (!cert_file || cert_file[0] == '\0' || !key_file || key_file[0] == '\0')) {
        return -1;
    }

    char* norm_pat = NULL;
    bool  is_wc = false;
    if (normalize_sni_pattern(hostname, &norm_pat, &is_wc) != 0) {
        return -1;
    }

    csilk_mutex_lock(&server->tls_reload_mutex);
    csilk_tls_state_t* st = ensure_tls_state(server);
    if (!st) {
        free(norm_pat);
        csilk_mutex_unlock(&server->tls_reload_mutex);
        return -1;
    }

    size_t            new_cap = 0;
    csilk_sni_spec_t* next_specs =
        clone_sni_specs(st->sni_specs, st->sni_count, is_remove ? 0U : 1U, &new_cap);
    (void)new_cap;
    if ((st->sni_count > 0 || !is_remove) && !next_specs) {
        free(norm_pat);
        csilk_mutex_unlock(&server->tls_reload_mutex);
        return -1;
    }
    size_t next_count = st->sni_count;

    size_t match_idx = next_count;
    for (size_t i = 0; i < next_count; i++) {
        if (strcmp(next_specs[i].pattern, norm_pat) == 0) {
            match_idx = i;
            break;
        }
    }

    if (is_remove) {
        if (match_idx < next_count) {
            sni_spec_clear(&next_specs[match_idx]);
            if (match_idx + 1U < next_count) {
                next_specs[match_idx] = next_specs[next_count - 1U];
                memset(&next_specs[next_count - 1U], 0, sizeof(next_specs[next_count - 1U]));
            }
            next_count--;
        }
        free(norm_pat);
    } else {
        char* cert_dup = strdup(cert_file);
        char* key_dup = strdup(key_file);
        if (!cert_dup || !key_dup) {
            free(norm_pat);
            free(cert_dup);
            free(key_dup);
            free_sni_specs(next_specs, next_count);
            csilk_mutex_unlock(&server->tls_reload_mutex);
            return -1;
        }

        if (match_idx < next_count) {
            sni_spec_clear(&next_specs[match_idx]);
        } else {
            match_idx = next_count++;
        }
        next_specs[match_idx].pattern = norm_pat;
        next_specs[match_idx].is_wildcard = is_wc;
        next_specs[match_idx].cert_path = cert_dup;
        next_specs[match_idx].key_path = key_dup;
    }

    if (atomic_load_explicit(&server->tls_enabled, memory_order_acquire)) {
        SSL_CTX* new_ctx = build_tls_bundle(
            st->cert_path, st->key_path, st->ca_path, st->verify_peer, next_specs, next_count);
        if (!new_ctx) {
            free_sni_specs(next_specs, next_count);
            csilk_mutex_unlock(&server->tls_reload_mutex);
            return -1;
        }
        free_sni_specs(st->sni_specs, st->sni_count);
        st->sni_specs = next_specs;
        st->sni_count = next_count;
        publish_ssl_ctx(server, new_ctx);
    } else {
        /* Server not started yet: validate cert/key immediately before storing. */
        if (!is_remove) {
            SSL_CTX* probe = build_single_ssl_ctx(cert_file, key_file, NULL, 0);
            if (!probe) {
                free_sni_specs(next_specs, next_count);
                csilk_mutex_unlock(&server->tls_reload_mutex);
                return -1;
            }
            SSL_CTX_free(probe);
        }
        free_sni_specs(st->sni_specs, st->sni_count);
        st->sni_specs = next_specs;
        st->sni_count = next_count;
    }

    csilk_mutex_unlock(&server->tls_reload_mutex);
    return 0;
}
