#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/drivers/db.h"
#include "csilk/drivers/db_extra.h"

void
test_redis_real_connection(void)
{
#ifndef HAS_REDIS
    printf("test_db_redis: SKIPPED (HAS_REDIS not defined)\n");
    return;
#else
    csilk_db_init();
    csilk_db_drivers_init();

    const char* dsn = getenv("CSILK_TEST_REDIS_DSN");
    if (!dsn || strlen(dsn) == 0) {
        dsn = "host=127.0.0.1;port=6379";
    }

    csilk_db_pool_t* pool = csilk_db_pool_new("redis", dsn);
    if (!pool) {
        if (getenv("CSILK_TEST_REDIS_REQUIRED")) {
            fprintf(stderr, "test_db_redis: FAILED to connect to required Redis (%s)\n", dsn);
            assert(pool != nullptr);
        }
        printf("test_db_redis: SKIPPED (Could not connect to %s)\n", dsn);
        return;
    }

    /* 1. SET command */
    int rc = csilk_db_exec(pool, "SET csilk_test_redis_key hello_csilk_redis");
    assert(rc == 0);

    /* 2. GET command */
    csilk_json_t* rows = csilk_db_query_json(pool, "GET csilk_test_redis_key");
    assert(rows != nullptr);
    assert(csilk_json_is_array(rows));
    assert(csilk_json_array_size(rows) >= 1);
    csilk_json_t* row0 = csilk_json_array_get(rows, 0);
    csilk_json_t* val = csilk_json_get(row0, "value");
    assert(val != nullptr);
    assert(strcmp(csilk_json_string_value(val), "hello_csilk_redis") == 0);
    csilk_json_free(rows);

    /* 3. Storage driver creation & free */
    csilk_storage_driver_t* storage = csilk_redis_storage_driver_new(pool);
    assert(storage != nullptr);
    free(storage);

    /* 4. Format-string safety test: keys/values with percent specifiers */
    rc = csilk_db_exec(pool, "SET csilk_test_redis_%fmt%s%d%n val%s%d%n%x");
    assert(rc == 0);
    csilk_json_t* fmt_rows = csilk_db_query_json(pool, "GET csilk_test_redis_%fmt%s%d%n");
    assert(fmt_rows != nullptr);
    assert(csilk_json_array_size(fmt_rows) >= 1);
    csilk_json_t* fmt_row0 = csilk_json_array_get(fmt_rows, 0);
    csilk_json_t* fmt_val = csilk_json_get(fmt_row0, "value");
    assert(fmt_val != nullptr);
    assert(strcmp(csilk_json_string_value(fmt_val), "val%s%d%n%x") == 0);
    csilk_json_free(fmt_rows);
    rc = csilk_db_exec(pool, "DEL csilk_test_redis_%fmt%s%d%n");
    assert(rc == 0);

    /* 5. DEL command */
    rc = csilk_db_exec(pool, "DEL csilk_test_redis_key");
    assert(rc == 0);

    /* 5b. Integer, array, hash, nil, and error replies */
    csilk_db_exec(pool, "DEL csilk_test_redis_cnt csilk_test_redis_list csilk_test_redis_hash");
    csilk_json_t* int_rows = csilk_db_query_json(pool, "INCR csilk_test_redis_cnt");
    assert(int_rows != nullptr && csilk_json_array_size(int_rows) == 1);
    assert(
        strcmp(csilk_json_string_value(csilk_json_get(csilk_json_array_get(int_rows, 0), "value")),
               "1") == 0);
    csilk_json_free(int_rows);

    assert(csilk_db_exec(pool, "RPUSH csilk_test_redis_list alpha beta") == 0);
    csilk_json_t* arr_rows = csilk_db_query_json(pool, "LRANGE csilk_test_redis_list 0 -1");
    assert(arr_rows != nullptr && csilk_json_array_size(arr_rows) == 2);
    csilk_json_free(arr_rows);

    assert(csilk_db_exec(pool, "HSET csilk_test_redis_hash f1 v1 f2 v2") == 0);
    csilk_json_t* hash_rows = csilk_db_query_json(pool, "HGETALL csilk_test_redis_hash");
    assert(hash_rows != nullptr && csilk_json_array_size(hash_rows) == 2);
    csilk_json_free(hash_rows);

    csilk_json_t* nil_rows = csilk_db_query_json(pool, "GET csilk_test_redis_missing_xyz");
    assert(nil_rows != nullptr && csilk_json_array_size(nil_rows) == 0);
    csilk_json_free(nil_rows);

    assert(csilk_db_exec(pool, "NOSUCHREDISCMD_XYZ") == -1);

    /* 5c. Redis MULTI/EXEC and MULTI/DISCARD transaction paths */
    assert(csilk_db_exec(pool, "MULTI") == 0);
    assert(csilk_db_exec(pool, "SET csilk_test_redis_tx ok") == 0);
    assert(csilk_db_exec(pool, "EXEC") == 0);
    assert(csilk_db_exec(pool, "MULTI") == 0);
    assert(csilk_db_exec(pool, "SET csilk_test_redis_tx2 nope") == 0);
    assert(csilk_db_exec(pool, "DISCARD") == 0);
    csilk_db_exec(
        pool,
        "DEL csilk_test_redis_cnt csilk_test_redis_list csilk_test_redis_hash csilk_test_redis_tx "
        "csilk_test_redis_tx2");

    /* 6. Clean up */
    csilk_db_pool_free(pool);
    printf("test_db_redis: PASS\n");
#endif
}

int
main(void)
{
    test_redis_real_connection();
    return 0;
}
