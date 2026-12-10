#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"

static void test_multipart_non_nul_heap_body(void);
static void test_multipart_quoted_boundary_and_preamble(void);
static void test_multipart_rfc5987_and_case_headers(void);
static void test_multipart_malformed_cases(void);

static int    part_count = 0;
static char   last_name[128];
static char   last_filename[256];
static char   last_content_type[64];
static size_t last_data_len = 0;

static void
reset_counters()
{
    part_count = 0;
    last_name[0] = '\0';
    last_filename[0] = '\0';
    last_content_type[0] = '\0';
    last_data_len = 0;
}

static void
collect_part(csilk_multipart_part_t* part)
{
    part_count++;
    snprintf(last_name, sizeof(last_name), "%s", part->name);
    snprintf(last_filename, sizeof(last_filename), "%s", part->filename);
    snprintf(last_content_type, sizeof(last_content_type), "%s", part->content_type);
    last_data_len = part->data_len;
}

static void
test_multipart_simple()
{
    printf("Testing multipart parse simple...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    const char* body = "--boundary123\r\n"
                       "Content-Disposition: form-data; name=\"field1\"\r\n"
                       "\r\n"
                       "value1\r\n"
                       "--boundary123--\r\n";
    size_t      body_len = strlen(body);

    csilk_test_ctx_set_body(ctx, body, body_len);

    /* Set Content-Type directly via csilk_ctx_set_request_header */
    csilk_ctx_set_request_header(ctx, "Content-Type", "multipart/form-data; boundary=boundary123");

    /* Verify the header is set */
    const char* ct = csilk_ctx_get_header(ctx, "Content-Type");
    assert(ct != nullptr);
    assert(strstr(ct, "boundary=boundary123") != nullptr);

    reset_counters();
    csilk_multipart_parse(ctx, collect_part);
    assert(part_count == 1);
    assert(strcmp(last_name, "field1") == 0);
    assert(last_data_len == 6);

    csilk_test_ctx_free(ctx);
    printf("Multipart simple test passed!\n");
}

static void
test_multipart_file()
{
    printf("Testing multipart parse with file...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    const char* body = "--boundary123\r\n"
                       "Content-Disposition: form-data; name=\"file\"; "
                       "filename=\"test.txt\"\r\n"
                       "Content-Type: text/plain\r\n"
                       "\r\n"
                       "Hello, World!\r\n"
                       "--boundary123--\r\n";
    size_t      body_len = strlen(body);

    csilk_test_ctx_set_body(ctx, body, body_len);

    csilk_ctx_set_request_header(ctx, "Content-Type", "multipart/form-data; boundary=boundary123");

    reset_counters();
    csilk_multipart_parse(ctx, collect_part);
    assert(part_count == 1);
    assert(strcmp(last_name, "file") == 0);
    assert(strcmp(last_filename, "test.txt") == 0);
    assert(last_data_len == 13);

    csilk_test_ctx_free(ctx);
    printf("Multipart file test passed!\n");
}

static void
test_multipart_missing_content_type()
{
    printf("Testing multipart with missing Content-Type...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_test_ctx_set_body(ctx, "test", 4);

    reset_counters();
    csilk_multipart_parse(ctx, collect_part);
    assert(part_count == 0);

    csilk_test_ctx_free(ctx);
    printf("Multipart missing Content-Type test passed!\n");
}

static void
test_multipart_null_body()
{
    printf("Testing multipart with nullptr body...\n");
    csilk_multipart_parse(nullptr, collect_part);

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_multipart_parse(ctx, collect_part);
    csilk_test_ctx_free(ctx);

    printf("Multipart null body test passed!\n");
}

int
main()
{
    test_multipart_simple();
    test_multipart_file();
    test_multipart_missing_content_type();
    test_multipart_null_body();
    test_multipart_non_nul_heap_body();
    test_multipart_quoted_boundary_and_preamble();
    test_multipart_rfc5987_and_case_headers();
    test_multipart_malformed_cases();
    printf("test_multipart: ALL PASSED\n");
    return 0;
}

static void
test_multipart_quoted_boundary_and_preamble(void)
{
    printf("Testing multipart quoted boundary and RFC 2046 preamble...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    const char*  body = "This is a preamble ignored per RFC 2046.\r\n"
                        "--my; bound=1\r\n"
                        "Content-Disposition: form-data; name=\"alpha\"\r\n"
                        "\r\n"
                        "one\r\n"
                        "--my; bound=1\r\n"
                        "Content-Disposition: form-data; name=\"empty\"\r\n"
                        "\r\n"
                        "\r\n"
                        "--my; bound=1--\r\n";
    csilk_test_ctx_set_body(ctx, body, strlen(body));
    csilk_ctx_set_request_header(
        ctx, "Content-Type", "Multipart/Form-Data; charset=utf-8; BOUNDARY=\"my; bound=1\"");

    reset_counters();
    csilk_multipart_parse(ctx, collect_part);
    assert(part_count == 2);
    assert(strcmp(last_name, "empty") == 0);
    assert(last_data_len == 0);
    csilk_test_ctx_free(ctx);

    /* Immediate closing boundary -> 0 parts */
    ctx = csilk_test_ctx_new();
    const char* empty_body = "--b0--\r\n";
    csilk_test_ctx_set_body(ctx, empty_body, strlen(empty_body));
    csilk_ctx_set_request_header(ctx, "Content-Type", "multipart/form-data; boundary=b0");
    reset_counters();
    csilk_multipart_parse(ctx, collect_part);
    assert(part_count == 0);
    csilk_test_ctx_free(ctx);
    printf("Multipart quoted boundary and preamble test passed!\n");
}

static void
test_multipart_rfc5987_and_case_headers(void)
{
    printf("Testing multipart RFC 5987 filename* and case-insensitive headers...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    /* Also verify filename= without name= does not falsely populate part.name */
    const char* body = "--b2\n"
                       "content-disposition: form-data; filename=\"fallback.txt\"; "
                       "filename*=UTF-8''%E4%B8%AD%E6%96%87.txt\n"
                       "content-type: application/octet-stream\n"
                       "\n"
                       "abc\n"
                       "--b2--\n";
    csilk_test_ctx_set_body(ctx, body, strlen(body));
    csilk_ctx_set_request_header(ctx, "Content-Type", "multipart/form-data; boundary=b2");

    reset_counters();
    csilk_multipart_parse(ctx, collect_part);
    assert(part_count == 1);
    assert(last_name[0] == '\0');
    assert(strcmp(last_filename, "\xE4\xB8\xAD\xE6\x96\x87.txt") == 0);
    assert(strcmp(last_content_type, "application/octet-stream") == 0);
    assert(last_data_len == 3);
    csilk_test_ctx_free(ctx);
    printf("Multipart RFC 5987 and case headers test passed!\n");
}

static void
test_multipart_malformed_cases(void)
{
    printf("Testing multipart malformed Content-Type / boundary cases...\n");
    const char* bad_cts[] = {
        "multipart/form-data; boundary=",
        "multipart/form-data; boundary=\"unterminated",
        "multipart/form-data; "
        "boundary=01234567890123456789012345678901234567890123456789012345678901234567890",
        "application/json; boundary=b1",
    };
    for (size_t i = 0; i < sizeof(bad_cts) / sizeof(bad_cts[0]); i++) {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_test_ctx_set_body(ctx, "--b1\r\n\r\nx\r\n--b1--\r\n", 19);
        csilk_ctx_set_request_header(ctx, "Content-Type", bad_cts[i]);
        reset_counters();
        csilk_multipart_parse(ctx, collect_part);
        assert(part_count == 0);
        csilk_test_ctx_free(ctx);
    }
    printf("Multipart malformed cases test passed!\n");
}

static void
test_multipart_non_nul_heap_body(void)
{
    printf("Testing multipart parse with exact non-NUL heap buffer...\n");
    const char* raw = "--b1\r\n"
                      "Content-Disposition: form-data; name=\"f\"\r\n"
                      "\r\n"
                      "val\r\n"
                      "--b1--\r\n";
    size_t      len = strlen(raw);
    char*       buf = malloc(len);
    assert(buf != nullptr);
    memcpy(buf, raw, len);

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_test_ctx_set_body(ctx, buf, len);
    csilk_ctx_set_request_header(ctx, "Content-Type", "multipart/form-data; boundary=b1");

    reset_counters();
    csilk_multipart_parse(ctx, collect_part);
    assert(part_count == 1);
    assert(strcmp(last_name, "f") == 0);
    assert(last_data_len == 3);

    csilk_test_ctx_free(ctx);
    free(buf);
    printf("Multipart non-NUL heap buffer test passed!\n");
}
