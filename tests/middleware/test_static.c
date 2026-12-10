#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"

// Mock _csilk_send_response
void
_csilk_send_response(csilk_ctx_t* c)
{
    (void)c;
}

static void
write_test_file(const char* path, const char* content)
{
    FILE* f = fopen(path, "w");
    assert(f != nullptr);
    fputs(content, f);
    fclose(f);
}

static void
setup_test_file()
{
    csilk_test_mkdir("./test_public");
    write_test_file("./test_public/hello.txt", "Hello, Csilk!");
    write_test_file("./test_public/data.json", "{\"ok\":true}");
    write_test_file("./test_public/icon.svg", "<svg/>");
    write_test_file("./test_public/font.woff2", "wOF2");
    write_test_file("./test_public/mod.wasm", "\x00asm");
    write_test_file("./test_public/UPPER.HTML", "<h1>Hi</h1>");
    write_test_file("./test_public/app.js", "console.log(1);");
    write_test_file("./test_public/app.js.gz", "GZIP_BYTES");
    write_test_file("./test_public/app.js.br", "BR_BYTES");
}

void
test_static_serves_file()
{
    printf("Testing static file serve...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_set(ctx, "static_prefix", "/static");
    csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");

    csilk_static(ctx, "./test_public");

    assert(csilk_is_async(ctx) == 1);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);

    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
    assert(csilk_ctx_get_file_fd(ctx) != -1);

    csilk_test_ctx_free(ctx);
    printf("test_static_serves_file passed\n");
}

void
test_static_traversal_blocked()
{
    printf("Testing static file traversal protection...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_set(ctx, "static_prefix", "/static");
    csilk_test_ctx_set_request(ctx, "GET", "/static/../secrets.txt");

    csilk_static(ctx, "./test_public");

    assert(csilk_is_async(ctx) == 1);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);

    // Should be blocked with 403 Forbidden (path traversal detected)
    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_FORBIDDEN);

    csilk_test_ctx_free(ctx);
    printf("test_static_traversal_blocked passed\n");
}

void
test_static_range_first_5()
{
    printf("Testing static file Range request (0-4)...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_set(ctx, "static_prefix", "/static");
    csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
    csilk_ctx_set_request_header(ctx, "Range", "bytes=0-4");

    csilk_static(ctx, "./test_public");

    assert(csilk_is_async(ctx) == 1);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);

    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_PARTIAL_CONTENT);
    const char* cr = csilk_ctx_get_response_header(ctx, "Content-Range");
    assert(cr != nullptr && strncmp(cr, "bytes 0-4/", 10) == 0);

    csilk_test_ctx_free(ctx);
    printf("test_static_range_first_5 passed\n");
}

void
test_static_range_middle()
{
    printf("Testing static file Range request (7-11)...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_set(ctx, "static_prefix", "/static");
    csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
    csilk_ctx_set_request_header(ctx, "Range", "bytes=7-11");

    csilk_static(ctx, "./test_public");

    assert(csilk_is_async(ctx) == 1);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);

    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_PARTIAL_CONTENT);
    const char* cr = csilk_ctx_get_response_header(ctx, "Content-Range");
    assert(cr != nullptr && strncmp(cr, "bytes 7-11/", 10) == 0);

    csilk_test_ctx_free(ctx);
    printf("test_static_range_middle passed\n");
}

void
test_static_range_invalid()
{
    printf("Testing static file invalid Range request...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_set(ctx, "static_prefix", "/static");
    csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
    csilk_ctx_set_request_header(ctx, "Range", "bytes=50-100");

    csilk_static(ctx, "./test_public");

    assert(csilk_is_async(ctx) == 1);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);

    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_RANGE_NOT_SATISFIABLE);

    csilk_test_ctx_free(ctx);
    printf("test_static_range_invalid passed\n");
}

void
test_static_range_suffix()
{
    printf("Testing static file suffix Range request (bytes=-6)...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_set(ctx, "static_prefix", "/static");
    csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
    /* "Hello, Csilk!" is 13 bytes. bytes=-6 should return bytes 7-12/13 */
    csilk_ctx_set_request_header(ctx, "Range", "bytes=-6");

    csilk_static(ctx, "./test_public");

    assert(csilk_is_async(ctx) == 1);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);

    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_PARTIAL_CONTENT);
    const char* cr = csilk_ctx_get_response_header(ctx, "Content-Range");
    assert(cr != nullptr && strncmp(cr, "bytes 7-12/13", 13) == 0);

    csilk_test_ctx_free(ctx);
    printf("test_static_range_suffix passed\n");
}

void
test_static_directory_rejected()
{
    printf("Testing static file directory request rejected (S_ISREG)...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_set(ctx, "static_prefix", "/static");
    csilk_test_ctx_set_request(ctx, "GET", "/static");

    csilk_static(ctx, "./test_public");

    assert(csilk_is_async(ctx) == 1);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);

    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_FORBIDDEN);

    csilk_test_ctx_free(ctx);
    printf("test_static_directory_rejected passed\n");
}

static void
test_static_mime_types(void)
{
    printf("Testing static expanded MIME types...\n");
    const struct {
        const char* path;
        const char* expected_mime;
    } cases[] = {
        {"/static/data.json",  "application/json; charset=utf-8"},
        {"/static/icon.svg",   "image/svg+xml"                  },
        {"/static/font.woff2", "font/woff2"                     },
        {"/static/mod.wasm",   "application/wasm"               },
        {"/static/UPPER.HTML", "text/html; charset=utf-8"       },
        {"/static/hello.txt",  "text/plain; charset=utf-8"      },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", cases[i].path);
        csilk_static(ctx, "./test_public");
        assert(csilk_is_async(ctx) == 1);
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
        const char* ct = csilk_ctx_get_response_header(ctx, "Content-Type");
        assert(ct != nullptr && strcmp(ct, cases[i].expected_mime) == 0);
        csilk_test_ctx_free(ctx);
    }
    printf("test_static_mime_types passed\n");
}

