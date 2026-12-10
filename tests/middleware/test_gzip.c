#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"
#include "internal/ctx_internal.h"
#include "internal/gzip_internal.h"

/* Mock _csilk_send_response */
void
_csilk_send_response(csilk_ctx_t* c)
{
    (void)c;
}

/* Configurable mock downstream handler body. */
static size_t g_mock_body_len = 2000;
static int    g_mock_incompressible = 0;

static void
fill_xorshift64(char* dst, size_t len)
{
    uint64_t x = 0x9E3779B97F4A7C15ULL;
    for (size_t i = 0; i < len; i++) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        dst[i] = (char)(x & 0xFFu);
    }
}

static void
mock_handler(csilk_ctx_t* c)
{
    char* body = malloc(g_mock_body_len ? g_mock_body_len : 1);
    if (g_mock_incompressible) {
        fill_xorshift64(body, g_mock_body_len);
    } else {
        for (size_t i = 0; i < g_mock_body_len; i++) {
            body[i] = 'A';
        }
    }
    csilk_ctx_set_response_body(c, body, g_mock_body_len, 1);
    csilk_status(c, CSILK_STATUS_OK);
}

/* Run the gzip middleware chain on a fresh ctx with the given request setup.
 * Returns the ctx (caller must free). If expect_async, drives the event loop
 * so the thread-pool offload and its after-work callback complete. */
static csilk_ctx_t*
run_gzip(int         expect_async,
         size_t      body_len,
         const char* accept_encoding,
         const char* set_encoding,
         const char* content_type)
{
    g_mock_body_len = body_len;
    csilk_ctx_t* c = csilk_test_ctx_new();

    csilk_handler_t handlers[] = {csilk_gzip_middleware, mock_handler, nullptr};
    csilk_test_ctx_set_handlers(c, handlers);

    if (accept_encoding) {
        csilk_ctx_set_request_header(c, "Accept-Encoding", accept_encoding);
    }
    if (set_encoding) {
        csilk_ctx_set_request_header(c, "Content-Encoding", set_encoding);
    }
    if (content_type) {
        csilk_ctx_set_request_header(c, "Content-Type", content_type);
    }

    csilk_next(c);

    if (expect_async) {
        assert(csilk_is_async(c) == 1);
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
    } else {
        /* Sync path: the response is sent by the dispatch machinery, so the
         * test drives it manually (mirrors the original test). */
        assert(csilk_is_async(c) == 0);
        _csilk_send_response(c);
    }
    return c;
}

/* Verify the body is a valid gzip stream that decompresses to the expected
 * repeated-fill payload of `orig_len` bytes. */
static void
assert_valid_gzip(csilk_ctx_t* c, size_t orig_len)
{
    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(c, &body_len);

    const char* content_encoding = csilk_ctx_get_response_header(c, "Content-Encoding");
    assert(content_encoding != nullptr);
    assert(strcmp(content_encoding, "gzip") == 0);
    assert(body_len > 0);
    assert(body_len < orig_len);

    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    assert(inflateInit2(&strm, 15 + 16) == Z_OK);
    char* decompressed = malloc(orig_len + 1);
    assert(decompressed != nullptr);
    strm.next_in = (Bytef*)body;
    strm.avail_in = (uInt)body_len;
    strm.next_out = (Bytef*)decompressed;
    strm.avail_out = (uInt)orig_len + 1;
    int ret = inflate(&strm, Z_FINISH);
    assert(ret == Z_STREAM_END);
    assert(strm.total_out == orig_len);
    for (size_t i = 0; i < orig_len; i++) {
        assert(decompressed[i] == 'A');
    }
    inflateEnd(&strm);
    free(decompressed);
}

static void
test_gzip_sync_happy(void)
{
    printf("Testing gzip sync happy path...\n");
    csilk_ctx_t* c = run_gzip(0, 2000, "gzip", NULL, NULL);
    assert_valid_gzip(c, 2000);
    csilk_test_ctx_free(c);
    printf("sync happy path passed!\n");
}

static void
test_gzip_async_callbacks_direct(void)
{
    printf("Testing gzip async work/after callbacks (direct, no thread pool)...\n");
    csilk_ctx_t* c = csilk_test_ctx_new();
    /* Leave _internal_client NULL: the real after-work callback's
     * _csilk_ctx_async_ref_decr() is a guarded no-op then, and we never
     * increment, so no client struct is dereferenced. (Binding a single char
     * and letting ref-count atomics run on it would corrupt memory.) */

    char* body = malloc(50000);
    assert(body != NULL);
    for (int i = 0; i < 50000; i++) {
        body[i] = 'A';
    }
    csilk_ctx_set_response_body(c, body, 50000, 1);
    csilk_status(c, CSILK_STATUS_OK);

    /* Replicate the middleware's async orchestration on the current thread so
     * the real work/after callbacks are exercised without spawning the
     * persistent libuv thread pool (which would outlive main() under ASAN). */
    gzip_async_state_t* st = calloc(1, sizeof(gzip_async_state_t));
    assert(st != NULL);
    csilk_set(c, "gzip_state", st);

    csilk_io_work_t* req = _csilk_get_work_req(c);
    req->data = c;

    _csilk_gzip_work_cb(req);
    _csilk_gzip_after_work_cb(req, 0);

    assert_valid_gzip(c, 50000);
    csilk_test_ctx_free(c);
    printf("async callbacks direct passed!\n");
}

