/**
 * @file db_pool_lifecycle.c
 * @brief Database connection pool lifecycle, error recording, and dialect configuration.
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

const char*
csilk_db_pool_get_driver_name(csilk_db_pool_t* pool)
{
    return (pool && pool->driver) ? pool->driver->name : NULL;
}

/** @brief Store a driver-level connection handle.
 *
 * Typically called by the driver's connect() callback.  The pool takes
 * ownership of the pointer; the driver's disconnect() callback is
 * responsible for freeing it. */
void
csilk_db_pool_set_connection(csilk_db_pool_t* pool, void* conn)
{
    if (pool) {
        pool->connection = conn;
    }
}

/** @brief Internal: execute a query and return the result as a csilk_json array.
 *
 * ## Row-to-JSON conversion
 *   1. Call driver->query() to get the raw tabular result (rows + columns).
 *   2. Create an empty csilk_json array.
 *   3. For each row (result.rows[i]):
 *      a. Create a csilk_json object.
 *      b. For each field (row->values[j]):
 *         - Add (column_name[j], field_value) as a string key-value pair.
 *         - If column_names is NULL, use "col" as the key.
 *         - NULL values are skipped (not added to the object).
 *      c. Append the object to the array.
 *   4. Call driver->free_result() to release the driver's memory.
 *   5. Return the csilk_json array (caller must csilk_json_free()).
 *
 * All values are represented as csilk_json strings — no type inference is
 * attempted. The caller can parse numerics/bools with csilk_json_get_number
 * etc. if needed.
 *
 * @param pool Database pool with an active connection.
 * @param sql  SQL query string.
 * @return A csilk_json array of row objects, or NULL on failure.
 * @note The returned csilk_json must be freed by the caller with csilk_json_free().
 * @warning The pool mutex must be held for the duration of this call. */
CSILK_INTERNAL csilk_json_t*
_db_query_json_locked(csilk_db_pool_t* pool, const char* sql, const char* const* json_columns)
{
    csilk_db_result_t result = {0};
    if (pool->driver->query(pool, sql, &result) != 0) {
        return NULL;
    }

    csilk_json_t* array = csilk_json_array();
    if (!array) {
        pool->driver->free_result(&result);
        return NULL;
    }

    for (int i = 0; i < result.row_count; i++) {
        csilk_json_t* obj = csilk_json_object();
        if (!obj) {
            csilk_json_free(array);
            pool->driver->free_result(&result);
            return NULL;
        }

        csilk_db_row_t* row = result.rows[i];
        for (int j = 0; j < row->count; j++) {
            const char* key = result.column_names ? result.column_names[j] : "col";
            const char* val = row->values[j];
            if (!val) {
                continue;
            }

            /* When json_columns is set and this column is declared a JSON column, attempt
             * to parse string values that look like JSON (start with '[' or '{') into
             * native JSON objects/arrays.  On parse failure, fall back to a string scalar
             * so the value is preserved as-is. */
            if (json_columns && (val[0] == '[' || val[0] == '{')) {
                bool is_json_col = false;
                for (int k = 0; json_columns[k]; k++) {
                    if (json_columns[k] && strcmp(json_columns[k], key) == 0) {
                        is_json_col = true;
                        break;
                    }
                }
                if (is_json_col) {
                    csilk_json_t* parsed = csilk_json_parse(val);
                    if (parsed) {
                        csilk_json_add_object(obj, key, parsed);
                        continue;
                    }
                }
            }

            csilk_json_add_object(obj, key, csilk_json_string_new(val));
        }
        csilk_json_array_append(array, obj);
    }

    pool->driver->free_result(&result);
    return array;
}

