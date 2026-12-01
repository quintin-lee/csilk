/**
 * @file db_query.c
 * @brief Split translation unit from db.c (structure refactor).
 * @copyright MIT License
 */

#include "csilk/drivers/db.h"
#include "db_internal.h"
#include "csilk/csilk.h"
#include "csilk/core/log.h"
#include "csilk/core/sync.h"
#include "csilk/core/trace_hooks.h"
#include "internal/json_ops.h"
#include "internal/module_spi.h"
#include "internal/obs_registry.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <csilk/core/sys_io.h>

#include "csilk/core/json/json.h"

csilk_json_t*
csilk_db_query_json(csilk_db_pool_t* pool, const char* sql)
{
    if (!pool || !pool->driver || !pool->driver->query) {
        CSILK_LOG_E("Database query failed: invalid pool, driver, or query method");
        return NULL;
    }

    char span_name[128];
    snprintf(span_name, sizeof(span_name), "DB:query %s", sql ? sql : "");
    void* span = csilk_trace_span_start(span_name);

    uint64_t start = csilk_io_hrtime();
    CSILK_LOG_D("Database query initiated: %s", sql);

    db_slot_guard_t guard;
    bool            had_conn = (_db_slot_enter(pool, &guard, false) == 0);
    csilk_json_t*   result = NULL;
    if (had_conn) {
        result = _db_query_json_locked(pool, sql, NULL);
        csilk_db_err_t err = result ? CSILK_DB_OK : _csilk_db_classify_error(pool, true);
        _db_slot_leave_with_err(&guard, true, err);
    } else {
        _csilk_db_record_error(pool, false);
    }

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    atomic_fetch_add(&db_duration_us_total, duration);

    csilk_trace_span_end(span, result ? 1 : 2);

    if (!result) {
        atomic_fetch_add(&db_errors_total, 1);
        CSILK_LOG_E(
            "Database query failed (duration: %.2f ms): %s", (double)duration / 1000.0, sql);
    } else {
        atomic_fetch_add(&db_queries_total, 1);
        CSILK_LOG_T(
            "Database query succeeded (duration: %.2f ms): %s", (double)duration / 1000.0, sql);
    }
    return result;
}

typedef enum {
    DB_ASYNC_QUERY = 0,
    DB_ASYNC_EXEC = 1,
    DB_ASYNC_QUERY_PARAM = 2,
    DB_ASYNC_EXEC_PARAM = 3,
    DB_ASYNC_QUERY_EX = 4
} db_async_op_t;

typedef struct {
    csilk_io_work_t         req;
    db_async_op_t           op;
    csilk_db_pool_t*        pool;
    char*                   sql;
    char**                  params;
    size_t                  param_count;
    bool                    has_params;
    csilk_db_async_cb       query_cb;
    csilk_db_query_async_cb query_ex_cb;
    csilk_db_exec_async_cb  exec_cb;
    void*                   user_data;
    csilk_json_t*           result;
    csilk_db_err_t          err;
    int                     exec_rc;
} db_async_work_ctx_t;

static void
db_async_free_ctx(db_async_work_ctx_t* ctx)
{
    if (!ctx) {
        return;
    }
    free(ctx->sql);
    if (ctx->params) {
        for (size_t i = 0; i < ctx->param_count; i++) {
            free(ctx->params[i]);
        }
        free(ctx->params);
    }
    free(ctx);
}

static int
db_async_clone_params(db_async_work_ctx_t* ctx, const char** params)
{
    size_t count = 0;
    if (params) {
        while (params[count]) {
            count++;
        }
    }
    ctx->params = calloc(count + 1, sizeof(char*));
    if (!ctx->params) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        ctx->params[i] = strdup(params[i]);
        if (!ctx->params[i]) {
            ctx->param_count = i;
            return -1;
        }
    }
    ctx->param_count = count;
    return 0;
}

/** @brief Thread-pool work callback — runs the query or statement off the main loop. */
static void
db_async_work_cb(csilk_io_work_t* req)
{
    db_async_work_ctx_t* ctx = (db_async_work_ctx_t*)req;
    tls_last_err = CSILK_DB_OK;
    switch (ctx->op) {
    case DB_ASYNC_QUERY:
        ctx->result = csilk_db_query_json(ctx->pool, ctx->sql);
        ctx->err = ctx->result ? CSILK_DB_OK : tls_last_err;
        break;
    case DB_ASYNC_EXEC:
        ctx->exec_rc = csilk_db_exec(ctx->pool, ctx->sql);
        ctx->err = (ctx->exec_rc == 0) ? CSILK_DB_OK : tls_last_err;
        break;
    case DB_ASYNC_QUERY_PARAM:
        ctx->result = csilk_db_query_param_json(ctx->pool, ctx->sql, (const char**)ctx->params);
        ctx->err = ctx->result ? CSILK_DB_OK : tls_last_err;
        break;
    case DB_ASYNC_EXEC_PARAM:
        ctx->exec_rc = csilk_db_exec_param(ctx->pool, ctx->sql, (const char**)ctx->params);
        ctx->err = (ctx->exec_rc == 0) ? CSILK_DB_OK : tls_last_err;
        break;
    case DB_ASYNC_QUERY_EX:
        if (ctx->has_params) {
            ctx->result = csilk_db_query_param_json(ctx->pool, ctx->sql, (const char**)ctx->params);
        } else {
            ctx->result = csilk_db_query_json(ctx->pool, ctx->sql);
        }
        ctx->err = ctx->result ? CSILK_DB_OK : tls_last_err;
        break;
    }
}