static void
test_gzip_skip_empty_body(void)
{
    printf("Testing gzip skip empty body...\n");
    csilk_ctx_t* c = run_gzip(0, 0, "gzip", NULL, NULL);
    size_t       body_len;
    const char*  body = csilk_ctx_get_response_body(c, &body_len);
    assert(body_len == 0 || body == NULL);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);
    printf("skip empty body passed!\n");
}

static void
test_gzip_skip_already_encoded(void)
{
    printf("Testing gzip skip already-encoded...\n");
    csilk_ctx_t* c = run_gzip(0, 2000, "gzip", "br", NULL);
    /* The middleware sees a request Content-Encoding of "br" and skips, so
     * the response body is untouched (still the original 2000 A's) and no
     * gzip response encoding is applied. */
    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(c, &body_len);
    assert(body_len == 2000);
    assert(body != NULL);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);
    printf("skip already-encoded passed!\n");
}

static void
test_gzip_skip_incompressible(void)
{
    printf("Testing gzip skip incompressible content-type...\n");
    csilk_ctx_t* c = run_gzip(0, 2000, "gzip", NULL, "image/png");
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);
    printf("skip incompressible passed!\n");
}

static void
test_gzip_skip_no_accept_encoding(void)
{
    printf("Testing gzip skip missing Accept-Encoding gzip/deflate...\n");
    csilk_ctx_t* c = run_gzip(0, 2000, "br", NULL, NULL);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    /* Caches still must key on Accept-Encoding. */
    const char* vary = csilk_ctx_get_response_header(c, "Vary");
    assert(vary != NULL && strstr(vary, "Accept-Encoding") != NULL);
    csilk_test_ctx_free(c);
    printf("skip no accept-encoding passed!\n");
}

static void
test_gzip_skip_below_min_length(void)
{
    printf("Testing gzip skip body below minimum length...\n");
    csilk_ctx_t* c = run_gzip(0, 100, "gzip", NULL, NULL);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    const char* vary = csilk_ctx_get_response_header(c, "Vary");
    assert(vary != NULL && strstr(vary, "Accept-Encoding") != NULL);
    csilk_test_ctx_free(c);
    printf("skip below min length passed!\n");
}

static void
test_gzip_accept_encoding_negotiation(void)
{
    printf("Testing gzip Accept-Encoding qvalue negotiation...\n");

    /* Explicit refusal: gzip;q=0 must not be compressed. */
    csilk_ctx_t* c = run_gzip(0, 2000, "gzip;q=0", NULL, NULL);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);

    /* Wildcard consent allows gzip. */
    c = run_gzip(0, 2000, "*", NULL, NULL);
    assert_valid_gzip(c, 2000);
    csilk_test_ctx_free(c);

    /* Non-zero qvalue allows gzip, case-insensitive token. */
    c = run_gzip(0, 2000, "GZIP; q=0.5", NULL, NULL);
    assert_valid_gzip(c, 2000);
    csilk_test_ctx_free(c);

    /* An explicit gzip;q=0 overrides a wildcard grant. */
    c = run_gzip(0, 2000, "gzip;q=0, *", NULL, NULL);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);

    /* A token that merely contains "gzip" is not gzip. */
    c = run_gzip(0, 2000, "x-gzip", NULL, NULL);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);

    printf("Accept-Encoding qvalue negotiation passed!\n");
}

