/**
 * @file test_tls_hot_reload.c
 * @brief Integration tests for zero-downtime TLS hot reload, SNI routing, and mTLS peer CN.
 * @copyright MIT License
 */

#include <assert.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#define TEST_PATH_SEP "\\"
#else
#include <unistd.h>
#define TEST_PATH_SEP "/"
#endif

#include "../test_compat.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

/* --- File-scope fixtures & state --- */

enum { TEST_BUFSIZE = 4096, TEST_STRESS_THREADS = 4, TEST_STRESS_ITERS = 20 };

typedef struct {
    char ca_cert[512];
    char ca_key[512];
    char v1_cert[512];
    char v1_key[512];
    char v2_cert[512];
    char v2_key[512];
    char api_cert[512];
    char api_key[512];
    char wild_cert[512];
    char wild_key[512];
    char pre_cert[512];
    char pre_key[512];
    char cli_cert[512];
    char cli_key[512];
} test_pki_paths_t;

typedef struct {
    csilk_server_t* server;
    csilk_router_t* router;
    int             port;
    _Atomic int     ready;
} srv_runner_t;

typedef struct {
    int          port;
    _Atomic int* failures;
    int          tid;
} stress_arg_t;

static test_pki_paths_t g_pki;

/* --- Ephemeral X.509 certificate generator --- */

static EVP_PKEY*
gen_ec_key(void)
{
    EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
    if (!pctx) {
        return NULL;
    }
    EVP_PKEY* pkey = NULL;
    if (EVP_PKEY_keygen_init(pctx) <= 0 ||
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(pctx, NID_X9_62_prime256v1) <= 0 ||
        EVP_PKEY_keygen(pctx, &pkey) <= 0) {
        EVP_PKEY_free(pkey);
        pkey = NULL;
    }
    EVP_PKEY_CTX_free(pctx);
    return pkey;
}

static int
write_pem_pair(const char* cert_path, const char* key_path, X509* cert, EVP_PKEY* key)
{
    BIO* bc = BIO_new_file(cert_path, "wb");
    if (!bc) {
        return -1;
    }
    int ok1 = PEM_write_bio_X509(bc, cert);
    BIO_free(bc);

    BIO* bk = BIO_new_file(key_path, "wb");
    if (!bk) {
        return -1;
    }
    int ok2 = PEM_write_bio_PrivateKey(bk, key, NULL, NULL, 0, NULL, NULL);
    BIO_free(bk);

    return (ok1 == 1 && ok2 == 1) ? 0 : -1;
}

static int
generate_cert_pair(const char* cn,
                   long        serial,
                   int         is_ca,
                   X509*       issuer_cert,
                   EVP_PKEY*   issuer_key,
                   const char* cert_path,
                   const char* key_path,
                   X509**      out_cert,
                   EVP_PKEY**  out_key)
{
    EVP_PKEY* key = gen_ec_key();
    X509*     cert = X509_new();
    if (!key || !cert) {
        EVP_PKEY_free(key);
        X509_free(cert);
        return -1;
    }

    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), serial);
    X509_gmtime_adj(X509_getm_notBefore(cert), -60L);
    X509_gmtime_adj(X509_getm_notAfter(cert), 3600L);
    X509_set_pubkey(cert, key);

    X509_NAME* subj = X509_NAME_new();
    if (!subj ||
        X509_NAME_add_entry_by_txt(
            subj, "CN", MBSTRING_UTF8, (const unsigned char*)cn, -1, -1, 0) != 1 ||
        X509_set_subject_name(cert, subj) != 1) {
        X509_NAME_free(subj);
        EVP_PKEY_free(key);
        X509_free(cert);
        return -1;
    }

    if (issuer_cert) {
        X509_set_issuer_name(cert, X509_get_subject_name(issuer_cert));
    } else {
        X509_set_issuer_name(cert, subj);
    }
    X509_NAME_free(subj);

    if (is_ca) {
        X509V3_CTX v3ctx;
        X509V3_set_ctx_nodb(&v3ctx);
        X509V3_set_ctx(&v3ctx, cert, cert, NULL, NULL, 0);
        X509_EXTENSION* ext =
            X509V3_EXT_conf_nid(NULL, &v3ctx, NID_basic_constraints, "critical,CA:TRUE");
        if (ext) {
            X509_add_ext(cert, ext, -1);
            X509_EXTENSION_free(ext);
        }
    }

    EVP_PKEY* sign_key = issuer_key ? issuer_key : key;
    if (X509_sign(cert, sign_key, EVP_sha256()) <= 0) {
        EVP_PKEY_free(key);
        X509_free(cert);
        return -1;
    }

    if (write_pem_pair(cert_path, key_path, cert, key) != 0) {
        EVP_PKEY_free(key);
        X509_free(cert);
        return -1;
    }

    if (out_cert) {
        *out_cert = cert;
    } else {
        X509_free(cert);
    }
    if (out_key) {
        *out_key = key;
    } else {
        EVP_PKEY_free(key);
    }
    return 0;
}

