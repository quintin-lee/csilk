/**
 * @file db_stmt.c
 * @brief Split translation unit from db.c (structure refactor).
 * @copyright MIT License
 */

#include "csilk/drivers/db.h"
#include "db_internal.h"
#include "csilk/csilk.h"
#include "csilk/core/log.h"
#include "csilk/core/sync.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <csilk/core/sys_io.h>

#include "csilk/core/json/json.h"

int
csilk_stmt_prepare(csilk_db_pool_t* pool, const char* sql, csilk_stmt_t** out_stmt)
{
    if (!pool || !sql || !out_stmt) {
        return -1;
    }
    if (!pool->driver || !pool->driver->stmt_prepare) {
        return -1;
    }
    db_slot_guard_t guard;
    if (_db_slot_enter(pool, &guard, true) != 0) {
        return -1;
    }
    int rc = pool->driver->stmt_prepare(pool, sql, out_stmt);
    _db_slot_leave_with_err(&guard, false, CSILK_DB_OK);
    return rc;
}

int
csilk_stmt_bind_int64(csilk_stmt_t* stmt, int index, int64_t val)
{
    if (!stmt || !stmt->pool || !stmt->pool->driver || !stmt->pool->driver->stmt_bind_int64) {
        return -1;
    }
    return stmt->pool->driver->stmt_bind_int64(stmt, index, val);
}

int
csilk_stmt_bind_double(csilk_stmt_t* stmt, int index, double val)
{
    if (!stmt || !stmt->pool || !stmt->pool->driver || !stmt->pool->driver->stmt_bind_double) {
        return -1;
    }
    return stmt->pool->driver->stmt_bind_double(stmt, index, val);
}

int
csilk_stmt_bind_text(csilk_stmt_t* stmt, int index, const char* val)
{
    if (!stmt || !stmt->pool || !stmt->pool->driver || !stmt->pool->driver->stmt_bind_text) {
        return -1;
    }
    return stmt->pool->driver->stmt_bind_text(stmt, index, val);
}

int
csilk_stmt_bind_null(csilk_stmt_t* stmt, int index)
{
    if (!stmt || !stmt->pool || !stmt->pool->driver || !stmt->pool->driver->stmt_bind_null) {
        return -1;
    }
    return stmt->pool->driver->stmt_bind_null(stmt, index);
}

int
csilk_stmt_execute(csilk_stmt_t* stmt, int64_t* out_affected_rows)
{
    if (!stmt || !stmt->pool || !stmt->pool->driver || !stmt->pool->driver->stmt_execute) {
        return -1;
    }
    db_slot_guard_t guard;
    if (_db_slot_enter(stmt->pool, &guard, true) != 0) {
        return -1;
    }
    int rc = stmt->pool->driver->stmt_execute(stmt, out_affected_rows);
    _db_slot_leave_with_err(&guard, false, CSILK_DB_OK);
    return rc;
}

csilk_json_t*
csilk_stmt_query_json(csilk_stmt_t* stmt)
{
    if (!stmt || !stmt->pool || !stmt->pool->driver || !stmt->pool->driver->stmt_query_json) {
        return NULL;
    }
    db_slot_guard_t guard;
    if (_db_slot_enter(stmt->pool, &guard, true) != 0) {
        return NULL;
    }
    csilk_json_t* res = stmt->pool->driver->stmt_query_json(stmt);
    _db_slot_leave_with_err(&guard, false, CSILK_DB_OK);
    return res;
}

void
csilk_stmt_close(csilk_stmt_t* stmt)
{
    if (!stmt) {
        return;
    }
    csilk_db_pool_t* pool = stmt->pool;
    if (pool && pool->driver && pool->driver->stmt_close) {
        db_slot_guard_t guard;
        if (_db_slot_enter(pool, &guard, true) == 0) {
            pool->driver->stmt_close(stmt);
            _db_slot_leave_with_err(&guard, false, CSILK_DB_OK);
        } else {
            pool->driver->stmt_close(stmt);
        }
    } else {
        free(stmt);
    }
}

csilk_stmt_t*
csilk_stmt_alloc(csilk_db_pool_t* pool, void* handle)
{
    if (!pool) {
        return NULL;
    }
    csilk_stmt_t* stmt = calloc(1, sizeof(csilk_stmt_t));
    if (!stmt) {
        return NULL;
    }
    stmt->pool = pool;
    stmt->handle = handle;
    return stmt;
}

void*
csilk_stmt_get_handle(const csilk_stmt_t* stmt)
{
    return stmt ? stmt->handle : NULL;
}

void
csilk_stmt_free(csilk_stmt_t* stmt)
{
    if (!stmt) {
        return;
    }
    stmt->handle = NULL;
    free(stmt);
}