/** @brief After-work callback — invokes the user callback on the main loop
 * thread, then frees the SQL string, cloned parameters, and async context. */
static void
db_async_after_work_cb(csilk_io_work_t* req, int status)
{
    (void)status;
    db_async_work_ctx_t* ctx = (db_async_work_ctx_t*)req;
    if (ctx->op == DB_ASYNC_QUERY_EX) {
        if (ctx->query_ex_cb) {
            ctx->query_ex_cb(ctx->result, ctx->err, ctx->user_data);
        } else if (ctx->result) {
            csilk_json_free(ctx->result);
        }
    } else if (ctx->op == DB_ASYNC_QUERY || ctx->op == DB_ASYNC_QUERY_PARAM) {
        if (ctx->query_cb) {
            ctx->query_cb(ctx->result, ctx->user_data);
        } else if (ctx->result) {
            csilk_json_free(ctx->result);
        }
    } else {
        if (ctx->exec_cb) {
            ctx->exec_cb(ctx->exec_rc, ctx->user_data);
        }
    }
    db_async_free_ctx(ctx);
}

typedef struct {
    csilk_db_async_cb cb;
    void*             user_data;
} db_async_cb_bridge_t;

static void
db_async_query_bridge_cb(csilk_json_t* result, csilk_db_err_t err, void* user_data)
{
    (void)err;
    db_async_cb_bridge_t* b = (db_async_cb_bridge_t*)user_data;
    if (b) {
        if (b->cb) {
            b->cb(result, b->user_data);
        } else if (result) {
            csilk_json_free(result);
        }
        free(b);
    }
}

static int
db_async_submit_ex(db_async_op_t           op,
                   csilk_db_pool_t*        pool,
                   const char*             sql,
                   const char**            params,
                   csilk_io_loop_t*        target_loop,
                   csilk_db_async_cb       query_cb,
                   csilk_db_query_async_cb query_ex_cb,
                   csilk_db_exec_async_cb  exec_cb,
                   void*                   user_data)
{
    if (!pool || !sql) {
        return -1;
    }
    if ((op == DB_ASYNC_QUERY || op == DB_ASYNC_QUERY_PARAM) && !query_cb) {
        return -1;
    }
    if (op == DB_ASYNC_QUERY_EX && !query_ex_cb) {
        return -1;
    }
    if ((op == DB_ASYNC_EXEC || op == DB_ASYNC_EXEC_PARAM) && !exec_cb) {
        return -1;
    }

    if (!target_loop) {
        target_loop = _csilk_worker_get_current_loop();
    }
    if (!target_loop) {
        target_loop = csilk_io_default_loop();
    }

    if (pool->is_nonblocking) {
        if (op == DB_ASYNC_QUERY_EX && pool->driver && pool->driver->query_async) {
            return pool->driver->query_async(
                pool, sql, params, target_loop, query_ex_cb, user_data);
        }
        if ((op == DB_ASYNC_QUERY || op == DB_ASYNC_QUERY_PARAM) && pool->driver &&
            pool->driver->query_async) {
            db_async_cb_bridge_t* b = malloc(sizeof(db_async_cb_bridge_t));
            if (!b) {
                return -1;
            }
            b->cb = query_cb;
            b->user_data = user_data;
            int rc = pool->driver->query_async(
                pool, sql, params, target_loop, db_async_query_bridge_cb, b);
            if (rc != 0) {
                free(b);
            }
            return rc;
        }
        if ((op == DB_ASYNC_EXEC || op == DB_ASYNC_EXEC_PARAM) && pool->driver &&
            pool->driver->exec_async) {
            return pool->driver->exec_async(pool, sql, params, target_loop, exec_cb, user_data);
        }
    }

    db_async_work_ctx_t* ctx = calloc(1, sizeof(db_async_work_ctx_t));
    if (!ctx) {
        return -1;
    }
    ctx->op = op;
    ctx->pool = pool;
    ctx->sql = strdup(sql);
    ctx->query_cb = query_cb;
    ctx->query_ex_cb = query_ex_cb;
    ctx->exec_cb = exec_cb;
    ctx->user_data = user_data;
    ctx->err = CSILK_DB_OK;
    ctx->exec_rc = -1;
    if (!ctx->sql) {
        db_async_free_ctx(ctx);
        return -1;
    }
    if (op == DB_ASYNC_QUERY_PARAM || op == DB_ASYNC_EXEC_PARAM ||
        (op == DB_ASYNC_QUERY_EX && params != NULL)) {
        ctx->has_params = true;
        if (db_async_clone_params(ctx, params) != 0) {
            db_async_free_ctx(ctx);
            return -1;
        }
    }

    csilk_io_loop_t* loop = target_loop ? target_loop : csilk_io_default_loop();
    int rc = csilk_io_queue_work(loop, &ctx->req, db_async_work_cb, db_async_after_work_cb);
    if (rc != 0) {
        db_async_free_ctx(ctx);
        return -1;
    }
    return 0;
}

