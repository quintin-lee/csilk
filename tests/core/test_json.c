#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal/internal.h"
#include "csilk/csilk.h"
#include "csilk/test/test.h"

void
test_bind_json()
{
    printf("Testing csilk_bind_json...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    const char*  body = "{\"key\": \"value\"}";
    csilk_test_ctx_set_body(ctx, body, strlen(body));

    csilk_json_t* json = csilk_bind_json(ctx);
    assert(json != nullptr);

    csilk_json_t* val = csilk_json_get(json, "key");
    assert(val != nullptr);
    assert(strcmp(csilk_json_string_value(val), "value") == 0);

    csilk_json_free(json);
    csilk_test_ctx_free(ctx);
    printf("csilk_bind_json test passed.\n");
}

void
test_json_response()
{
    printf("Testing csilk_json...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_json_t* json = csilk_json_object();
    csilk_json_add_string(json, "status", "ok");

    csilk_json(ctx, CSILK_STATUS_OK, json);

    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_OK);
    size_t      len;
    const char* body = csilk_ctx_get_response_body(ctx, &len);
    assert(body != nullptr);
    // Note: csilk_ctx_set_header is not implemented for checking, but we rely on
    // csilk_json implementation The body should be "{"status":"ok"}"
    assert(strstr(body, "\"status\":\"ok\"") != nullptr);

    csilk_test_ctx_free(ctx);
    printf("csilk_json test passed.\n");
}

void
test_bind_json_err()
{
    printf("Testing csilk_bind_json_err...\n");

    csilk_ctx_t* ctx = csilk_test_ctx_new();

    const char*   err = nullptr;
    csilk_json_t* json = csilk_bind_json_err(nullptr, &err);
    assert(json == nullptr);
    assert(err != nullptr);

    json = csilk_bind_json_err(ctx, &err);
    assert(json == nullptr);
    assert(err != nullptr);
    assert(strcmp(err, "No request body") == 0);

    const char* body1 = "invalid json {{{";
    csilk_test_ctx_set_body(ctx, body1, strlen(body1));
    json = csilk_bind_json_err(ctx, &err);
    assert(json == nullptr);
    assert(err != nullptr);

    const char* body2 = "{\"valid\": true}";
    csilk_test_ctx_set_body(ctx, body2, strlen(body2));
    json = csilk_bind_json_err(ctx, &err);
    assert(json != nullptr);
    assert(csilk_json_is_true(csilk_json_get(json, "valid")));
    csilk_json_free(json);

    csilk_test_ctx_free(ctx);
    printf("csilk_bind_json_err passed!\n");
}

void
test_json_error()
{
    printf("Testing csilk_json_error...\n");

    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_json_error(ctx, CSILK_STATUS_NOT_FOUND, "Not found");
    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_NOT_FOUND);
    size_t      len;
    const char* body = csilk_ctx_get_response_body(ctx, &len);
    assert(body != nullptr);
    assert(strstr(body, "\"error\"") != nullptr);
    assert(strstr(body, "Not found") != nullptr);
    csilk_test_ctx_free(ctx);

    ctx = csilk_test_ctx_new();
    csilk_json_error(ctx, CSILK_STATUS_INTERNAL_SERVER_ERROR, nullptr);
    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_INTERNAL_SERVER_ERROR);
    body = csilk_ctx_get_response_body(ctx, &len);
    assert(strstr(body, "Unknown error") != nullptr);
    csilk_test_ctx_free(ctx);

    csilk_json_error(nullptr, CSILK_STATUS_BAD_REQUEST, "should not crash");
    printf("csilk_json_error passed!\n");
}

void
test_json_64bit_int_and_zero_leak_views(void)
{
    printf("Testing 64-bit JSON ints and zero-leak scratch views...\n");
    const char*   raw = "{\"big\":9007199254740993,\"neg\":-5000000000,\"k\":123}";
    csilk_json_t* doc = csilk_json_parse(raw);
    assert(doc != nullptr);

    assert(csilk_json_get_int(doc, "big") == 9007199254740993LL);
    assert(csilk_json_get_int(doc, "neg") == -5000000000LL);

    const csilk_json_t* big_v = csilk_json_get(doc, "big");
    assert(csilk_json_int_value(big_v) == 9007199254740993LL);
    const csilk_json_t* neg_v = csilk_json_get(doc, "neg");
    assert(csilk_json_int_value(neg_v) == -5000000000LL);

    /* Wrap the 64-slot scratch ring multiple times without freeing views */
    for (int i = 0; i < 300; i++) {
        csilk_json_t* v = csilk_json_get(doc, "k");
        assert(v != nullptr);
        assert(csilk_json_int_value(v) == 123);
    }

    csilk_json_free(doc);
    printf("test_json_64bit_int_and_zero_leak_views passed!\n");
}

int
main()
{
    test_bind_json();
    test_json_response();
    test_bind_json_err();
    test_json_error();
    test_json_64bit_int_and_zero_leak_views();
    printf("All JSON tests passed!\n");
    return 0;
}