static void
pki_cleanup(void)
{
    const char* paths[] = {g_pki.ca_cert,
                           g_pki.ca_key,
                           g_pki.v1_cert,
                           g_pki.v1_key,
                           g_pki.v2_cert,
                           g_pki.v2_key,
                           g_pki.api_cert,
                           g_pki.api_key,
                           g_pki.wild_cert,
                           g_pki.wild_key,
                           g_pki.pre_cert,
                           g_pki.pre_key,
                           g_pki.cli_cert,
                           g_pki.cli_key};
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (paths[i][0] != '\0') {
            csilk_unlink(paths[i]);
        }
    }
}

static int
pki_init(void)
{
    const char*   tmpdir = csilk_test_tmpdir();
    unsigned long pid = (unsigned long)getpid();
    snprintf(g_pki.ca_cert,
             sizeof(g_pki.ca_cert),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_ca.pem",
             tmpdir,
             pid);
    snprintf(g_pki.ca_key,
             sizeof(g_pki.ca_key),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_ca_key.pem",
             tmpdir,
             pid);
    snprintf(g_pki.v1_cert,
             sizeof(g_pki.v1_cert),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_v1.pem",
             tmpdir,
             pid);
    snprintf(g_pki.v1_key,
             sizeof(g_pki.v1_key),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_v1_key.pem",
             tmpdir,
             pid);
    snprintf(g_pki.v2_cert,
             sizeof(g_pki.v2_cert),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_v2.pem",
             tmpdir,
             pid);
    snprintf(g_pki.v2_key,
             sizeof(g_pki.v2_key),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_v2_key.pem",
             tmpdir,
             pid);
    snprintf(g_pki.api_cert,
             sizeof(g_pki.api_cert),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_api.pem",
             tmpdir,
             pid);
    snprintf(g_pki.api_key,
             sizeof(g_pki.api_key),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_api_key.pem",
             tmpdir,
             pid);
    snprintf(g_pki.wild_cert,
             sizeof(g_pki.wild_cert),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_wild.pem",
             tmpdir,
             pid);
    snprintf(g_pki.wild_key,
             sizeof(g_pki.wild_key),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_wild_key.pem",
             tmpdir,
             pid);
    snprintf(g_pki.pre_cert,
             sizeof(g_pki.pre_cert),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_pre.pem",
             tmpdir,
             pid);
    snprintf(g_pki.pre_key,
             sizeof(g_pki.pre_key),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_pre_key.pem",
             tmpdir,
             pid);
    snprintf(g_pki.cli_cert,
             sizeof(g_pki.cli_cert),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_cli.pem",
             tmpdir,
             pid);
    snprintf(g_pki.cli_key,
             sizeof(g_pki.cli_key),
             "%s" TEST_PATH_SEP "csilk_tls_%lu_cli_key.pem",
             tmpdir,
             pid);

    X509*     ca_cert = NULL;
    EVP_PKEY* ca_key = NULL;
    if (generate_cert_pair(
            "csilk-test-ca", 1, 1, NULL, NULL, g_pki.ca_cert, g_pki.ca_key, &ca_cert, &ca_key) !=
        0) {
        return -1;
    }

    int rc = 0;
    rc |= generate_cert_pair(
        "default-v1.test", 2, 0, ca_cert, ca_key, g_pki.v1_cert, g_pki.v1_key, NULL, NULL);
    rc |= generate_cert_pair(
        "default-v2.test", 3, 0, ca_cert, ca_key, g_pki.v2_cert, g_pki.v2_key, NULL, NULL);
    rc |= generate_cert_pair(
        "api.example.test", 4, 0, ca_cert, ca_key, g_pki.api_cert, g_pki.api_key, NULL, NULL);
    rc |= generate_cert_pair(
        "*.wild.test", 5, 0, ca_cert, ca_key, g_pki.wild_cert, g_pki.wild_key, NULL, NULL);
    rc |= generate_cert_pair(
        "pre.example.test", 6, 0, ca_cert, ca_key, g_pki.pre_cert, g_pki.pre_key, NULL, NULL);
    rc |= generate_cert_pair(
        "alice-client", 7, 0, ca_cert, ca_key, g_pki.cli_cert, g_pki.cli_key, NULL, NULL);

    X509_free(ca_cert);
    EVP_PKEY_free(ca_key);
    return rc;
}