static int
db_async_submit(db_async_op_t          op,
                csilk_db_pool_t*       pool,
                const char*            sql,
                const char**           params,
                csilk_db_async_cb      query_cb,
                csilk_db_exec_async_cb exec_cb,
                void*                  user_data)
{
    return db_async_submit_ex(op, pool, sql, params, NULL, query_cb, NULL, exec_cb, user_data);
}

int
csilk_db_query_async(csilk_db_pool_t*        pool,
                     const char*             sql,
                     const char**            params,
                     csilk_io_loop_t*        loop,
                     csilk_db_query_async_cb cb,
                     void*                   user_data)
{
    if (!pool || !sql || !cb) {
        return -1;
    }
    return db_async_submit_ex(
        DB_ASYNC_QUERY_EX, pool, sql, params, loop, NULL, cb, NULL, user_data);
}

/**
 * @brief Execute a SQL query asynchronously and deliver the JSON result.
 *
 * Allocates an async context, queues csilk_db_query_json() on the I/O thread
 * pool, and returns immediately. The caller's callback fires on the main loop
 * thread once the query completes; ownership of the resulting csilk_json
 * (when non-NULL) passes to the callback.
 *
 * @param pool      Database pool (must not be NULL).
 * @param sql       SQL query string (must not be NULL).
 * @param cb        Completion callback (must not be NULL).
 * @param user_data Opaque value forwarded to the callback.
 * @return 0 if the work was queued, -1 on invalid arguments or OOM. */
int
csilk_db_query_json_async(csilk_db_pool_t*  pool,
                          const char*       sql,
                          csilk_db_async_cb cb,
                          void*             user_data)
{
    return db_async_submit(DB_ASYNC_QUERY, pool, sql, NULL, cb, NULL, user_data);
}

int
csilk_db_exec_async(csilk_db_pool_t*       pool,
                    const char*            sql,
                    csilk_db_exec_async_cb cb,
                    void*                  user_data)
{
    return db_async_submit(DB_ASYNC_EXEC, pool, sql, NULL, NULL, cb, user_data);
}

int
csilk_db_query_param_json_async(csilk_db_pool_t*  pool,
                                const char*       sql,
                                const char**      params,
                                csilk_db_async_cb cb,
                                void*             user_data)
{
    return db_async_submit(DB_ASYNC_QUERY_PARAM, pool, sql, params, cb, NULL, user_data);
}

int
csilk_db_exec_param_async(csilk_db_pool_t*       pool,
                          const char*            sql,
                          const char**           params,
                          csilk_db_exec_async_cb cb,
                          void*                  user_data)
{
    return db_async_submit(DB_ASYNC_EXEC_PARAM, pool, sql, params, NULL, cb, user_data);
}

/** @brief Execute a SQL statement (INSERT, UPDATE, DELETE, DDL) that does not
 * return rows. */