/** @brief Create a new database connection pool with the named driver.
 *
 * ## Pool creation
 *   1. Look up the driver by name in the global registry.
 *   2. calloc the pool struct, init the pool mutex.
 *   3. Call driver->connect() with the DSN — this may block for network
 *      round-trips.
 *   4. On success: return the pool. On failure: destroy mutex, free pool.
 *
 * The pool holds exactly ONE connection (mutex-serialized access). This is
 * intentional — the caller is expected to manage a pool of pools if
 * concurrency is needed.
 *
 * @param driver_name Registered driver name (e.g., "sqlite3").
 * @param dsn         Data source name (e.g., "/tmp/test.db" or "host=..."). */
csilk_db_pool_t*
csilk_db_pool_new(const char* driver_name, const char* dsn)
{
    return csilk_db_pool_new_ex(driver_name, dsn, 1);
}

/** @brief Create a multi-connection database pool (csilk#6).
 *
 * Opens max_conns connections to the driver and stores them in an idle
 * list.  csilk_db_pool_acquire picks a free connection; csilk_db_pool_put
 * returns it.  For single-connection pools (max_conns == 1) the behaviour
 * is identical to csilk_db_pool_new.
 *
 * High-level APIs always use connections[0] under the pool mutex, so they
 * work unchanged.  The multi-connection value is that concurrent callers of
 * csilk_db_pool_acquire can each get a DIFFERENT connection and work in
 * parallel (PostgreSQL / MySQL / Redis).  For SQLite the file-level lock
 * serialises writes anyway, so max_conns > 1 is mostly useful for
 * concurrent read-only access.
 *
 * @param driver_name  Driver name.
 * @param dsn          Data source name.
 * @param max_conns    Number of connections to open (1 to CSILK_DB_POOL_MAX_CONNS).
 * @return A new pool, or NULL on failure.
 */
csilk_db_pool_t*
csilk_db_pool_new_ex(const char* driver_name, const char* dsn, int max_conns)
{
    if (!driver_name) {
        CSILK_LOG_E("Failed to create database pool: driver_name is NULL");
        return NULL;
    }
    if (max_conns < 1) {
        max_conns = 1;
    }
    if (max_conns > CSILK_DB_POOL_MAX_CONNS) {
        max_conns = CSILK_DB_POOL_MAX_CONNS;
    }

    csilk_db_driver_t* driver = csilk_db_get_driver(driver_name);
    if (!driver) {
        CSILK_LOG_E("Failed to create database pool: driver '%s' not found", driver_name);
        return NULL;
    }

    csilk_db_pool_t* pool = calloc(1, sizeof(csilk_db_pool_t));
    if (!pool) {
        CSILK_LOG_E("Failed to allocate memory for database pool (driver: '%s')", driver_name);
        return NULL;
    }

    csilk_mutex_init(&pool->mutex);
    csilk_cond_init(&pool->pool_cond);
    pool->pool_closing = 0;
    pool->driver = driver;
    pool->max_conns = max_conns;
    pool->conn_holder_set = false;
    pool->conn_holder = csilk_thread_self();
    for (int i = 0; i < CSILK_DB_POOL_MAX_CONNS; i++) {
        pool->conn_holder_flags[i] = false;
    }

    for (int i = 0; i < max_conns; i++) {
        pool->connection = NULL;
        if (driver->connect(pool, dsn) != 0) {
            CSILK_LOG_E("Database connection %d/%d failed for driver '%s' (DSN: '%s')",
                        i + 1,
                        max_conns,
                        driver_name,
                        dsn);
            for (int j = 0; j < i; j++) {
                if (pool->connections[j]) {
                    pool->connection = pool->connections[j];
                    if (driver->disconnect) {
                        driver->disconnect(pool);
                    }
                    pool->connections[j] = NULL;
                }
            }
            csilk_mutex_destroy(&pool->mutex);
            csilk_cond_destroy(&pool->pool_cond);
            free(pool);
            return NULL;
        }
        pool->connections[i] = pool->connection;
        pool->connection = NULL;

        if (pool->on_open_cb && pool->connections[i]) {
            pool->connection = pool->connections[i];
            pool->on_open_cb(pool, pool->on_open_ctx);
            pool->connection = NULL;
        }
    }

    pool->connection = pool->connections[0];

    CSILK_LOG_I("Database pool created: %d connection(s), driver '%s' (DSN: '%s')",
                max_conns,
                driver_name,
                dsn);
    return pool;
}

