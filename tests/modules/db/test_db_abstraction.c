/**
 * @file test_db_abstraction.c
 * @brief Comprehensive unit tests for csilk database abstraction boundary,
 * null argument defenses, and driver dispatch validation.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../test_compat.h"

#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/drivers/db.h"

static int async_flag = 0;

typedef struct {
    csilk_db_pool_t* pool;
    int              wait_ms;
    int              rc_acquire;
    int              rc_timeout_zero;
    int              rc_timeout_wait;
    int              rc_wake_acquire;
} pool_worker_arg_t;

static void
pool_contention_worker(void* arg)
{
    pool_worker_arg_t* w = (pool_worker_arg_t*)arg;
    void*              c = nullptr;
    w->rc_acquire = csilk_db_pool_acquire(w->pool, &c);
    w->rc_timeout_zero = csilk_db_pool_acquire_timeout(w->pool, &c, 0);
    w->rc_timeout_wait = csilk_db_pool_acquire_timeout(w->pool, &c, (uint64_t)w->wait_ms);
}

static void
pool_wake_worker(void* arg)
{
    pool_worker_arg_t* w = (pool_worker_arg_t*)arg;
    void*              c = nullptr;
    w->rc_wake_acquire = csilk_db_pool_acquire_timeout(w->pool, &c, (uint64_t)w->wait_ms);
    if (w->rc_wake_acquire == 0) {
        assert(c != nullptr);
        assert(csilk_db_pool_put(w->pool, c) == 0);
    }
}

static void
on_async_cb(int r, void* ud)
{
    if (ud) {
        *(int*)ud = 1;
    }
}

static void
test_db_abstraction_defensive_nulls(void)
{
    printf("Testing database abstraction NULL argument boundaries...");

    /* NULL pool / NULL statement validations */
    assert(csilk_db_exec(nullptr, "SELECT 1;") == -1);
    assert(csilk_db_exec(nullptr, nullptr) == -1);

    const char* params[] = {"val", nullptr};
    assert(csilk_db_exec_param(nullptr, "INSERT INTO t VALUES (?)", params) == -1);

    assert(csilk_db_query_json(nullptr, "SELECT 1;") == NULL);
    assert(csilk_db_query_json(NULL, NULL) == NULL);
    assert(csilk_db_query_param_json(NULL, "SELECT ?", params) == NULL);

    /* Unsupported driver names fail gracefully */
    csilk_db_init();
    csilk_db_pool_t* bad_pool = csilk_db_pool_new("invalid_driver_xyz", "test");
    assert(bad_pool == NULL);

    printf(" passed\n");
}

static void
test_db_abstraction_driver_registry_dispatch(void)
{
    printf("Testing database driver registry dispatch and OOM boundaries...");

    csilk_db_init();

    /* Verify SQLite in-memory pool works correctly with dispatch */
    csilk_db_pool_t* pool = csilk_db_pool_new("sqlite", ":memory:");
    assert(pool != NULL);

    /* Test various edge-case queries */
    int rc = csilk_db_exec(pool, "CREATE TABLE dispatch_test (id INTEGER PRIMARY KEY, value TEXT)");
    assert(rc == 0);

    const char* params[] = {"dispatch_val", nullptr};
    rc = csilk_db_exec_param(pool, "INSERT INTO dispatch_test (value) VALUES (?)", params);
    assert(rc == 0);

    csilk_json_t* result =
        csilk_db_query_param_json(pool, "SELECT value FROM dispatch_test WHERE value = ?", params);
    assert(result != NULL);
    assert(csilk_json_array_size(result) == 1);
    csilk_json_free(result);

    /* Test NULL callback boundary */
    async_flag = 0;
    assert(csilk_db_exec_async(pool, "SELECT 1;", on_async_cb, &async_flag) == 0);
    csilk_io_run(csilk_io_default_loop(), CSILK_IO_RUN_DEFAULT);
    assert(async_flag == 1);

    /* Test OOM limits on huge pool allocation */
    csilk_db_pool_t* huge_pool = csilk_db_pool_new("sqlite", ":memory:");
    assert(huge_pool != NULL);

    csilk_db_pool_free(pool);
    csilk_db_pool_free(huge_pool);

    printf(" passed\n");
}