int
csilk_db_exec(csilk_db_pool_t* pool, const char* sql)
{
    if (!pool || !pool->driver || !pool->driver->exec) {
        CSILK_LOG_E("Database exec failed: invalid pool, driver, or exec method");
        return -1;
    }

    char span_name[128];
    snprintf(span_name, sizeof(span_name), "DB:exec %s", sql ? sql : "");
    void* span = csilk_trace_span_start(span_name);

    uint64_t start = csilk_io_hrtime();
    CSILK_LOG_D("Database exec initiated: %s", sql);

    db_slot_guard_t guard;
    bool            had_conn = (_db_slot_enter(pool, &guard, false) == 0);
    int             rc = -1;
    if (had_conn) {
        rc = pool->driver->exec(pool, sql);
        csilk_db_err_t err = (rc == 0) ? CSILK_DB_OK : _csilk_db_classify_error(pool, true);
        _db_slot_leave_with_err(&guard, true, err);
    } else {
        _csilk_db_record_error(pool, false);
    }

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    atomic_fetch_add(&db_duration_us_total, duration);

    csilk_trace_span_end(span, rc == 0 ? 1 : 2);

    if (rc != 0) {
        atomic_fetch_add(&db_errors_total, 1);
        CSILK_LOG_E("Database exec failed with rc %d (duration: %.2f ms): %s",
                    rc,
                    (double)duration / 1000.0,
                    sql);
    } else {
        atomic_fetch_add(&db_execs_total, 1);
        CSILK_LOG_T(
            "Database exec succeeded (duration: %.2f ms): %s", (double)duration / 1000.0, sql);
    }
    return rc;
}

/** @brief Execute a parameterized SQL query and return JSON result.
 *
 * ## String substitution algorithm
 *   1. Pre-compute the final SQL length: original SQL + sum of all param
 *      lengths + 2 bytes per param for surrounding single quotes.
 *   2. Allocate a buffer of that size.
 *   3. Walk the original SQL character by character:
 *      - '?' → replace with 'value' (single-quote wrapped)
 *      - any other char → copy verbatim.
 *   4. Execute the constructed SQL via _db_query_json_locked().
 *
 * ## Security
 * Parameter values are escaped for SQL injection: single quotes and
 * backslashes are doubled before string substitution.  This is NOT an
 * ORM or prepared-statement binding — it trades a small performance
 * cost for safety over the previous naive substitution.
 *
 * @param pool   Database pool.
 * @param sql    SQL pattern with ? placeholders.
 * @param params NULL-terminated array of string values. */
/*
 * Auto-detect the SQL type of a string parameter value.
 *
 *   - pure integer (optional leading '-', digits) → INT64
 *   - pure float/double (digits [.digits] [eE[+-]digits]) → DOUBLE
 *   - anything else → TEXT
 *
 * The detection is conservative: any character outside the numeric grammar
 * (spaces, 'n', 'x', etc.) forces TEXT, so values like "0001" are INT64
 * (value 1) and "1.5e3" is DOUBLE.  This matches SQLite's column-type
 * affinity expectations: numeric columns get native numerics, TEXT
 * columns keep their literal.
 *
 * @return The csilk_db_param_kind_t to bind this value with.
 */
static csilk_db_param_kind_t
_csilk_db_auto_detect_param_kind(const char* v)
{
    if (!v || !v[0]) {
        return CSILK_DB_PARAM_TEXT; /* empty string → TEXT (not NULL; NULL is explicit) */
    }

    /* INTEGER: optional sign + digits. */
    const char* p = v;
    if (*p == '-' || *p == '+') {
        p++;
    }
    if (*p && (unsigned char)*p >= '0' && (unsigned char)*p <= '9') {
        const char* q = p;
        while (*q && (unsigned char)*q >= '0' && (unsigned char)*q <= '9') {
            q++;
        }
        if (*q == '\0') {
            return CSILK_DB_PARAM_INT64;
        }
    }

    /* DOUBLE: use strtod; require the whole string to be consumed and the
     * value to look like a float (contains '.', 'e', 'E', or is a numeric
     * literal strtod would parse).  We reject pure-integer-looking strings
     * that already returned INT64 above. */
    char*  end = NULL;
    double d = strtod(v, &end);
    if (end && end != v && *end == '\0') {
        /* strtod consumed the whole string.  If the string had no '.' or
         * 'e'/'E', it was already an INT64 above; reaching here means it
         * was a float literal like "1.5", "2e3", ".5", "1e-2". */
        const char* s = v;
        while (*s == ' ' || *s == '\t') {
            s++;
        }
        if (*s == '-' || *s == '+') {
            s++;
        }
        bool has_float_part = false;
        for (const char* r = s; *r; r++) {
            if (*r == '.' || *r == 'e' || *r == 'E') {
                has_float_part = true;
                break;
            }
        }
        if (has_float_part) {
            return CSILK_DB_PARAM_DOUBLE;
        }
    }

    return CSILK_DB_PARAM_TEXT;
}

/*
 * Bind a single parameter value (auto-detected from a string) onto a
 * prepared statement.  Used by the legacy string-based API so the caller
 * keeps the same const char** signature but gets real typed binding.
 */
