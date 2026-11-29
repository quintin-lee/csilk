#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/drivers/db.h"
#include "modules/db/db_internal.h"

static void
test_sql_rewrite_placeholders_unit(void)
{
    int   count = 0;
    char* res =
        _csilk_sql_rewrite_placeholders("SELECT * FROM users WHERE id = ? AND name = ?", &count);
    assert(res != nullptr);
    assert(count == 2);
    assert(strcmp(res, "SELECT * FROM users WHERE id = $1 AND name = $2") == 0);
    free(res);

    /* Test literal quote skipping */
    count = 0;
    res = _csilk_sql_rewrite_placeholders("SELECT 'what?is?this' FROM users WHERE id = ?", &count);
    assert(res != nullptr);
    assert(count == 1);
    assert(strcmp(res, "SELECT 'what?is?this' FROM users WHERE id = $1") == 0);
    free(res);

    /* Test escaped quotes in string literal */
    count = 0;
    res = _csilk_sql_rewrite_placeholders("SELECT 'O''Reilly?test' WHERE x = ? AND y = ?", &count);
    assert(res != nullptr);
    assert(count == 2);
    assert(strcmp(res, "SELECT 'O''Reilly?test' WHERE x = $1 AND y = $2") == 0);
    free(res);

    printf("test_sql_rewrite_placeholders_unit: PASS\n");
}

#ifdef HAS_POSTGRES
typedef struct {
    int  count;
    bool done;
} pg_async_test_state_t;

static void
on_async_exec_cb(int res_rc, void* udata)
{
    int* ed = (int*)udata;
    assert(res_rc == 0);
    *ed = 1;
}

static void
on_async_query_cb(csilk_json_t* res, csilk_db_err_t err, void* udata)
{
    pg_async_test_state_t* st = (pg_async_test_state_t*)udata;
    assert(err == CSILK_DB_OK);
    assert(res != nullptr);
    assert(csilk_json_array_size(res) >= 1);
    csilk_json_free(res);
    st->count++;
    if (st->count == 10) {
        st->done = true;
    }
}

typedef struct {
    int            done;
    csilk_db_err_t err;
    size_t         rows;
} pg_nb_state_t;

static void
on_pg_nb_exec_cb(int res_rc, void* udata)
{
    pg_nb_state_t* st = (pg_nb_state_t*)udata;
    assert(res_rc == 0);
    st->done = 1;
}

static void
on_pg_nb_query_cb(csilk_json_t* res, csilk_db_err_t err, void* udata)
{
    pg_nb_state_t* st = (pg_nb_state_t*)udata;
    st->err = err;
    if (res) {
        st->rows = csilk_json_array_size(res);
        csilk_json_free(res);
    } else {
        st->rows = 0;
    }
    st->done = 1;
}
#endif