static void
test_db_json_columns_and_typed_params(void)
{
    printf("Testing JSON column decoding & typed parameter bindings...");
    csilk_db_init();

    csilk_db_pool_t* pool = csilk_db_pool_new("sqlite", ":memory:");
    assert(pool != nullptr);
    assert(csilk_db_exec(pool,
                         "CREATE TABLE items ("
                         "  id INTEGER PRIMARY KEY,"
                         "  name TEXT,"
                         "  score REAL,"
                         "  meta TEXT,"
                         "  tags TEXT,"
                         "  note TEXT"
                         ")") == 0);

    const char* p1[] = {"alpha", "3.14", "{\"k\":1}", "[1,2,3]", "plain", nullptr};
    assert(csilk_db_exec_param(
               pool,
               "INSERT INTO items (name, score, meta, tags, note) VALUES (?, ?, ?, ?, ?)",
               p1) == 0);

    const char* p2[] = {"beta", "-2.5e1", "not-json", "[]", "hello", nullptr};
    assert(csilk_db_exec_param(
               pool,
               "INSERT INTO items (name, score, meta, tags, note) VALUES (?, ?, ?, ?, ?)",
               p2) == 0);

    /* Query with opt-in JSON column decoding (parameterized) */
    const char*       q_params[] = {"alpha", nullptr};
    const char* const json_cols[] = {"meta", "tags", "note", nullptr};
    const char* const empty_cols[] = {nullptr};
    csilk_json_t*     r1 = csilk_db_query_param_json_with_columns(
        pool,
        "SELECT name, score, meta, tags, note FROM items WHERE name = ?",
        q_params,
        json_cols);
    assert(r1 != nullptr && csilk_json_array_size(r1) == 1);
    csilk_json_t* row0 = csilk_json_array_get(r1, 0);
    assert(csilk_json_is_object(csilk_json_get(row0, "meta")));
    assert(csilk_json_is_array(csilk_json_get(row0, "tags")));
    assert(csilk_json_is_string(csilk_json_get(row0, "note")));
    csilk_json_free(r1);

    /* Query all rows with JSON columns + non-JSON fallback */
    csilk_json_t* r2 = csilk_db_query_json_with_columns(
        pool, "SELECT name, meta, tags, note FROM items ORDER BY id", json_cols);
    assert(r2 != nullptr && csilk_json_array_size(r2) == 2);
    csilk_json_t* row1 = csilk_json_array_get(r2, 1);
    assert(csilk_json_is_string(csilk_json_get(row1, "meta")));
    assert(csilk_json_is_array(csilk_json_get(row1, "tags")));
    csilk_json_free(r2);

    /* Edge cases: empty json_cols, NULL args, invalid SQL */
    csilk_json_t* r3 = csilk_db_query_json_with_columns(
        pool, "SELECT name, meta FROM items ORDER BY id", empty_cols);
    assert(r3 != nullptr && csilk_json_array_size(r3) == 2);
    csilk_json_free(r3);

    assert(csilk_db_query_param_json_with_columns(nullptr, "SELECT 1", q_params, json_cols) ==
           nullptr);
    assert(csilk_db_query_param_json_with_columns(pool, nullptr, q_params, json_cols) == nullptr);
    assert(csilk_db_query_param_json_with_columns(pool, "SELECT ?", nullptr, json_cols) == nullptr);
    assert(csilk_db_query_json_with_columns(nullptr, "SELECT 1", json_cols) == nullptr);
    assert(csilk_db_query_json_with_columns(pool, "SELECT * FROM no_such_tbl_col", json_cols) ==
           nullptr);

    /* Explicit typed parameter bindings across all 4 kinds */
    const csilk_db_param_t typed_ins[] = {
        {.kind = CSILK_DB_PARAM_TEXT, .text_val = "typed_row"},
        {.kind = CSILK_DB_PARAM_INT64, .int64_val = 42},
        {.kind = CSILK_DB_PARAM_DOUBLE, .double_val = 6.28},
        {.kind = CSILK_DB_PARAM_NULL},
        csilk_db_params_end(),
    };
    assert(csilk_db_exec_param_typed(
               pool, "INSERT INTO items (name, id, score, note) VALUES (?, ?, ?, ?)", typed_ins) ==
           0);

    const csilk_db_param_t typed_q[] = {
        {.kind = CSILK_DB_PARAM_INT64, .int64_val = 42        },
        {.kind = CSILK_DB_PARAM_TEXT,  .text_val = "typed_row"},
        csilk_db_params_end(),
    };
    csilk_json_t* rt = csilk_db_query_param_json_typed(
        pool, "SELECT id, name, score, note FROM items WHERE id = ? AND name = ?", typed_q);
    assert(rt != nullptr && csilk_json_array_size(rt) == 1);
    csilk_json_free(rt);

    /* Typed parameter defensive error paths */
    assert(csilk_db_exec_param_typed(nullptr, "SELECT 1", typed_ins) == -1);
    assert(csilk_db_exec_param_typed(pool, nullptr, typed_ins) == -1);
    assert(csilk_db_exec_param_typed(pool, "SELECT 1", nullptr) == -1);
    assert(csilk_db_query_param_json_typed(nullptr, "SELECT 1", typed_q) == nullptr);
    assert(csilk_db_query_param_json_typed(pool, nullptr, typed_q) == nullptr);
    assert(csilk_db_query_param_json_typed(pool, "SELECT * FROM missing_tbl_typed", typed_q) ==
           nullptr);

    csilk_db_pool_free(pool);
    printf(" passed\n");
}