static int
_csilk_db_bind_auto_param(csilk_stmt_t* stmt, int index, const char* val)
{
    if (!val) {
        return csilk_stmt_bind_null(stmt, index);
    }
    switch (_csilk_db_auto_detect_param_kind(val)) {
    case CSILK_DB_PARAM_INT64:
        return csilk_stmt_bind_int64(stmt, index, (int64_t)strtoll(val, NULL, 10));
    case CSILK_DB_PARAM_DOUBLE:
        return csilk_stmt_bind_double(stmt, index, strtod(val, NULL));
    case CSILK_DB_PARAM_NULL:
        return csilk_stmt_bind_null(stmt, index);
    case CSILK_DB_PARAM_TEXT:
    default:
        return csilk_stmt_bind_text(stmt, index, val);
    }
}

/*
 * Bind an explicit typed parameter onto a prepared statement.
 */
static int
_csilk_db_bind_typed_param(csilk_stmt_t* stmt, int index, const csilk_db_param_t* p)
{
    switch (p->kind) {
    case CSILK_DB_PARAM_INT64:
        return csilk_stmt_bind_int64(stmt, index, p->int64_val);
    case CSILK_DB_PARAM_DOUBLE:
        return csilk_stmt_bind_double(stmt, index, p->double_val);
    case CSILK_DB_PARAM_NULL:
        return csilk_stmt_bind_null(stmt, index);
    case CSILK_DB_PARAM_TEXT:
        return csilk_stmt_bind_text(stmt, index, p->text_val ? p->text_val : "");
    default:
        return -1; /* out-of-range sentinel */
    }
}

/*
 * Run a prepared statement with auto-typed string parameters and return the
 * result as a type-preserving JSON array.  Shared by csilk_db_query_param_json
 * and csilk_db_query_param_json_typed.
 */
static csilk_json_t*
_csilk_db_run_param_stmt_query(csilk_db_pool_t* pool, const char* sql, const char** params)
{
    if (!pool || !sql || !pool->driver || !pool->driver->stmt_prepare ||
        !pool->driver->stmt_query_json || !pool->driver->stmt_close) {
        return NULL;
    }

    uint64_t start = csilk_io_hrtime();
    CSILK_LOG_D("Parameterized database query initiated (prepared): %s", sql);

    db_slot_guard_t guard;
    if (_db_slot_enter(pool, &guard, false) != 0) {
        _csilk_db_record_error(pool, false);
        atomic_fetch_add(&db_errors_total, 1);
        return NULL;
    }

    csilk_stmt_t* stmt = NULL;
    int           rc = pool->driver->stmt_prepare(pool, sql, &stmt);
    if (rc != 0 || !stmt) {
        csilk_db_err_t err = _csilk_db_classify_error(pool, true);
        _db_slot_leave_with_err(&guard, true, err);
        CSILK_LOG_E("Parameterized query failed to prepare statement: %s", sql);
        atomic_fetch_add(&db_errors_total, 1);
        return NULL;
    }

    /* Bind each string param with auto-detection. */
    int bind_ok = 1;
    for (int i = 0; params && params[i]; i++) {
        if (_csilk_db_bind_auto_param(stmt, i + 1, params[i]) != 0) {
            bind_ok = 0;
            break;
        }
    }

    csilk_json_t* result = NULL;
    if (bind_ok) {
        result = pool->driver->stmt_query_json(stmt);
    }
    csilk_db_err_t err = result ? CSILK_DB_OK : _csilk_db_classify_error(pool, true);
    pool->driver->stmt_close(stmt);
    _db_slot_leave_with_err(&guard, true, err);

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    atomic_fetch_add(&db_duration_us_total, duration);

    if (!result) {
        atomic_fetch_add(&db_errors_total, 1);
        CSILK_LOG_E("Parameterized database query failed (duration: %.2f ms): %s",
                    (double)duration / 1000.0,
                    sql);
    } else {
        atomic_fetch_add(&db_queries_total, 1);
        CSILK_LOG_T("Parameterized database query succeeded (duration: %.2f ms): %s",
                    (double)duration / 1000.0,
                    sql);
    }
    return result;
}

/*
 * Run a prepared statement with explicit typed parameters and return the
 * result as a type-preserving JSON array.
 */