/* --- Handlers & Server Thread --- */

static void
peer_cn_handler(csilk_ctx_t* c)
{
    const char* cn = csilk_ctx_get_tls_peer_cn(c);
    csilk_string(c, CSILK_STATUS_OK, cn ? cn : "none");
}

static void*
server_thread_fn(void* arg)
{
    srv_runner_t* r = (srv_runner_t*)arg;
    atomic_store_explicit(&r->ready, 1, memory_order_release);
    (void)csilk_server_run(r->server, r->port);
    return NULL;
}

static void
start_test_server(srv_runner_t*                runner,
                  pthread_t*                   tid,
                  const csilk_server_config_t* cfg,
                  const char*                  pre_sni_host,
                  const char*                  pre_sni_cert,
                  const char*                  pre_sni_key)
{
    runner->router = csilk_router_new();
    assert(runner->router != NULL);
    csilk_handler_t h[] = {peer_cn_handler};
    assert(csilk_router_add(runner->router, "GET", "/peer", h, 1) == 0);

    runner->server = csilk_server_new(runner->router);
    assert(runner->server != NULL);
    csilk_server_set_config(runner->server, cfg);

    if (pre_sni_host) {
        assert(csilk_server_set_sni_cert(runner->server, pre_sni_host, pre_sni_cert, pre_sni_key) ==
               0);
    }

    runner->port = csilk_test_pick_localhost_port();
    assert(runner->port > 0);
    atomic_init(&runner->ready, 0);

    assert(pthread_create(tid, NULL, server_thread_fn, runner) == 0);
    while (atomic_load_explicit(&runner->ready, memory_order_acquire) == 0) {
        csilk_sleep_ms(10);
    }
    csilk_sleep_ms(150);
}

static void
stop_test_server(srv_runner_t* runner, pthread_t tid)
{
    csilk_server_stop(runner->server);
    pthread_join(tid, NULL);
    csilk_server_free(runner->server);
    csilk_router_free(runner->router);
}

/* --- TLS Client Helpers --- */

typedef struct {
    SSL_CTX*       ctx;
    SSL*           ssl;
    csilk_socket_t sock;
} test_tls_conn_t;

static int
extract_peer_cn(SSL* ssl, char* out_cn, size_t cn_cap)
{
    if (!out_cn || cn_cap == 0) {
        return 0;
    }
    out_cn[0] = '\0';
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    X509* cert = SSL_get1_peer_certificate(ssl);
#else
    X509* cert = SSL_get_peer_certificate(ssl);
#endif
    if (!cert) {
        return -1;
    }
    const X509_NAME* subj = X509_get_subject_name(cert);
    int              idx = subj ? X509_NAME_get_index_by_NID(subj, NID_commonName, -1) : -1;
    if (idx < 0) {
        X509_free(cert);
        return -1;
    }
    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subj, idx);
    const ASN1_STRING*     data = entry ? X509_NAME_ENTRY_get_data(entry) : NULL;
    unsigned char*         utf8 = NULL;
    int                    len = data ? ASN1_STRING_to_UTF8(&utf8, data) : -1;
    if (len <= 0 || !utf8 || (size_t)len >= cn_cap) {
        if (utf8) {
            OPENSSL_free(utf8);
        }
        X509_free(cert);
        return -1;
    }
    memcpy(out_cn, utf8, (size_t)len);
    out_cn[len] = '\0';
    OPENSSL_free(utf8);
    X509_free(cert);
    return 0;
}