/** @brief Free a database pool and its underlying connection.
 *
 * ## Teardown
 *   1. Call driver->disconnect() — closes the database connection.
 *   2. Destroy the pool mutex.
 *   3. Free the pool struct.
 *
 * The driver's free_result is not called here — any outstanding results
 * must have been freed by the caller. */
void
csilk_db_pool_free(csilk_db_pool_t* pool)
{
    if (!pool) {
        return;
    }
    int n = pool->max_conns > 0 ? pool->max_conns : 1;
    CSILK_LOG_D("Freeing database pool (%d conn) for driver '%s'",
                n,
                pool->driver ? pool->driver->name : "unknown");
    /* Wake any threads blocked in csilk_db_pool_acquire_timeout or csilk_db_with_conn
     * so they can observe pool_closing and return -1 promptly. */
    csilk_mutex_lock(&pool->mutex);
    pool->pool_closing = 1;
    while (pool->async_wait_head) {
        csilk_db_async_waiter_t* w = pool->async_wait_head;
        pool->async_wait_head = w->next;
        w->resume_fn(w->arg, NULL, 0);
        free(w);
    }
    pool->async_wait_tail = NULL;
    csilk_cond_broadcast(&pool->pool_cond);
    csilk_mutex_unlock(&pool->mutex);

    /* Capture the driver vtable pointer before the loop: a driver's disconnect
     * may NULL out pool->driver (or the vtable) as part of teardown, and the
     * next iteration must not re-read a stale/dangling vtable pointer. */
    const csilk_db_driver_t* drv = pool->driver;
    /* Drop any thread-local binding to this pool so disconnect() resolves the
     * handle from pool->connection for the slot being closed, not a stale
     * bound connection. */
    if (tls_bound_pool == pool) {
        tls_bound_pool = NULL;
        tls_bound_conn = NULL;
    }
    if (drv && drv->disconnect) {
        for (int i = 0; i < n; i++) {
            if (pool->connections[i]) {
                pool->connection = pool->connections[i];
                drv->disconnect(pool);
            }
        }
    }
    csilk_mutex_destroy(&pool->mutex);
    csilk_cond_destroy(&pool->pool_cond);
    free(pool);
}

CSILK_INTERNAL csilk_db_err_t
_csilk_db_classify_error(csilk_db_pool_t* pool, bool had_connection)
{
    if (!pool || !had_connection) {
        return CSILK_DB_ERR_CONN;
    }
    if (pool->driver && pool->driver->last_error) {
        csilk_db_err_t err = CSILK_DB_ERR_SQL;
        if (pool->driver->last_error(pool, &err) == 0 && err != CSILK_DB_OK) {
            return err;
        }
    }
    return CSILK_DB_ERR_SQL;
}

/*
 * Record the most recent error category on the pool (csilk#8).
 *
 * If the driver provides a last_error callback, consult it; otherwise
 * fall back to the generic core mapping.  The generic mapping is coarse
 * but still more useful than a bare -1: a NULL connection means ERR_CONN,
 * a driver that refused the SQL means ERR_SQL.
 */
CSILK_INTERNAL void
_csilk_db_record_error(csilk_db_pool_t* pool, bool had_connection)
{
    if (!pool) {
        return;
    }
    csilk_db_err_t err = _csilk_db_classify_error(pool, had_connection);
    tls_last_err = err;
    csilk_mutex_lock(&pool->mutex);
    pool->last_err = err;
    csilk_mutex_unlock(&pool->mutex);
}

/** @brief Register an on-open hook (csilk#4). */
void
csilk_db_pool_on_open(csilk_db_pool_t* pool, csilk_db_on_open_fn cb, void* ctx)
{
    if (!pool) {
        return;
    }
    csilk_mutex_lock(&pool->mutex);
    pool->on_open_cb = cb;
    pool->on_open_ctx = ctx;
    /* If a connection is already open, apply the hook now so the pool
     * benefits immediately (idempotent). */
    void* conn = pool->connection;
    csilk_mutex_unlock(&pool->mutex);
    if (cb && conn) {
        cb(pool, ctx);
    }
}