static csilk_json_t*
_csilk_db_run_param_stmt_query_typed(csilk_db_pool_t*        pool,
                                     const char*             sql,
                                     const csilk_db_param_t* params)
{
    if (!pool || !sql || !params || !pool->driver || !pool->driver->stmt_prepare ||
        !pool->driver->stmt_query_json || !pool->driver->stmt_close) {
        return NULL;
    }

    uint64_t start = csilk_io_hrtime();
    CSILK_LOG_D("Parameterized database query initiated (typed prepared): %s", sql);

    db_slot_guard_t guard;
    if (_db_slot_enter(pool, &guard, false) != 0) {
        _csilk_db_record_error(pool, false);
        atomic_fetch_add(&db_errors_total, 1);
        return NULL;
    }

    csilk_stmt_t* stmt = NULL;
    int           rc = pool->driver->stmt_prepare(pool, sql, &stmt);
    if (rc != 0 || !stmt) {
        csilk_db_err_t err = _csilk_db_classify_error(pool, true);
        _db_slot_leave_with_err(&guard, true, err);
        CSILK_LOG_E("Typed parameterized query failed to prepare statement: %s", sql);
        atomic_fetch_add(&db_errors_total, 1);
        return NULL;
    }

    /* Bind each typed param; stop at the sentinel (out-of-range kind).
     * all_binds_ok stays true if we reached the sentinel without any bind
     * failure; it is false if a bind failed before the sentinel.  An
     * empty parameter list (sentinel at index 0) leaves all_binds_ok true
     * and binds nothing — a 0-param SELECT/DML is valid and still runs. */
    bool all_binds_ok = true;
    for (int i = 0;; i++) {
        if (params[i].kind > CSILK_DB_PARAM_NULL) {
            break; /* sentinel reached; every prior bind succeeded */
        }
        if (_csilk_db_bind_typed_param(stmt, i + 1, &params[i]) != 0) {
            all_binds_ok = false;
            break;
        }
    }

    csilk_json_t* result = NULL;
    if (all_binds_ok) {
        result = pool->driver->stmt_query_json(stmt);
    }
    csilk_db_err_t err = result ? CSILK_DB_OK : _csilk_db_classify_error(pool, true);
    pool->driver->stmt_close(stmt);
    _db_slot_leave_with_err(&guard, true, err);

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    atomic_fetch_add(&db_duration_us_total, duration);

    if (!result) {
        atomic_fetch_add(&db_errors_total, 1);
        CSILK_LOG_E("Typed parameterized database query failed (duration: %.2f ms): %s",
                    (double)duration / 1000.0,
                    sql);
    } else {
        atomic_fetch_add(&db_queries_total, 1);
    }
    return result;
}

/*
 * Run a prepared statement with auto-typed string parameters (DML path).
 */
static int
_csilk_db_run_param_stmt_exec(csilk_db_pool_t* pool, const char* sql, const char** params)
{
    if (!pool || !sql || !params || !pool->driver || !pool->driver->stmt_prepare ||
        !pool->driver->stmt_execute || !pool->driver->stmt_close) {
        return -1;
    }

    uint64_t start = csilk_io_hrtime();
    CSILK_LOG_D("Parameterized database exec initiated (prepared): %s", sql);

    db_slot_guard_t guard;
    if (_db_slot_enter(pool, &guard, false) != 0) {
        _csilk_db_record_error(pool, false);
        return -1;
    }

    csilk_stmt_t* stmt = NULL;
    int           rc = pool->driver->stmt_prepare(pool, sql, &stmt);
    if (rc != 0 || !stmt) {
        csilk_db_err_t err = _csilk_db_classify_error(pool, true);
        _db_slot_leave_with_err(&guard, true, err);
        CSILK_LOG_E("Parameterized exec failed to prepare statement: %s", sql);
        return -1;
    }

    int bind_ok = 1;
    for (int i = 0; params[i]; i++) {
        if (_csilk_db_bind_auto_param(stmt, i + 1, params[i]) != 0) {
            bind_ok = 0;
            break;
        }
    }

    int64_t aff = 0;
    int     exec_rc = -1;
    if (bind_ok) {
        exec_rc = pool->driver->stmt_execute(stmt, &aff);
    }
    csilk_db_err_t err = (exec_rc == 0) ? CSILK_DB_OK : _csilk_db_classify_error(pool, true);
    pool->driver->stmt_close(stmt);
    _db_slot_leave_with_err(&guard, true, err);

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    atomic_fetch_add(&db_duration_us_total, duration);

    if (exec_rc != 0) {
        atomic_fetch_add(&db_errors_total, 1);
        CSILK_LOG_E(
            "Parameterized exec failed (duration: %.2f ms): %s", (double)duration / 1000.0, sql);
    } else {
        atomic_fetch_add(&db_execs_total, 1);
    }
    return exec_rc;
}

/*
 * Run a prepared statement with explicit typed parameters (DML path).
 */