static int
tls_conn_open(test_tls_conn_t* conn,
              int              port,
              const char*      sni_host,
              const char*      cli_cert,
              const char*      cli_key,
              char*            out_cn,
              size_t           cn_cap)
{
    memset(conn, 0, sizeof(*conn));
    conn->sock = CSILK_INVALID_SOCKET;

    conn->ctx = SSL_CTX_new(TLS_client_method());
    if (!conn->ctx) {
        return -1;
    }
    if (cli_cert && cli_key) {
        if (SSL_CTX_use_certificate_chain_file(conn->ctx, cli_cert) <= 0 ||
            SSL_CTX_use_PrivateKey_file(conn->ctx, cli_key, SSL_FILETYPE_PEM) <= 0) {
            SSL_CTX_free(conn->ctx);
            conn->ctx = NULL;
            return -1;
        }
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    for (int attempt = 0; attempt < 20; attempt++) {
        conn->sock = socket(AF_INET, SOCK_STREAM, 0);
        if (conn->sock == CSILK_INVALID_SOCKET) {
            SSL_CTX_free(conn->ctx);
            conn->ctx = NULL;
            return -1;
        }
        if (connect(conn->sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
            break;
        }
        csilk_close_socket(conn->sock);
        conn->sock = CSILK_INVALID_SOCKET;
        csilk_sleep_ms(25);
    }
    if (conn->sock == CSILK_INVALID_SOCKET) {
        SSL_CTX_free(conn->ctx);
        conn->ctx = NULL;
        return -1;
    }

    conn->ssl = SSL_new(conn->ctx);
    if (!conn->ssl) {
        csilk_close_socket(conn->sock);
        SSL_CTX_free(conn->ctx);
        conn->ctx = NULL;
        conn->sock = CSILK_INVALID_SOCKET;
        return -1;
    }
    SSL_set_fd(conn->ssl, (int)conn->sock);
    if (sni_host && sni_host[0] != '\0') {
        SSL_set_tlsext_host_name(conn->ssl, sni_host);
    }

    if (SSL_connect(conn->ssl) <= 0) {
        SSL_free(conn->ssl);
        csilk_close_socket(conn->sock);
        SSL_CTX_free(conn->ctx);
        conn->ssl = NULL;
        conn->ctx = NULL;
        conn->sock = CSILK_INVALID_SOCKET;
        return -1;
    }

    if (out_cn && extract_peer_cn(conn->ssl, out_cn, cn_cap) != 0) {
        SSL_shutdown(conn->ssl);
        SSL_free(conn->ssl);
        csilk_close_socket(conn->sock);
        SSL_CTX_free(conn->ctx);
        conn->ssl = NULL;
        conn->ctx = NULL;
        conn->sock = CSILK_INVALID_SOCKET;
        return -1;
    }
    return 0;
}

static int
tls_conn_get(test_tls_conn_t* conn, int close_conn, char* out_resp, size_t resp_cap)
{
    char req[256];
    int  rlen = snprintf(req,
                        sizeof(req),
                        "GET /peer HTTP/1.1\r\nHost: localhost\r\nConnection: %s\r\n\r\n",
                        close_conn ? "close" : "keep-alive");
    if (SSL_write(conn->ssl, req, rlen) <= 0) {
        return -1;
    }
    char   buf[TEST_BUFSIZE];
    size_t total = 0;
    while (total + 1U < sizeof(buf)) {
        int n = SSL_read(conn->ssl, buf + total, (int)(sizeof(buf) - 1U - total));
        if (n <= 0) {
            break;
        }
        total += (size_t)n;
        buf[total] = '\0';
        const char* hdr_end = strstr(buf, "\r\n\r\n");
        if (hdr_end) {
            const char* cl = strstr(buf, "Content-Length:");
            if (cl && cl < hdr_end) {
                size_t content_len = (size_t)strtoul(cl + 15, NULL, 10);
                size_t hdr_bytes = (size_t)(hdr_end + 4 - buf);
                if (total >= hdr_bytes + content_len) {
                    break;
                }
            }
        }
    }
    if (total == 0) {
        return -1;
    }
    if (out_resp && resp_cap > 0) {
        size_t cp = total < resp_cap - 1U ? total : resp_cap - 1U;
        memcpy(out_resp, buf, cp);
        out_resp[cp] = '\0';
    }
    return strstr(buf, "200 OK") != NULL ? 0 : -1;
}

static void
tls_conn_close(test_tls_conn_t* conn)
{
    if (conn->ssl) {
        SSL_shutdown(conn->ssl);
        SSL_free(conn->ssl);
        conn->ssl = NULL;
    }
    if (conn->sock != CSILK_INVALID_SOCKET) {
        csilk_close_socket(conn->sock);
        conn->sock = CSILK_INVALID_SOCKET;
    }
    if (conn->ctx) {
        SSL_CTX_free(conn->ctx);
        conn->ctx = NULL;
    }
}

static int
tls_oneshot(int         port,
            const char* sni_host,
            const char* cli_cert,
            const char* cli_key,
            char*       out_cn,
            size_t      cn_cap,
            char*       out_body,
            size_t      body_cap)
{
    test_tls_conn_t conn;
    if (tls_conn_open(&conn, port, sni_host, cli_cert, cli_key, out_cn, cn_cap) != 0) {
        return -1;
    }
    char resp[TEST_BUFSIZE];
    int  rc = tls_conn_get(&conn, 1, resp, sizeof(resp));
    tls_conn_close(&conn);
    if (rc != 0) {
        return -1;
    }
    if (out_body && body_cap > 0) {
        const char* p = strstr(resp, "\r\n\r\n");
        const char* body = p ? p + 4 : "";
        snprintf(out_body, body_cap, "%s", body);
    }
    return 0;
}

static void*
stress_worker_fn(void* arg)
{
    stress_arg_t* sa = (stress_arg_t*)arg;
    for (int i = 0; i < TEST_STRESS_ITERS; i++) {
        char        cn[128] = {0};
        char        body[128] = {0};
        const char* sni = ((i + sa->tid) % 2 == 0) ? NULL : "api.example.test";
        if (tls_oneshot(sa->port, sni, NULL, NULL, cn, sizeof(cn), body, sizeof(body)) != 0) {
            atomic_fetch_add_explicit(sa->failures, 1, memory_order_relaxed);
        }
    }
    return NULL;
}

/* --- Tests --- */

static void
test_reload_and_sni(void)
{
    csilk_server_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.idle_timeout_ms = 5000;
    cfg.listen_backlog = 128;
    cfg.worker_threads = 1;
    cfg.enable_tls = 1;
    cfg.tls_cert_file = g_pki.v1_cert;
    cfg.tls_key_file = g_pki.v1_key;

    srv_runner_t runner;
    pthread_t    tid;
    start_test_server(&runner, &tid, &cfg, NULL, NULL, NULL);

    /* 1. Null & validation guards + mismatch rollback */
    assert(csilk_ctx_get_tls_peer_cn(NULL) == NULL);
    assert(csilk_server_reload_tls(NULL, g_pki.v2_cert, g_pki.v2_key, NULL) == -1);
    assert(csilk_server_reload_tls(runner.server, NULL, g_pki.v2_key, NULL) == -1);
    assert(csilk_server_reload_tls(runner.server, "/nonexistent/cert.pem", g_pki.v2_key, NULL) ==
           -1);
    assert(csilk_server_reload_tls(runner.server, g_pki.v1_cert, g_pki.v2_key, NULL) == -1);

    assert(csilk_server_set_sni_cert(NULL, "api.example.test", g_pki.api_cert, g_pki.api_key) ==
           -1);
    assert(csilk_server_set_sni_cert(runner.server, "", g_pki.api_cert, g_pki.api_key) == -1);
    assert(csilk_server_set_sni_cert(runner.server, "*", g_pki.api_cert, g_pki.api_key) == -1);
    assert(csilk_server_set_sni_cert(runner.server, "*.", g_pki.api_cert, g_pki.api_key) == -1);
    assert(csilk_server_set_sni_cert(runner.server, "*.localhost", g_pki.api_cert, g_pki.api_key) ==
           -1);
    assert(csilk_server_set_sni_cert(
               runner.server, "*.*.example.com", g_pki.api_cert, g_pki.api_key) == -1);
    assert(csilk_server_set_sni_cert(
               runner.server, "a*.example.com", g_pki.api_cert, g_pki.api_key) == -1);
    assert(csilk_server_set_sni_cert(runner.server, "bad host", g_pki.api_cert, g_pki.api_key) ==
           -1);
    assert(csilk_server_set_sni_cert(
               runner.server, "api.example.test", g_pki.api_cert, g_pki.v2_key) == -1);

    /* 2. Zero-downtime hot reload with live keep-alive connection */
    test_tls_conn_t live_conn;
    char            cn[128] = {0};
    char            resp[TEST_BUFSIZE] = {0};
    assert(tls_conn_open(&live_conn, runner.port, NULL, NULL, NULL, cn, sizeof(cn)) == 0);
    assert(strcmp(cn, "default-v1.test") == 0);
    assert(tls_conn_get(&live_conn, 0, resp, sizeof(resp)) == 0);
    assert(strstr(resp, "none") != NULL);

    assert(csilk_server_reload_tls(runner.server, g_pki.v2_cert, g_pki.v2_key, NULL) == 0);

    /* Existing keep-alive connection continues cleanly after swap */
    assert(tls_conn_get(&live_conn, 1, resp, sizeof(resp)) == 0);
    assert(strstr(resp, "none") != NULL);
    tls_conn_close(&live_conn);

    /* New connection sees v2 cert */
    char body[128] = {0};
    assert(tls_oneshot(runner.port, NULL, NULL, NULL, cn, sizeof(cn), body, sizeof(body)) == 0);
    assert(strcmp(cn, "default-v2.test") == 0);
    assert(strcmp(body, "none") == 0);

    /* 3. SNI exact, single-label wildcard, multi-label reject, fallback & removal */
    assert(csilk_server_set_sni_cert(
               runner.server, "api.example.test", g_pki.api_cert, g_pki.api_key) == 0);
    assert(csilk_server_set_sni_cert(
               runner.server, "*.wild.test", g_pki.wild_cert, g_pki.wild_key) == 0);

    assert(tls_oneshot(
               runner.port, "api.example.test", NULL, NULL, cn, sizeof(cn), body, sizeof(body)) ==
           0);
    assert(strcmp(cn, "api.example.test") == 0);

    assert(tls_oneshot(
               runner.port, "API.EXAMPLE.TEST.", NULL, NULL, cn, sizeof(cn), body, sizeof(body)) ==
           0);
    assert(strcmp(cn, "api.example.test") == 0);

    assert(tls_oneshot(
               runner.port, "sub.wild.test", NULL, NULL, cn, sizeof(cn), body, sizeof(body)) == 0);
    assert(strcmp(cn, "*.wild.test") == 0);

    assert(tls_oneshot(
               runner.port, "a.b.wild.test", NULL, NULL, cn, sizeof(cn), body, sizeof(body)) == 0);
    assert(strcmp(cn, "default-v2.test") == 0);

    assert(tls_oneshot(runner.port, "wild.test", NULL, NULL, cn, sizeof(cn), body, sizeof(body)) ==
           0);
    assert(strcmp(cn, "default-v2.test") == 0);

    assert(tls_oneshot(
               runner.port, "unknown.test", NULL, NULL, cn, sizeof(cn), body, sizeof(body)) == 0);
    assert(strcmp(cn, "default-v2.test") == 0);

    /* Reload default cert preserves active SNI certs */
    assert(csilk_server_reload_tls(runner.server, g_pki.v1_cert, g_pki.v1_key, NULL) == 0);
    assert(tls_oneshot(runner.server ? runner.port : 0,
                       "sub.wild.test",
                       NULL,
                       NULL,
                       cn,
                       sizeof(cn),
                       body,
                       sizeof(body)) == 0);
    assert(strcmp(cn, "*.wild.test") == 0);

    /* Dynamic removal */
    assert(csilk_server_set_sni_cert(runner.server, "api.example.test", NULL, NULL) == 0);
    assert(tls_oneshot(
               runner.port, "api.example.test", NULL, NULL, cn, sizeof(cn), body, sizeof(body)) ==
           0);
    assert(strcmp(cn, "default-v1.test") == 0);

    stop_test_server(&runner, tid);
    printf("PASS: test_reload_and_sni\n");
}

static void
test_mtls_and_prerun_sni(void)
{
    csilk_server_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.idle_timeout_ms = 5000;
    cfg.listen_backlog = 128;
    cfg.worker_threads = 1;
    cfg.enable_tls = 1;
    cfg.tls_cert_file = g_pki.v1_cert;
    cfg.tls_key_file = g_pki.v1_key;
    cfg.tls_ca_file = g_pki.ca_cert;
    cfg.tls_verify_peer = 1;

    srv_runner_t runner;
    pthread_t    tid;
    start_test_server(&runner, &tid, &cfg, "pre.example.test", g_pki.pre_cert, g_pki.pre_key);

    char cn[128] = {0};
    char body[128] = {0};
    assert(
        tls_oneshot(
            runner.port, NULL, g_pki.cli_cert, g_pki.cli_key, cn, sizeof(cn), body, sizeof(body)) ==
        0);
    assert(strcmp(cn, "default-v1.test") == 0);
    assert(strcmp(body, "alice-client") == 0);

    /* Pre-registered SNI + mTLS + CA reload */
    assert(tls_oneshot(runner.port,
                       "pre.example.test",
                       g_pki.cli_cert,
                       g_pki.cli_key,
                       cn,
                       sizeof(cn),
                       body,
                       sizeof(body)) == 0);
    assert(strcmp(cn, "pre.example.test") == 0);
    assert(strcmp(body, "alice-client") == 0);

    assert(csilk_server_reload_tls(runner.server, g_pki.v2_cert, g_pki.v2_key, g_pki.ca_cert) == 0);
    assert(tls_oneshot(runner.port,
                       "pre.example.test",
                       g_pki.cli_cert,
                       g_pki.cli_key,
                       cn,
                       sizeof(cn),
                       body,
                       sizeof(body)) == 0);
    assert(strcmp(cn, "pre.example.test") == 0);
    assert(strcmp(body, "alice-client") == 0);

    stop_test_server(&runner, tid);
    printf("PASS: test_mtls_and_prerun_sni\n");
}

static void
test_concurrent_reload_stress(void)
{
    csilk_server_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.idle_timeout_ms = 5000;
    cfg.listen_backlog = 128;
    cfg.worker_threads = 2;
    cfg.enable_tls = 1;
    cfg.tls_cert_file = g_pki.v1_cert;
    cfg.tls_key_file = g_pki.v1_key;

    srv_runner_t runner;
    pthread_t    tid;
    start_test_server(&runner, &tid, &cfg, "api.example.test", g_pki.api_cert, g_pki.api_key);

    _Atomic int  failures = 0;
    pthread_t    clients[TEST_STRESS_THREADS];
    stress_arg_t args[TEST_STRESS_THREADS];
    for (int i = 0; i < TEST_STRESS_THREADS; i++) {
        args[i].port = runner.port;
        args[i].failures = &failures;
        args[i].tid = i;
        assert(pthread_create(&clients[i], NULL, stress_worker_fn, &args[i]) == 0);
    }

    for (int i = 0; i < 12; i++) {
        if (i % 2 == 0) {
            assert(csilk_server_reload_tls(runner.server, g_pki.v2_cert, g_pki.v2_key, NULL) == 0);
        } else {
            assert(csilk_server_reload_tls(runner.server, g_pki.v1_cert, g_pki.v1_key, NULL) == 0);
        }
        assert(csilk_server_set_sni_cert(
                   runner.server, "api.example.test", g_pki.api_cert, g_pki.api_key) == 0);
        csilk_sleep_ms(5);
    }

    for (int i = 0; i < TEST_STRESS_THREADS; i++) {
        pthread_join(clients[i], NULL);
    }
    assert(atomic_load(&failures) == 0);

    stop_test_server(&runner, tid);
    printf("PASS: test_concurrent_reload_stress\n");
}

int
main(void)
{
    csilk_test_ignore_sigpipe();
    assert(csilk_winsock_init() == 0);
    assert(pki_init() == 0);

    test_reload_and_sni();
    test_mtls_and_prerun_sni();
    test_concurrent_reload_stress();

    pki_cleanup();
    printf("ALL TLS HOT-RELOAD / SNI / mTLS TESTS PASSED\n");
    return 0;
}
