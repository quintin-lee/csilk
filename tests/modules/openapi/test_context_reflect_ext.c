#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/openapi/reflect.h"
#include "csilk/test/test.h"

typedef struct {
    int  id;
    char name[32];
} reflect_test_t;

#define REFLECT_TEST_MAP(X)                                                                        \
    X(reflect_test_t, id, CSILK_TYPE_INT32, sizeof(int32_t), 0, false, nullptr)                    \
    X(reflect_test_t, name, CSILK_TYPE_STRING, 32, 0, false, nullptr)

// Setup type map for _Generic (if used by macros)
#undef CSILK_USER_TYPE_MAP
#define CSILK_USER_TYPE_MAP , reflect_test_t : "reflect_test_t"

CSILK_REGISTER_REFLECT(reflect_test_t, REFLECT_TEST_MAP)

int
main()
{
    printf("Testing context reflection boundary cases (T2 reflection engine)...\n");

    reflect_test_t data = {0};

    // 1. Null JSON / target guards (former T1 csilk_bind_reflect nullptr checks;
    //    the T1 ctx wrappers were removed at SOVERSION 5, C6d)
    assert(csilk_json_unmarshal("reflect_test_t", nullptr, &data) == 0);
    char empty_json[] = "";
    assert(csilk_json_unmarshal("reflect_test_t", empty_json, &data) == 0);
    assert(csilk_json_unmarshal(nullptr, "{\"id\":1}", &data) == 0);

    // 2. Unregistered type
    assert(csilk_json_unmarshal("non_existent", "{\"id\":1}", &data) == 0);

    // 3. Malformed JSON
    assert(csilk_json_unmarshal("reflect_test_t", "{\"id\":", &data) == 0);

    // 4. Happy path (bounded JSON payload)
    reflect_test_t out = {0};
    const char*    valid = "{\"id\":77,\"name\":\"bounded\"}";
    assert(csilk_json_unmarshal("reflect_test_t", valid, &out) == 1);
    assert(out.id == 77);
    assert(strcmp(out.name, "bounded") == 0);

    // 5. csilk_json_marshal null / unregistered guards
    //    (former T1 csilk_json_reflect nullptr checks)
    assert(csilk_json_marshal("reflect_test_t", nullptr) == nullptr);
    assert(csilk_json_marshal("non_existent", &data) == nullptr);

    // 6. csilk_json_marshal with registered type
    data.id = 42;
    char* json = csilk_json_marshal("reflect_test_t", &data);
    assert(json != nullptr);
    assert(strstr(json, "42") != nullptr);
    free(json);

    // 7. Arena marshal round-trip
    csilk_arena_t* arena = csilk_arena_new(1024);
    assert(arena != nullptr);
    data.id = 7;
    size_t out_len = 0;
    char*  arena_json = csilk_json_marshal_arena(arena, "reflect_test_t", &data, &out_len);
    assert(arena_json != nullptr && out_len > 0);
    assert(strstr(arena_json, "7") != nullptr);
    csilk_arena_free(arena);

    printf("test_context_reflect_ext: PASS\n");
    return 0;
}