static int
_csilk_db_run_param_stmt_exec_typed(csilk_db_pool_t*        pool,
                                    const char*             sql,
                                    const csilk_db_param_t* params)
{
    if (!pool || !sql || !params || !pool->driver || !pool->driver->stmt_prepare ||
        !pool->driver->stmt_execute || !pool->driver->stmt_close) {
        return -1;
    }

    uint64_t start = csilk_io_hrtime();
    CSILK_LOG_D("Parameterized database exec initiated (typed prepared): %s", sql);

    db_slot_guard_t guard;
    if (_db_slot_enter(pool, &guard, false) != 0) {
        _csilk_db_record_error(pool, false);
        return -1;
    }

    csilk_stmt_t* stmt = NULL;
    int           rc = pool->driver->stmt_prepare(pool, sql, &stmt);
    if (rc != 0 || !stmt) {
        csilk_db_err_t err = _csilk_db_classify_error(pool, true);
        _db_slot_leave_with_err(&guard, true, err);
        CSILK_LOG_E("Typed parameterized exec failed to prepare statement: %s", sql);
        return -1;
    }

    int bind_ok = 1;
    for (int i = 0;; i++) {
        if (params[i].kind > CSILK_DB_PARAM_NULL) {
            break; /* sentinel */
        }
        if (_csilk_db_bind_typed_param(stmt, i + 1, &params[i]) != 0) {
            bind_ok = 0;
            break;
        }
    }

    int64_t aff = 0;
    int     exec_rc = -1;
    if (bind_ok) {
        exec_rc = pool->driver->stmt_execute(stmt, &aff);
    }
    csilk_db_err_t err = (exec_rc == 0) ? CSILK_DB_OK : _csilk_db_classify_error(pool, true);
    pool->driver->stmt_close(stmt);
    _db_slot_leave_with_err(&guard, true, err);

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    atomic_fetch_add(&db_duration_us_total, duration);

    if (exec_rc != 0) {
        atomic_fetch_add(&db_errors_total, 1);
        CSILK_LOG_E("Typed parameterized exec failed (duration: %.2f ms): %s",
                    (double)duration / 1000.0,
                    sql);
    } else {
        atomic_fetch_add(&db_execs_total, 1);
    }
    return exec_rc;
}

/** @brief Execute a parameterised SELECT query with ? placeholders.
 *
 * Now backed by a real prepared statement (csilk#5): parameters are
 * auto-typed and bound via the driver's stmt_bind_* callbacks instead of
 * string concatenation.  The result set is type-preserving (csilk#2).
 *
 * @param pool   Connection pool.
 * @param sql    SQL pattern with ? placeholders.
 * @param params NULL-terminated array of string values. */
csilk_json_t*
csilk_db_query_param_json(csilk_db_pool_t* pool, const char* sql, const char** params)
{
    if (!pool || !sql || !params) {
        CSILK_LOG_E("Parameterized query failed: invalid pool, sql, or params");
        return NULL;
    }
    return _csilk_db_run_param_stmt_query(pool, sql, params);
}

csilk_json_t*
csilk_db_query_param_json_typed(csilk_db_pool_t*        pool,
                                const char*             sql,
                                const csilk_db_param_t* params)
{
    if (!pool || !sql || !params) {
        CSILK_LOG_E("Typed parameterized query failed: invalid arguments");
        return NULL;
    }
    return _csilk_db_run_param_stmt_query_typed(pool, sql, params);
}

/*
 * Walk a type-preserving JSON result (an array of row objects) and, for each
 * declared JSON column, replace string values that look like JSON (start with
 * '[' or '{') with the parsed JSON node.  On parse failure the original string
 * is kept.  This gives callers the option to opt specific TEXT columns into
 * native JSON mounting while keeping other columns as string scalars.
 *
 * The result array itself is returned (ownership unchanged); the caller still
 * owns and must free it with csilk_json_free().
 */
static csilk_json_t*
_csilk_db_detect_json_columns(csilk_json_t* result, const char* const* json_columns)
{
    if (!result || !json_columns || !json_columns[0]) {
        return result;
    }

    size_t rows = csilk_json_array_size(result);
    for (size_t i = 0; i < rows; i++) {
        csilk_json_t* row = csilk_json_array_get(result, i);
        if (!row || !csilk_json_is_object(row)) {
            continue;
        }

        for (int c = 0; json_columns[c]; c++) {
            const char* col = json_columns[c];
            if (!col) {
                continue;
            }
            csilk_json_t* val = csilk_json_get(row, col);
            if (!val || !csilk_json_is_string(val)) {
                continue; /* only string values are considered; empty/non-JSON strings keep their scalar */
            }
            const char* s = csilk_json_string_value(val);
            if (!s || !(s[0] == '[' || s[0] == '{')) {
                continue;
            }
            csilk_json_t* parsed = csilk_json_parse(s);
            if (parsed) {
                /*
                 * Replace the existing key in place (removing the original scalar
                 * entry via yyjson_mut_obj_put) while copying/re-binding the
                 * immutable parsed node onto the row document.
                 */
                (void)_csilk_json_replace_object(row, col, parsed);
            }
        }
    }
    return result;
}

