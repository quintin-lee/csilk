/**
 * @file db_query.c
 * @brief Split translation unit from db.c (structure refactor).
 * @copyright MIT License
 */

#include "csilk/drivers/db.h"
#include "db_internal.h"
#include "csilk/csilk.h"
#include "csilk/core/log.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "csilk/core/trace_hooks.h"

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
        target_loop = csilk_worker_get_current_loop();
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