void
test_postgres_real_connection(void)
{
#ifndef HAS_POSTGRES
    printf("test_db_postgres: SKIPPED (HAS_POSTGRES not defined)\n");
    return;
#else
    csilk_db_init();

    const char* dsn = getenv("CSILK_TEST_POSTGRES_DSN");
    if (!dsn || strlen(dsn) == 0) {
        dsn = "host=127.0.0.1 port=5432 user=csilk_user password=csilk_password dbname=csilk_test";
    }

    csilk_db_pool_t* pool = csilk_db_pool_new("postgres", dsn);
    if (!pool) {
        if (getenv("CSILK_TEST_POSTGRES_REQUIRED")) {
            fprintf(
                stderr, "test_db_postgres: FAILED to connect to required PostgreSQL (%s)\n", dsn);
            assert(pool != nullptr);
        }
        printf("test_db_postgres: SKIPPED (Could not connect to %s)\n", dsn);
        return;
    }

    /* 1. DDL: Create table */
    csilk_db_exec(pool, "DROP TABLE IF EXISTS test_pg_items");
    int rc = csilk_db_exec(pool,
                           "CREATE TABLE test_pg_items ("
                           "  id SERIAL PRIMARY KEY,"
                           "  name VARCHAR(64) NOT NULL,"
                           "  score INT NOT NULL"
                           ")");
    assert(rc == 0);

    /* 2. DML: Insert row */
    rc = csilk_db_exec(pool, "INSERT INTO test_pg_items (name, score) VALUES ('Alice', 100)");
    assert(rc == 0);

    /* 3. Parameterized insert (? is rewritten to $1, $2 by postgres driver) */
    const char* insert_params[] = {"Bob", "95", nullptr};
    rc = csilk_db_exec_param(
        pool, "INSERT INTO test_pg_items (name, score) VALUES (?, ?)", insert_params);
    assert(rc == 0);

    /* 4. Query and verify JSON results */
    csilk_json_t* rows =
        csilk_db_query_json(pool, "SELECT name, score FROM test_pg_items ORDER BY score DESC");
    assert(rows != nullptr);
    assert(csilk_json_is_array(rows));
    assert(csilk_json_array_size(rows) == 2);

    csilk_json_t* row0 = csilk_json_array_get(rows, 0);
    assert(strcmp(csilk_json_string_value(csilk_json_get(row0, "name")), "Alice") == 0);
    assert(strcmp(csilk_json_string_value(csilk_json_get(row0, "score")), "100") == 0);

    csilk_json_t* row1 = csilk_json_array_get(rows, 1);
    assert(strcmp(csilk_json_string_value(csilk_json_get(row1, "name")), "Bob") == 0);
    assert(strcmp(csilk_json_string_value(csilk_json_get(row1, "score")), "95") == 0);
    csilk_json_free(rows);

    /* 5. Parameterized query */
    const char*   q_params[] = {"Alice", nullptr};
    csilk_json_t* q_res =
        csilk_db_query_param_json(pool, "SELECT score FROM test_pg_items WHERE name = ?", q_params);
    assert(q_res != nullptr);
    assert(csilk_json_array_size(q_res) == 1);
    csilk_json_t* q_row = csilk_json_array_get(q_res, 0);
    csilk_json_t* score_val = csilk_json_get(q_row, "score");
    assert(score_val != nullptr);
    assert(csilk_json_as_int64(score_val, 0) == 100);
    csilk_json_free(q_res);

    /* 6. Transaction: Rollback */
    rc = csilk_db_exec(pool, "BEGIN");
    assert(rc == 0);
    rc = csilk_db_exec(pool, "INSERT INTO test_pg_items (name, score) VALUES ('Ghost', 50)");
    assert(rc == 0);
    rc = csilk_db_exec(pool, "ROLLBACK");
    assert(rc == 0);

    const char*   ghost_params[] = {"Ghost", nullptr};
    csilk_json_t* ghost_res = csilk_db_query_param_json(
        pool, "SELECT name FROM test_pg_items WHERE name = ?", ghost_params);
    assert(ghost_res != nullptr);
    assert(csilk_json_array_size(ghost_res) == 0);
    csilk_json_free(ghost_res);

    /* 6b. Transaction scope commit & rollback */
    csilk_db_tx_scope_t scope = {0};
    assert(csilk_db_tx_scope_begin(pool, "pg_sp_ok", &scope) == 0);
    assert(csilk_db_exec(pool, "INSERT INTO test_pg_items (name, score) VALUES ('Scoped', 77)") ==
           0);
    assert(csilk_db_tx_scope_commit(pool, &scope) == 0);

    assert(csilk_db_tx_scope_begin(pool, "pg_sp_rb", &scope) == 0);
    assert(csilk_db_exec(
               pool, "INSERT INTO test_pg_items (name, score) VALUES ('ScopedGhost', 78)") == 0);
    assert(csilk_db_tx_scope_rollback(pool, &scope) == 0);

    /* 6c. Prepared statements with typed bindings */
    csilk_db_exec(pool, "DROP TABLE IF EXISTS test_pg_stmt");
    assert(csilk_db_exec(pool,
                         "CREATE TABLE test_pg_stmt ("
                         "  name VARCHAR(64),"
                         "  score INT,"
                         "  weight DOUBLE PRECISION,"
                         "  note VARCHAR(64)"
                         ")") == 0);
    csilk_stmt_t* stmt = nullptr;
    assert(csilk_stmt_prepare(
               pool,
               "INSERT INTO test_pg_stmt (name, score, weight, note) VALUES (?, ?, ?, ?)",
               &stmt) == 0);
    assert(csilk_stmt_bind_text(stmt, 1, "PrepAlice") == 0);
    assert(csilk_stmt_bind_int64(stmt, 2, 77) == 0);
    assert(csilk_stmt_bind_double(stmt, 3, 3.14) == 0);
    assert(csilk_stmt_bind_null(stmt, 4) == 0);
    int64_t affected = -1;
    assert(csilk_stmt_execute(stmt, &affected) == 0);
    assert(affected == 1);
    csilk_stmt_close(stmt);

    stmt = nullptr;
    assert(csilk_stmt_prepare(pool,
                              "SELECT name, score, weight, note FROM test_pg_stmt WHERE score = ?",
                              &stmt) == 0);
    assert(csilk_stmt_bind_int64(stmt, 1, 77) == 0);
    csilk_json_t* srows = csilk_stmt_query_json(stmt);
    assert(srows != nullptr && csilk_json_array_size(srows) == 1);
    csilk_json_t* srow0 = csilk_json_array_get(srows, 0);
    assert(strcmp(csilk_json_string_value(csilk_json_get(srow0, "name")), "PrepAlice") == 0);
    csilk_json_free(srows);
    csilk_stmt_close(stmt);
    assert(csilk_db_exec(pool, "DROP TABLE test_pg_stmt") == 0);

    /* 6d. Pragma & last_error paths */
    assert(csilk_db_set_pragma(pool, CSILK_DB_PRAGMA_JOURNAL_MODE, "WAL") == 0);
    assert(csilk_db_set_pragma(pool, CSILK_DB_PRAGMA_CUSTOM, "SET application_name = 'csilk'") ==
           0);
    assert(csilk_db_exec(pool, "SELECT * FROM nonexistent_pg_err_tbl") == -1);
    assert(csilk_db_last_error(pool) == CSILK_DB_ERR_SQL);

    /* 7. Non-blocking mode check + native libpq async state machine */
    rc = csilk_db_set_nonblocking(pool, 1);
    assert(rc == 0);
    assert(csilk_db_is_nonblocking(pool) == 1);

    csilk_io_loop_t* loop = csilk_io_default_loop();
    pg_nb_state_t    nb = {0};
    assert(csilk_db_exec_async(pool,
                               "INSERT INTO test_pg_items (name, score) VALUES ('NbAsync', 91)",
                               on_pg_nb_exec_cb,
                               &nb) == 0);
    while (!nb.done) {
        csilk_io_run(loop, CSILK_IO_RUN_ONCE);
    }

    nb = (pg_nb_state_t){0};
    assert(csilk_db_query_async(pool,
                                "SELECT name, score FROM test_pg_items WHERE name = 'NbAsync'",
                                nullptr,
                                loop,
                                on_pg_nb_query_cb,
                                &nb) == 0);
    while (!nb.done) {
        csilk_io_run(loop, CSILK_IO_RUN_ONCE);
    }
    assert(nb.err == CSILK_DB_OK && nb.rows == 1);

    nb = (pg_nb_state_t){0};
    const char* nb_params[] = {"NbAsync", nullptr};
    assert(csilk_db_query_async(pool,
                                "SELECT score FROM test_pg_items WHERE name = ?",
                                nb_params,
                                loop,
                                on_pg_nb_query_cb,
                                &nb) == 0);
    while (!nb.done) {
        csilk_io_run(loop, CSILK_IO_RUN_ONCE);
    }
    assert(nb.err == CSILK_DB_OK && nb.rows == 1);

    nb = (pg_nb_state_t){0};
    assert(csilk_db_query_async(pool,
                                "SELECT * FROM nonexistent_pg_async_tbl",
                                nullptr,
                                loop,
                                on_pg_nb_query_cb,
                                &nb) == 0);
    while (!nb.done) {
        csilk_io_run(loop, CSILK_IO_RUN_ONCE);
    }
    assert(nb.err == CSILK_DB_ERR_SQL);
    for (int i = 0; i < 4; i++) {
        csilk_io_run(loop, CSILK_IO_RUN_NOWAIT);
    }

    rc = csilk_db_set_nonblocking(pool, 0);
    assert(rc == 0);
    assert(csilk_db_is_nonblocking(pool) == 0);

    /* 8. Async query & exec tests */
    int exec_done = 0;
    rc = csilk_db_exec_async(pool,
                             "INSERT INTO test_pg_items (name, score) VALUES ('AsyncUser', 88)",
                             on_async_exec_cb,
                             &exec_done);
    assert(rc == 0);
    while (!exec_done) {
        csilk_io_run(loop, CSILK_IO_RUN_ONCE);
    }
    assert(exec_done == 1);

    pg_async_test_state_t astate = {.count = 0, .done = false};
    for (int i = 0; i < 10; i++) {
        rc = csilk_db_query_async(
            pool, "SELECT 1 AS num", nullptr, loop, on_async_query_cb, &astate);
        assert(rc == 0);
    }
    while (!astate.done) {
        csilk_io_run(loop, CSILK_IO_RUN_ONCE);
    }
    assert(astate.count == 10);

    /* 9. Clean up */
    csilk_db_exec(pool, "DROP TABLE test_pg_items");
    csilk_db_pool_free(pool);
    printf("test_db_postgres: PASS\n");
#endif
}

int
main(void)
{
    test_sql_rewrite_placeholders_unit();
    test_postgres_real_connection();
    return 0;
}