static void
test_gzip_skip_incompressible_payload_sync_and_async(void)
{
    printf("Testing gzip skip incompressible pseudo-random payload (sync & async)...\n");

    /* 1. Sync inline path (< 32768 bytes) */
    g_mock_incompressible = 1;
    csilk_ctx_t* c_sync = run_gzip(0, 2048, "gzip", NULL, NULL);
    g_mock_incompressible = 0;
    size_t      sync_len = 0;
    const char* sync_body = csilk_ctx_get_response_body(c_sync, &sync_len);
    assert(sync_len == 2048);
    assert(sync_body != NULL);
    assert(csilk_ctx_get_response_header(c_sync, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c_sync);

    /* 2. Async work/after callback path (>= 32768 bytes) */
    csilk_ctx_t* c_async = csilk_test_ctx_new();
    char*        raw = malloc(40000);
    assert(raw != NULL);
    fill_xorshift64(raw, 40000);
    csilk_ctx_set_response_body(c_async, raw, 40000, 1);
    csilk_status(c_async, CSILK_STATUS_OK);

    gzip_async_state_t* st = calloc(1, sizeof(gzip_async_state_t));
    assert(st != NULL);
    csilk_set(c_async, "gzip_state", st);

    csilk_io_work_t* req = _csilk_get_work_req(c_async);
    req->data = c_async;
    _csilk_gzip_work_cb(req);
    _csilk_gzip_after_work_cb(req, 0);

    size_t      async_len = 0;
    const char* async_body = csilk_ctx_get_response_body(c_async, &async_len);
    assert(async_len == 40000);
    assert(async_body != NULL);
    assert(csilk_ctx_get_response_header(c_async, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c_async);

    printf("skip incompressible pseudo-random payload passed!\n");
}

static void
assert_valid_deflate(csilk_ctx_t* c, size_t orig_len)
{
    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(c, &body_len);
    const char* ce = csilk_ctx_get_response_header(c, "Content-Encoding");
    assert(ce != NULL && strcmp(ce, "deflate") == 0);
    assert(body_len > 0 && body_len < orig_len);

    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    assert(inflateInit2(&strm, 15) == Z_OK);
    char* out = malloc(orig_len + 1);
    assert(out != NULL);
    strm.next_in = (Bytef*)body;
    strm.avail_in = (uInt)body_len;
    strm.next_out = (Bytef*)out;
    strm.avail_out = (uInt)orig_len + 1;
    assert(inflate(&strm, Z_FINISH) == Z_STREAM_END);
    assert(strm.total_out == orig_len);
    inflateEnd(&strm);
    free(out);
}

static void
resp_etag_svg_handler(csilk_ctx_t* c)
{
    mock_handler(c);
    csilk_ctx_set_header(c, "Content-Type", "image/svg+xml");
    csilk_ctx_set_header(c, "ETag", "\"abc\"");
    csilk_ctx_set_header(c, "Vary", "Origin");
}

static void
resp_204_handler(csilk_ctx_t* c)
{
    mock_handler(c);
    csilk_status(c, CSILK_STATUS_NO_CONTENT);
}

static void
test_gzip_deflate_etag_and_vary(void)
{
    printf("Testing deflate negotiation, qvalue order, ETag weakening, and Vary merge...\n");

    /* 1. Explicit deflate */
    csilk_ctx_t* c = run_gzip(0, 2000, "deflate", NULL, NULL);
    assert_valid_deflate(c, 2000);
    csilk_test_ctx_free(c);

    /* 2. qvalue ordering: gzip;q=0.5, deflate;q=0.9 -> deflate */
    c = run_gzip(0, 2000, "gzip;q=0.5, deflate;q=0.9", NULL, NULL);
    assert_valid_deflate(c, 2000);
    csilk_test_ctx_free(c);

    /* 3. gzip;q=0, deflate -> deflate */
    c = run_gzip(0, 2000, "gzip;q=0, deflate", NULL, NULL);
    assert_valid_deflate(c, 2000);
    csilk_test_ctx_free(c);

    /* 4. Tie prefers gzip */
    c = run_gzip(0, 2000, "deflate, gzip", NULL, NULL);
    assert_valid_gzip(c, 2000);
    csilk_test_ctx_free(c);

    /* 5. font/woff2 skipped */
    c = run_gzip(0, 2000, "gzip", NULL, "font/woff2");
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);

    /* 6. image/svg+xml compressed, strong ETag weakened, Vary: Origin preserved */
    g_mock_body_len = 2000;
    c = csilk_test_ctx_new();
    csilk_handler_t h_svg[] = {csilk_gzip_middleware, resp_etag_svg_handler, nullptr};
    csilk_test_ctx_set_handlers(c, h_svg);
    csilk_ctx_set_request_header(c, "Accept-Encoding", "gzip");
    csilk_next(c);
    assert_valid_gzip(c, 2000);
    const char* etag = csilk_ctx_get_response_header(c, "ETag");
    assert(etag != NULL && strcmp(etag, "W/\"abc\"") == 0);
    const char* vary = csilk_ctx_get_response_header(c, "Vary");
    assert(vary != NULL && strcmp(vary, "Origin, Accept-Encoding") == 0);
    csilk_test_ctx_free(c);

    /* 7. 204 No Content skipped */
    g_mock_body_len = 2000;
    c = csilk_test_ctx_new();
    csilk_handler_t h_204[] = {csilk_gzip_middleware, resp_204_handler, nullptr};
    csilk_test_ctx_set_handlers(c, h_204);
    csilk_ctx_set_request_header(c, "Accept-Encoding", "gzip");
    csilk_next(c);
    assert(csilk_ctx_get_response_header(c, "Content-Encoding") == NULL);
    csilk_test_ctx_free(c);

    printf("deflate, ETag weakening, and Vary merge passed!\n");
}

int
main(void)
{
    setbuf(stdout, NULL);
    printf("Testing Gzip Middleware...\n");
    test_gzip_sync_happy();
    test_gzip_async_callbacks_direct();
    test_gzip_skip_empty_body();
    test_gzip_skip_already_encoded();
    test_gzip_skip_incompressible();
    test_gzip_skip_no_accept_encoding();
    test_gzip_skip_below_min_length();
    test_gzip_accept_encoding_negotiation();
    test_gzip_skip_incompressible_payload_sync_and_async();
    test_gzip_deflate_etag_and_vary();
    printf("test_gzip: ALL PASSED\n");
    return 0;
}