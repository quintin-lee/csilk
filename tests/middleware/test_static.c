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
setup_test_file()
{
    csilk_test_mkdir("./test_public");
    FILE* f = fopen("./test_public/hello.txt", "w");
    if (!f) {
        return;
    }
    fputs("Hello, Csilk!", f);
    fclose(f);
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

    remove("./test_public/hello.txt");
    csilk_test_rmdir("./test_public");
    return 0;
}