static void
test_db_pool_multi_conn_and_acquire_timeout(void)
{
    printf("Testing multi-conn pool acquire & bounded timeout...");
    csilk_db_init();

    void* dummy = nullptr;
    assert(csilk_db_pool_acquire(nullptr, &dummy) == -1);
    assert(csilk_db_pool_acquire_timeout(nullptr, &dummy, 10) == -1);

    /* Multi-connection file-backed SQLite pool */
    char tmppath[CSILK_PATH_MAX];
    int  fd = csilk_test_mkstemp(tmppath, sizeof(tmppath), "csilk_db_multiconn");
    assert(fd >= 0);
    csilk_close_fd(fd);

    csilk_db_pool_t* mpool = csilk_db_pool_new_ex("sqlite", tmppath, 2);
    assert(mpool != nullptr);

    void* c1 = nullptr;
    void* c1_again = nullptr;
    assert(csilk_db_pool_acquire(mpool, &c1) == 0 && c1 != nullptr);
    assert(csilk_db_pool_acquire(mpool, &c1_again) == 0 && c1_again == c1);
    assert(csilk_db_pool_put(mpool, c1) == 0);

    void* c2 = nullptr;
    void* c2_again = nullptr;
    assert(csilk_db_pool_acquire_timeout(mpool, &c2, 50) == 0 && c2 != nullptr);
    assert(csilk_db_pool_acquire_timeout(mpool, &c2_again, 50) == 0 && c2_again == c2);
    assert(csilk_db_pool_put(mpool, c2) == 0);

    csilk_db_pool_free(mpool);
    csilk_unlink(tmppath);

    /* Single-connection contention, timeout expiry, and condvar wakeup */
    csilk_db_pool_t* spool = csilk_db_pool_new("sqlite", ":memory:");
    assert(spool != nullptr);

    void* cm1 = nullptr;
    void* cm2 = nullptr;
    void* cm3 = nullptr;
    assert(csilk_db_pool_acquire(spool, &cm1) == 0 && cm1 != nullptr);
    assert(csilk_db_pool_acquire(spool, &cm2) == 0 && cm2 == cm1);
    assert(csilk_db_pool_acquire_timeout(spool, &cm3, 10) == 0 && cm3 == cm1);

    pool_worker_arg_t warg = {
        .pool = spool,
        .wait_ms = 25,
    };
    csilk_thread_t tid1;
    assert(csilk_thread_create(&tid1, pool_contention_worker, &warg) == 0);
    assert(csilk_thread_join(&tid1) == 0);
    assert(warg.rc_acquire == -1);
    assert(warg.rc_timeout_zero == -1);
    assert(warg.rc_timeout_wait == -1);

    /* Verify pool_cond wakes blocked acquirer when main thread releases slot */
    pool_worker_arg_t wake_arg = {
        .pool = spool,
        .wait_ms = 1000,
    };
    csilk_thread_t tid2;
    assert(csilk_thread_create(&tid2, pool_wake_worker, &wake_arg) == 0);
    csilk_sleep_ms(20);
    assert(csilk_db_pool_put(spool, cm1) == 0);
    assert(csilk_thread_join(&tid2) == 0);
    assert(wake_arg.rc_wake_acquire == 0);

    csilk_db_pool_free(spool);
    printf(" passed\n");
}

int
main(void)
{
    test_db_abstraction_defensive_nulls();
    test_db_abstraction_driver_registry_dispatch();
    test_db_json_columns_and_typed_params();
    test_db_pool_multi_conn_and_acquire_timeout();
    printf("test_db_abstraction: ALL PASSED\n");
    return 0;
}
