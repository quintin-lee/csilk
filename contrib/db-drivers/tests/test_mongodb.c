#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/drivers/db.h"
#include "csilk/drivers/db_extra.h"

void
test_mongodb_basic(void)
{
#ifndef HAS_MONGODB
    printf("test_mongodb_basic: SKIPPED (HAS_MONGODB not defined)\n");
    return;
#else
    csilk_db_init();
    csilk_db_drivers_init();

    // Standard local MongoDB URI
    const char* uri = getenv("CSILK_TEST_MONGODB_URI");
    if (!uri || strlen(uri) == 0) {
        uri = "mongodb://127.0.0.1:27017/csilk_test";
    }
    csilk_db_pool_t* pool = csilk_db_pool_new("mongodb", uri);

    if (!pool) {
        if (getenv("CSILK_TEST_MONGODB_REQUIRED")) {
            fprintf(
                stderr, "test_mongodb_basic: FAILED to connect to required MongoDB at %s\n", uri);
            assert(pool != nullptr);
        }
        printf("test_mongodb_basic: SKIPPED (Could not connect to %s)\n", uri);
        return;
    }

    /* 1. Insert a document using a command */
    // Note: This uses the MongoDB 'insert' command format
    const char* insert_cmd = "{\"insert\": \"users\", \"documents\": "
                             "[{\"name\": \"Alice\", \"age\": "
                             "30}]}";
    int         rc = csilk_db_exec(pool, insert_cmd);
    assert(rc == 0);

    /* 2. Query the collection */
    // For our MongoDB driver, query with a string that is NOT JSON is treated as
    // collection name
    csilk_json_t* users = csilk_db_query_json(pool, "users");
    assert(users != nullptr);
    assert(csilk_json_is_array(users));

    // We expect at least Alice
    int found_alice = 0;
    for (int i = 0; i < csilk_json_array_size(users); i++) {
        csilk_json_t* user = csilk_json_array_get(users, i);
        csilk_json_t* name = csilk_json_get(user, "name");
        if (name && strcmp(csilk_json_string_value(name), "Alice") == 0) {
            found_alice = 1;
            break;
        }
    }
    assert(found_alice == 1);

    /* 3. Cleanup: Drop collection */
    const char* drop_cmd = "{\"drop\": \"users\"}";
    csilk_db_exec(pool, drop_cmd);

    csilk_json_free(users);
    csilk_db_pool_free(pool);
    printf("test_mongodb_basic: PASS\n");
#endif
}

int
main(void)
{
    test_mongodb_basic();
    return 0;
}