int
csilk_db_is_nonblocking(const csilk_db_pool_t* pool)
{
    if (!pool) {
        return 0;
    }
    return pool->is_nonblocking ? 1 : 0;
}

int
csilk_db_set_nonblocking(csilk_db_pool_t* pool, int enable)
{
    if (!pool || !pool->driver) {
        return -1;
    }
    if (pool->driver->set_nonblocking) {
        int rc = pool->driver->set_nonblocking(pool, enable);
        if (rc != 0) {
            return rc;
        }
    } else if (enable) {
        /* Driver does not support non-blocking socket mode */
        return -1;
    }
    pool->is_nonblocking = (enable != 0);
    return 0;
}

/** @brief Get the most recent database error category (csilk#8). */
csilk_db_err_t
csilk_db_last_error(csilk_db_pool_t* pool)
{
    if (!pool) {
        return CSILK_DB_ERR_CONN;
    }
    csilk_mutex_lock(&pool->mutex);
    csilk_db_err_t err = pool->last_err;
    csilk_mutex_unlock(&pool->mutex);
    return err;
}

/**
 * @brief Apply a dialect-specific database optimisation (csilk#4).
 *
 * Delegates to the driver's set_pragma callback when present; otherwise
 * renders the kind to a SQLite PRAGMA string and executes it (SQLite is
 * the only dialect csilk has a built-in driver for that exposes PRAGMA).
 * A driver that does not support the kind returns 0 (no-op) so the same
 * caller code works regardless of the active driver.
 */
int
csilk_db_set_pragma(csilk_db_pool_t* pool, int kind, const char* value)
{
    if (!pool || !pool->driver) {
        CSILK_LOG_E("csilk_db_set_pragma: invalid pool or driver");
        return -1;
    }

    /* Prefer the driver's own rendering when it provides one. */
    if (pool->driver->set_pragma) {
        return pool->driver->set_pragma(pool, kind, value);
    }

    /* Fallback: render a SQLite PRAGMA string and execute it.  This is
     * correct when the driver is SQLite; for non-SQLite drivers the
     * PRAGMA string will fail, which the caller should treat as a no-op
     * (the no-driver-callback path is only reached by drivers that did
     * not implement set_pragma — currently the built-in SQLite driver,
     * which does implement it, so this fallback is rarely taken). */
    char sql[256];
    switch (kind) {
    case CSILK_DB_PRAGMA_JOURNAL_MODE:
        snprintf(sql, sizeof(sql), "PRAGMA journal_mode=%s;", value ? value : "WAL");
        break;
    case CSILK_DB_PRAGMA_BUSY_TIMEOUT:
        snprintf(sql, sizeof(sql), "PRAGMA busy_timeout=%s;", value ? value : "5000");
        break;
    case CSILK_DB_PRAGMA_SYNCHRONOUS:
        snprintf(sql, sizeof(sql), "PRAGMA synchronous=%s;", value ? value : "NORMAL");
        break;
    case CSILK_DB_PRAGMA_FOREIGN_KEYS:
        snprintf(sql, sizeof(sql), "PRAGMA foreign_keys=%s;", value ? value : "ON");
        break;
    case CSILK_DB_PRAGMA_CUSTOM:
    default:
        snprintf(sql, sizeof(sql), "%s", value ? value : "");
        break;
    }
    if (!sql[0]) {
        return 0; /* nothing to do */
    }
    CSILK_LOG_W("csilk_db_set_pragma: driver '%s' has no set_pragma callback; "
                "rendering SQLite PRAGMA fallback: %s",
                pool->driver->name ? pool->driver->name : "unknown",
                sql);
    int rc = csilk_db_exec(pool, sql);
    return rc;
}