/** @brief Execute a parameterised SELECT query with ? placeholders and opt-in JSON columns.
 *
 * Like csilk_db_query_param_json, but for each column name in @p json_columns
 * (a NULL-terminated array) that contains a string value which looks like JSON
 * (starts with '[' or '{'), the value is parsed and mounted as a native JSON
 * object/array instead of a string scalar.  Columns not in the list keep the
 * default type-preserving behaviour.  See _csilk_db_detect_json_columns().
 *
 * @param pool          Connection pool.
 * @param sql           SQL with ? placeholders.
 * @param params        NULL-terminated array of string values.
 * @param json_columns  NULL-terminated array of column names to JSON-decode.
 * @return A csilk_json array of row objects, or NULL on failure. */
csilk_json_t*
csilk_db_query_param_json_with_columns(csilk_db_pool_t*   pool,
                                       const char*        sql,
                                       const char**       params,
                                       const char* const* json_columns)
{
    if (!pool || !sql || !params) {
        CSILK_LOG_E("Parameterized query with columns failed: invalid arguments");
        return NULL;
    }
    csilk_json_t* result = _csilk_db_run_param_stmt_query(pool, sql, params);
    if (!result) {
        return NULL;
    }
    return _csilk_db_detect_json_columns(result, json_columns);
}

/** @brief Execute a SELECT query and return the rows as a JSON array with opt-in JSON columns.
 *
 * Like csilk_db_query_json, but for each column name in @p json_columns
 * (a NULL-terminated array) that contains a string value which looks like JSON
 * (starts with '[' or '{'), the value is parsed and mounted as a native JSON
 * object/array instead of a string scalar.  Columns not in the list keep the
 * default all-string behaviour of csilk_db_query_json.
 *
 * @param pool         Connection pool.
 * @param sql          SQL SELECT statement.
 * @param json_columns NULL-terminated array of column names to JSON-decode.
 * @return A csilk_json array of row objects, or NULL on failure. */
csilk_json_t*
csilk_db_query_json_with_columns(csilk_db_pool_t*   pool,
                                 const char*        sql,
                                 const char* const* json_columns)
{
    if (!pool || !pool->driver || !pool->driver->query) {
        CSILK_LOG_E("Database query with columns failed: invalid pool, driver, or query method");
        return NULL;
    }

    uint64_t start = csilk_io_hrtime();
    CSILK_LOG_D("Database query initiated (with JSON columns): %s", sql);

    db_slot_guard_t guard;
    bool            had_conn = (_db_slot_enter(pool, &guard, false) == 0);
    csilk_json_t*   result = NULL;
    if (had_conn) {
        result = _db_query_json_locked(pool, sql, json_columns);
        csilk_db_err_t err = result ? CSILK_DB_OK : _csilk_db_classify_error(pool, true);
        _db_slot_leave_with_err(&guard, true, err);
    } else {
        _csilk_db_record_error(pool, false);
    }

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    atomic_fetch_add(&db_duration_us_total, duration);

    if (!result) {
        atomic_fetch_add(&db_errors_total, 1);
        CSILK_LOG_E("Database query with columns failed (duration: %.2f ms): %s",
                    (double)duration / 1000.0,
                    sql);
        return NULL;
    }

    atomic_fetch_add(&db_queries_total, 1);
    CSILK_LOG_T("Database query with columns succeeded (duration: %.2f ms): %s",
                (double)duration / 1000.0,
                sql);
    return result;
}

/** @brief Execute a parameterised statement (INSERT/UPDATE/DELETE) with ?
 *  placeholders.
 *
 * Now backed by a real prepared statement (csilk#5): parameters are
 * auto-typed and bound via the driver's stmt_bind_* callbacks instead of
 * string concatenation, which eliminates both the type-loss (numeric
 * columns compared as strings) and the SQL-injection escape (incomplete
 * quote-doubling in LIKE / comment contexts) of the old path.
 *
 * @param pool   Database pool.
 * @param sql    SQL with ? placeholders.
 * @param params NULL-terminated array of string values.
 * @return 0 on success, -1 on failure.
 *
 * @note For full control over parameter types, use csilk_db_exec_param_typed(). */
int
csilk_db_exec_param(csilk_db_pool_t* pool, const char* sql, const char** params)
{
    if (!pool || !sql || !params) {
        CSILK_LOG_E("Parameterized exec failed: invalid arguments");
        return -1;
    }
    return _csilk_db_run_param_stmt_exec(pool, sql, params);
}

int
csilk_db_exec_param_typed(csilk_db_pool_t* pool, const char* sql, const csilk_db_param_t* params)
{
    if (!pool || !sql || !params) {
        CSILK_LOG_E("Typed parameterized exec failed: invalid arguments");
        return -1;
    }
    return _csilk_db_run_param_stmt_exec_typed(pool, sql, params);
}

/* --- Driver Registry --- */

/** @brief Lazily initialise the driver-registry mutex (idempotent). */