static void
test_static_etag_and_304(void)
{
    printf("Testing static ETag, Last-Modified, and 304 Not Modified...\n");
    char etag_buf[64] = {0};
    char lm_buf[64] = {0};

    /* 1. Fetch 200 OK and capture ETag + Last-Modified */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
        csilk_static(ctx, "./test_public");
        assert(csilk_is_async(ctx) == 1);
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
        const char* etag = csilk_ctx_get_response_header(ctx, "ETag");
        const char* lm = csilk_ctx_get_response_header(ctx, "Last-Modified");
        assert(etag != nullptr && etag[0] == '"');
        assert(lm != nullptr && strstr(lm, " GMT") != nullptr);
        snprintf(etag_buf, sizeof(etag_buf), "%s", etag);
        snprintf(lm_buf, sizeof(lm_buf), "%s", lm);
        csilk_test_ctx_free(ctx);
    }

    /* 2. Exact If-None-Match -> 304 */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
        csilk_ctx_set_request_header(ctx, "If-None-Match", etag_buf);
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_NOT_MODIFIED);
        assert(csilk_ctx_get_file_fd(ctx) == -1);
        csilk_test_ctx_free(ctx);
    }

    /* 3. Weak W/ If-None-Match in comma list -> 304 */
    {
        char         list_hdr[128];
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        snprintf(list_hdr, sizeof(list_hdr), "\"other\", W/%s", etag_buf);
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
        csilk_ctx_set_request_header(ctx, "If-None-Match", list_hdr);
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_NOT_MODIFIED);
        assert(csilk_ctx_get_file_fd(ctx) == -1);
        csilk_test_ctx_free(ctx);
    }

    /* 4. If-None-Match mismatch beats matching If-Modified-Since (RFC 9110) -> 200 */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
        csilk_ctx_set_request_header(ctx, "If-None-Match", "\"stale-etag\"");
        csilk_ctx_set_request_header(ctx, "If-Modified-Since", "Tue, 19 Jan 2038 03:14:07 GMT");
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
        assert(csilk_ctx_get_file_fd(ctx) != -1);
        csilk_test_ctx_free(ctx);
    }

    /* 5. If-Modified-Since exact/future -> 304; past -> 200 */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
        csilk_ctx_set_request_header(ctx, "If-Modified-Since", lm_buf);
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_NOT_MODIFIED);
        csilk_test_ctx_free(ctx);

        ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/hello.txt");
        csilk_ctx_set_request_header(ctx, "If-Modified-Since", "Thu, 01 Jan 1970 00:00:01 GMT");
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
        csilk_test_ctx_free(ctx);
    }
    printf("test_static_etag_and_304 passed\n");
}

static void
test_static_precompressed_negotiation(void)
{
    printf("Testing static pre-compressed .br / .gz negotiation...\n");

    /* 1. Accept-Encoding: gzip, br -> prefers .br while keeping JS Content-Type */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/app.js");
        csilk_ctx_set_request_header(ctx, "Accept-Encoding", "gzip, br");
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
        const char* ce = csilk_ctx_get_response_header(ctx, "Content-Encoding");
        const char* ct = csilk_ctx_get_response_header(ctx, "Content-Type");
        const char* vary = csilk_ctx_get_response_header(ctx, "Vary");
        assert(ce != nullptr && strcmp(ce, "br") == 0);
        assert(ct != nullptr && strcmp(ct, "application/javascript; charset=utf-8") == 0);
        assert(vary != nullptr && strcmp(vary, "Accept-Encoding") == 0);
        csilk_test_ctx_free(ctx);
    }

    /* 2. br;q=0, gzip -> falls back to .gz */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/app.js");
        csilk_ctx_set_request_header(ctx, "Accept-Encoding", "br;q=0, gzip");
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
        const char* ce = csilk_ctx_get_response_header(ctx, "Content-Encoding");
        assert(ce != nullptr && strcmp(ce, "gzip") == 0);
        csilk_test_ctx_free(ctx);
    }

    /* 3. Range request bypasses pre-compressed files and serves original 206 */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_set(ctx, "static_prefix", "/static");
        csilk_test_ctx_set_request(ctx, "GET", "/static/app.js");
        csilk_ctx_set_request_header(ctx, "Accept-Encoding", "br, gzip");
        csilk_ctx_set_request_header(ctx, "Range", "bytes=0-6");
        csilk_static(ctx, "./test_public");
        csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_PARTIAL_CONTENT);
        assert(csilk_ctx_get_response_header(ctx, "Content-Encoding") == nullptr);
        csilk_test_ctx_free(ctx);
    }
    printf("test_static_precompressed_negotiation passed\n");
}

int
main()
{
    setup_test_file();
    test_static_serves_file();
    test_static_traversal_blocked();
    test_static_range_first_5();
    test_static_range_middle();
    test_static_range_invalid();
    test_static_range_suffix();
    test_static_directory_rejected();
    test_static_mime_types();
    test_static_etag_and_304();
    test_static_precompressed_negotiation();

    remove("./test_public/hello.txt");
    remove("./test_public/data.json");
    remove("./test_public/icon.svg");
    remove("./test_public/font.woff2");
    remove("./test_public/mod.wasm");
    remove("./test_public/UPPER.HTML");
    remove("./test_public/app.js");
    remove("./test_public/app.js.gz");
    remove("./test_public/app.js.br");
    csilk_test_rmdir("./test_public");
    return 0;
}
