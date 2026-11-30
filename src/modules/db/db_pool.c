/**
 * @file db_pool.c
 * @brief Split translation unit from db.c (structure refactor).
 * @copyright MIT License
 */

#include "csilk/drivers/db.h"
#include "db_internal.h"
#include "csilk/csilk.h"
#include "csilk/core/sync.h"
#include "csilk/core/internal.h"
#include "core/internal/json_ops.h"
#include "core/internal/obs_registry.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <csilk/core/sys_io.h>

#include "csilk/core/json/json.h"

void*
csilk_db_pool_get_connection(csilk_db_pool_t* pool)
{
    if (!pool) {
        return NULL;
    }
    if (tls_bound_pool == pool && tls_bound_conn != NULL) {
        return tls_bound_conn;
    }
    return pool->connection;
}

static bool
_db_pool_has_any_conn_locked(const csilk_db_pool_t* pool)
{
    if (!pool) {
        return false;
    }
    int n = pool->max_conns > 0 ? pool->max_conns : 1;
    if (n > 1) {
        for (int i = 0; i < n; i++) {
            if (pool->connections[i]) {
                return true;
            }
        }
        return false;
    }
    return pool->connection != NULL;
}

static bool
_db_pool_has_free_slot_locked(const csilk_db_pool_t* pool)
{
    if (!pool) {
        return false;
    }
    int n = pool->max_conns > 0 ? pool->max_conns : 1;
    if (n > 1) {
        for (int i = 0; i < n; i++) {
            if (pool->connections[i] && !pool->conn_holder_flags[i]) {
                return true;
            }
        }
        return false;
    }
    return (pool->connection != NULL && !pool->conn_holder_set);
}

static bool
_db_claim_slot_locked(csilk_db_pool_t* pool,
                      csilk_thread_t   me,
                      bool             pin_slot0,
                      int*             out_slot,
                      void**           out_conn,
                      bool*            out_reentrant)
{
    int n = pool->max_conns > 0 ? pool->max_conns : 1;
    if (n > 1) {
        /* 1. Check if calling thread already holds a slot (reentrant/idempotent). */
        for (int i = 0; i < n; i++) {
            if (pool->connections[i] && pool->conn_holder_flags[i] && pool->conn_holders[i] == me) {
                *out_slot = i;
                *out_conn = pool->connections[i];
                *out_reentrant = true;
                return true;
            }
        }
        /* 2. Claim an available slot (or slot 0 only when pin_slot0 is requested). */
        int limit = pin_slot0 ? 1 : n;
        for (int i = 0; i < limit; i++) {
            if (!pool->connections[i]) {
                continue;
            }
            if (!pool->conn_holder_flags[i]) {
                pool->conn_holder_flags[i] = true;
                pool->conn_holders[i] = me;
                *out_slot = i;
                *out_conn = pool->connections[i];
                *out_reentrant = false;
                return true;
            }
        }
        return false;
    }

    if (!pool->connection) {
        return false;
    }
    if (pool->conn_holder_set) {
        if (pool->conn_holder == me) {
            *out_slot = 0;
            *out_conn = pool->connection;
            *out_reentrant = true;
            return true;
        }
        return false;
    }
    pool->conn_holder = me;
    pool->conn_holder_set = true;
    *out_slot = 0;
    *out_conn = pool->connection;
    *out_reentrant = false;
    return true;
}

static void
_db_release_slot_locked(csilk_db_pool_t* pool, int slot)
{
    int n = pool->max_conns > 0 ? pool->max_conns : 1;
    if (n > 1) {
        if (slot >= 0 && slot < n) {
            pool->conn_holder_flags[slot] = false;
        }
    } else {
        pool->conn_holder_set = false;
    }
}

CSILK_INTERNAL int
_db_slot_enter(csilk_db_pool_t* pool, db_slot_guard_t* g, bool pin_slot0)
{
    memset(g, 0, sizeof(*g));
    if (!pool) {
        return -1;
    }
    csilk_thread_t me = csilk_thread_self();
    csilk_mutex_lock(&pool->mutex);
    if (pool->pool_closing || !_db_pool_has_any_conn_locked(pool)) {
        csilk_mutex_unlock(&pool->mutex);
        return -1;
    }
    while (!_db_claim_slot_locked(pool, me, pin_slot0, &g->slot, &g->conn, &g->reentrant)) {
        csilk_cond_wait(&pool->pool_cond, &pool->mutex);
        if (pool->pool_closing || !_db_pool_has_any_conn_locked(pool)) {
            csilk_mutex_unlock(&pool->mutex);
            return -1;
        }
    }
    csilk_mutex_unlock(&pool->mutex);

    g->pool = pool;
    g->prev_pool = tls_bound_pool;
    g->prev_conn = tls_bound_conn;
    tls_bound_pool = pool;
    tls_bound_conn = g->conn;
    g->active = true;
    return 0;
}

CSILK_INTERNAL void
_db_slot_leave_with_err(db_slot_guard_t* g, bool update_err, csilk_db_err_t err)
{
    if (!g || !g->active) {
        return;
    }
    if (update_err) {
        tls_last_err = err;
    }
    tls_bound_pool = g->prev_pool;
    tls_bound_conn = g->prev_conn;
    if (g->pool) {
        if (!g->reentrant) {
            csilk_mutex_lock(&g->pool->mutex);
            if (update_err) {
                g->pool->last_err = err;
            }
            _db_release_slot_locked(g->pool, g->slot);
            csilk_cond_signal(&g->pool->pool_cond);
            csilk_mutex_unlock(&g->pool->mutex);
        } else if (update_err) {
            csilk_mutex_lock(&g->pool->mutex);
            g->pool->last_err = err;
            csilk_mutex_unlock(&g->pool->mutex);
        }
    }
    g->active = false;
}

/** @brief Explicitly acquire the pool's connection with holder tracking.
 *
 * Atomically (under pool->mutex) records the calling thread as the holder of
 * pool->connection.  Must be paired with csilk_db_pool_put() to release.
 * The pair forms an RAII-style contract: every successful acquire() must be
 * followed by exactly one put(), even on the SQL-failure path.
 *
 * @param pool     Connection pool.  Must not be NULL.
 * @param conn     [out] Receives the raw driver-level connection pointer.
 *                 Valid until the matching csilk_db_pool_put() call.
 * @return 0 on success, -1 if pool is NULL or the connection is not open.
 *
 * @note Intended for downstream code that needs to drive the driver API
 *       (sqlite3_exec / PQexec / etc.) directly.  For pure high-level use,
 *       csilk_db_with_conn() is preferred because it hides the raw pointer
 *       and the acquire/put pairing.
 */
int
csilk_db_pool_acquire(csilk_db_pool_t* pool, void** conn)
{
    if (!pool || !conn) {
        CSILK_LOG_E("csilk_db_pool_acquire: invalid pool or conn out-param");
        return -1;
    }

    csilk_mutex_lock(&pool->mutex);

    int n = pool->max_conns > 0 ? pool->max_conns : 1;

    /* For multi-connection pools, scan for a free connection. */
    if (n > 1) {
        csilk_thread_t me = csilk_thread_self();
        for (int i = 0; i < n; i++) {
            if (!pool->connections[i]) {
                continue;
            }
            /* Same thread re-acquiring — idempotent. */
            if (pool->conn_holder_flags[i] && pool->conn_holders[i] == me) {
                *conn = pool->connections[i];
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
            /* Free slot — claim it. */
            if (!pool->conn_holder_flags[i]) {
                pool->conn_holder_flags[i] = true;
                pool->conn_holders[i] = me;
                *conn = pool->connections[i];
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
        }
        /* All connections held by other threads — pool exhausted. */
        CSILK_LOG_W("csilk_db_pool_acquire: pool '%s' exhausted (%d/%d connections in use)",
                    pool->driver ? pool->driver->name : "(null)",
                    n,
                    n);
        csilk_mutex_unlock(&pool->mutex);
        return -1;
    }

    /* Single-connection pool — existing behavior. */
    if (!pool->connection) {
        csilk_mutex_unlock(&pool->mutex);
        CSILK_LOG_E("csilk_db_pool_acquire: pool '%s' has no open connection",
                    pool->driver ? pool->driver->name : "(null)");
        return -1;
    }
    if (pool->conn_holder_set) {
        csilk_thread_t me = csilk_thread_self();
        if (me != pool->conn_holder) {
            CSILK_LOG_W("csilk_db_pool_acquire: pool '%s' already held by another "
                        "thread; refusing concurrent acquire",
                        pool->driver ? pool->driver->name : "(null)");
            csilk_mutex_unlock(&pool->mutex);
            return -1;
        }
        *conn = pool->connection;
        csilk_mutex_unlock(&pool->mutex);
        return 0;
    }
    pool->conn_holder = csilk_thread_self();
    pool->conn_holder_set = true;
    *conn = pool->connection;
    csilk_mutex_unlock(&pool->mutex);
    return 0;
}

/** @brief Acquire a pool connection with a bounded wait (csilk#10).
 *
 * Blocks up to @p timeout_ms waiting for a free slot.  Uses pool->pool_cond
 * which is signalled by csilk_db_pool_put() and csilk_db_pool_free().
 * On timeout returns -1 so the caller can fail-fast without stalling the
 * worker event loop. */
int
csilk_db_pool_acquire_timeout(csilk_db_pool_t* pool, void** conn, uint64_t timeout_ms)
{
    if (!pool || !conn) {
        CSILK_LOG_E("csilk_db_pool_acquire_timeout: invalid pool or conn out-param");
        return -1;
    }

    csilk_mutex_lock(&pool->mutex);

    /* Try to claim a slot immediately. */
    int n = pool->max_conns > 0 ? pool->max_conns : 1;

    if (n > 1) {
        csilk_thread_t me = csilk_thread_self();
        for (int i = 0; i < n; i++) {
            if (!pool->connections[i]) {
                continue;
            }
            if (pool->conn_holder_flags[i] && pool->conn_holders[i] == me) {
                *conn = pool->connections[i];
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
            if (!pool->conn_holder_flags[i]) {
                pool->conn_holder_flags[i] = true;
                pool->conn_holders[i] = me;
                *conn = pool->connections[i];
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
        }
    } else {
        if (!pool->connection) {
            csilk_mutex_unlock(&pool->mutex);
            CSILK_LOG_E("csilk_db_pool_acquire_timeout: pool '%s' has no open connection",
                        pool->driver ? pool->driver->name : "(null)");
            return -1;
        }
        if (pool->conn_holder_set) {
            csilk_thread_t me = csilk_thread_self();
            if (me != pool->conn_holder) {
                /* Held by another thread — fall through to timed wait. */
            } else {
                *conn = pool->connection;
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
        } else {
            pool->conn_holder = csilk_thread_self();
            pool->conn_holder_set = true;
            *conn = pool->connection;
            csilk_mutex_unlock(&pool->mutex);
            return 0;
        }
    }

    /* Pool exhausted — wait up to timeout_ms for a slot to free. */
    if (timeout_ms == 0) {
        CSILK_LOG_W("csilk_db_pool_acquire_timeout: pool '%s' exhausted (%d/%d in use)",
                    pool->driver ? pool->driver->name : "(null)",
                    n,
                    n);
        csilk_mutex_unlock(&pool->mutex);
        return -1;
    }

    uint64_t deadline_ns = csilk_io_hrtime() + timeout_ms * 1000000ULL;
    while (1) {
        /*Compute remaining time. */
        uint64_t now_ns = csilk_io_hrtime();
        if (now_ns >= deadline_ns) {
            if (_db_pool_has_free_slot_locked(pool)) {
                csilk_cond_signal(&pool->pool_cond);
            }
            CSILK_LOG_W("csilk_db_pool_acquire_timeout: pool '%s' exhausted after %llu ms wait",
                        pool->driver ? pool->driver->name : "(null)",
                        (unsigned long long)timeout_ms);
            csilk_mutex_unlock(&pool->mutex);
            return -1;
        }
        uint64_t remaining_ns = deadline_ns - now_ns;
        int      rc = csilk_cond_timedwait(&pool->pool_cond, &pool->mutex, remaining_ns);
        if (rc != 0) {
            /* Timeout (or spurious wake with no time left). */
            if (_db_pool_has_free_slot_locked(pool)) {
                csilk_cond_signal(&pool->pool_cond);
            }
            csilk_mutex_unlock(&pool->mutex);
            return -1;
        }

        if (pool->pool_closing) {
            csilk_mutex_unlock(&pool->mutex);
            return -1;
        }

        /* Re-check slot availability. */
        csilk_thread_t me = csilk_thread_self();
        if (n > 1) {
            for (int i = 0; i < n; i++) {
                if (!pool->connections[i]) {
                    continue;
                }
                if (pool->conn_holder_flags[i] && pool->conn_holders[i] == me) {
                    *conn = pool->connections[i];
                    csilk_mutex_unlock(&pool->mutex);
                    return 0;
                }
                if (!pool->conn_holder_flags[i]) {
                    pool->conn_holder_flags[i] = true;
                    pool->conn_holders[i] = me;
                    *conn = pool->connections[i];
                    csilk_mutex_unlock(&pool->mutex);
                    return 0;
                }
            }
        } else {
            if (!pool->connection) {
                continue; /* no connection at all — keep waiting */
            }
            if (pool->conn_holder_set) {
                if (me == pool->conn_holder) {
                    *conn = pool->connection;
                    csilk_mutex_unlock(&pool->mutex);
                    return 0;
                }
                /* Held by another thread — keep waiting. */
            } else {
                pool->conn_holder = me;
                pool->conn_holder_set = true;
                *conn = pool->connection;
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
        }
        /* Slot still not available — loop back to timedwait. */
    }
}

/** @brief Release a previously-acquired connection back to the pool.
 *
 * Performs a holder check under pool->mutex: only the thread that called
 * csilk_db_pool_acquire() (or the one currently recorded in conn_holder)
 * may release the connection.  A release by any other thread is refused
 * with -1 and a CSILK_LOG_W, to prevent the "release someone else's conn"
 * bug that allowed two threads to share a freed connection (csilk#1).
 *
 * The release itself is a single atomic write to pool->conn_holder_set
 * (while holding the mutex), so it cannot race with a concurrent
 * csilk_db_pool_acquire() or with the high-level csilk_db_query_* /
 * csilk_db_exec_* paths which take pool->mutex for their whole duration.
 *
 * @param pool     Connection pool.  Must not be NULL.
 * @param conn     The pointer returned by the matching csilk_db_pool_acquire().
 *                 Must equal pool->connection; a mismatch returns -1.
 * @return 0 on success, -1 on any validation failure.
 */
int
csilk_db_pool_put(csilk_db_pool_t* pool, void* conn)
{
    if (!pool || !conn) {
        CSILK_LOG_E("csilk_db_pool_put: invalid pool or conn");
        return -1;
    }

    csilk_mutex_lock(&pool->mutex);
    int n = pool->max_conns > 0 ? pool->max_conns : 1;

    /* Multi-connection pool: find which slot this conn belongs to. */
    if (n > 1) {
        for (int i = 0; i < n; i++) {
            if (pool->connections[i] == conn) {
                csilk_thread_t me = csilk_thread_self();
                if (pool->conn_holder_flags[i] && pool->conn_holders[i] != me) {
                    CSILK_LOG_W("csilk_db_pool_put: called from thread that does not hold "
                                "conn slot %d (acquired by another thread); refusing "
                                "cross-thread release (driver '%s')",
                                i,
                                pool->driver ? pool->driver->name : "(null)");
                    csilk_mutex_unlock(&pool->mutex);
                    return -1;
                }
                pool->conn_holder_flags[i] = false;
                csilk_cond_broadcast(&pool->pool_cond); /* wake any timed acquire waiters */
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
        }
        CSILK_LOG_W("csilk_db_pool_put: conn %p not found in pool (driver '%s'); "
                    "refusing to release",
                    conn,
                    pool->driver ? pool->driver->name : "(null)");
        csilk_mutex_unlock(&pool->mutex);
        return -1;
    }

    /* Single-connection pool — existing behavior. */
    if (pool->connection != conn) {
        CSILK_LOG_W("csilk_db_pool_put: conn %p does not match pool->connection %p "
                    "(driver '%s'); refusing to release",
                    conn,
                    pool->connection,
                    pool->driver ? pool->driver->name : "(null)");
        csilk_mutex_unlock(&pool->mutex);
        return -1;
    }
    if (pool->conn_holder_set) {
        csilk_thread_t me = csilk_thread_self();
        if (me != pool->conn_holder) {
            CSILK_LOG_W("csilk_db_pool_put: called from thread that does not hold "
                        "the connection (acquired by another thread); refusing "
                        "cross-thread release (driver '%s')",
                        pool->driver ? pool->driver->name : "(null)");
            csilk_mutex_unlock(&pool->mutex);
            return -1;
        }
    }
    pool->conn_holder_set = false;
    csilk_cond_broadcast(&pool->pool_cond); /* wake any timed acquire waiters */
    csilk_mutex_unlock(&pool->mutex);
    return 0;
}

int
csilk_db_pool_acquire_async(csilk_db_pool_t* pool, void** conn, int* lease_id)
{
    if (!pool || !conn || !lease_id) {
        return -1;
    }
    *conn = NULL;
    *lease_id = 0;

    csilk_mutex_lock(&pool->mutex);
    int n = pool->max_conns > 0 ? pool->max_conns : 1;

    for (int i = 0; i < n; i++) {
        if (!pool->connections[i]) {
            continue;
        }
        if (!pool->conn_holder_flags[i] && pool->conn_async_lease[i] == 0) {
            uint32_t lid = ++pool->next_async_lease_id;
            if (lid == 0) {
                lid = ++pool->next_async_lease_id;
            }
            pool->conn_async_lease[i] = lid;
            pool->conn_holder_flags[i] = true;
            *conn = pool->connections[i];
            *lease_id = (int)lid;
            csilk_mutex_unlock(&pool->mutex);
            return 0;
        }
    }

    csilk_mutex_unlock(&pool->mutex);
    return -1;
}

void
csilk_db_pool_put_async(csilk_db_pool_t* pool, void* conn, int lease_id, bool is_healthy)
{
    if (!pool || !conn || lease_id <= 0) {
        return;
    }

    csilk_mutex_lock(&pool->mutex);
    int n = pool->max_conns > 0 ? pool->max_conns : 1;

    for (int i = 0; i < n; i++) {
        if (pool->connections[i] == conn && pool->conn_async_lease[i] == (uint32_t)lease_id) {
            if (!is_healthy) {
                if (pool->driver && pool->driver->disconnect) {
                    pool->connection = pool->connections[i];
                    pool->driver->disconnect(pool);
                }
                pool->connections[i] = NULL;
                CSILK_LOG_W("csilk_db_pool_put_async: evicted poisoned connection in slot %d", i);
            }
            /* If healthy, pop the next waiter from FIFO queue */
            if (is_healthy && pool->connections[i] && pool->async_wait_head) {
                csilk_db_async_waiter_t* waiter = pool->async_wait_head;
                pool->async_wait_head = waiter->next;
                if (!pool->async_wait_head) {
                    pool->async_wait_tail = NULL;
                }
                uint32_t lid = ++pool->next_async_lease_id;
                if (lid == 0) {
                    lid = ++pool->next_async_lease_id;
                }
                pool->conn_async_lease[i] = lid;
                csilk_mutex_unlock(&pool->mutex);
                waiter->resume_fn(waiter->arg, pool->connections[i], (int)lid);
                free(waiter);
                return;
            }
            pool->conn_async_lease[i] = 0;
            pool->conn_holder_flags[i] = false;
            csilk_cond_broadcast(&pool->pool_cond);
            csilk_mutex_unlock(&pool->mutex);
            return;
        }
    }

    csilk_mutex_unlock(&pool->mutex);
}

int
_csilk_db_pool_queue_waiter(csilk_db_pool_t* pool, csilk_db_async_resume_fn fn, void* arg)
{
    if (!pool || !fn) {
        return -1;
    }
    csilk_db_async_waiter_t* w = malloc(sizeof(csilk_db_async_waiter_t));
    if (!w) {
        return -1;
    }
    w->resume_fn = fn;
    w->arg = arg;
    w->next = NULL;

    csilk_mutex_lock(&pool->mutex);
    if (pool->async_wait_tail) {
        pool->async_wait_tail->next = w;
        pool->async_wait_tail = w;
    } else {
        pool->async_wait_head = w;
        pool->async_wait_tail = w;
    }
    csilk_mutex_unlock(&pool->mutex);
    return 0;
}

/** @brief Callback signature for csilk_db_with_conn().
 *
 * @param conn     The raw driver-level connection handle.
 * @param user_ctx Caller-supplied context forwarded verbatim.
 * @return 0 on success, or any driver-specific error code (e.g. -1) on
 *         failure.  The return value is propagated to the caller.
 */
typedef int (*csilk_db_with_conn_fn)(void* conn, void* user_ctx);

/** @brief Run a callback under the pool mutex with holder tracking.
 *
 * This is the recommended safe access pattern for cross-thread database use.
 * The callback runs while pool->mutex is held and conn_holder is set to the
 * calling thread, so:
 *
 *   - No other thread can concurrently drive the same connection.
 *   - The caller never sees a raw pointer; the connection is returned to the
 *     pool automatically on callback exit (success or failure).
 *   - No "forgot to put on the failure path" bug is possible.
 *
 * @param pool     Connection pool.  Must not be NULL.
 * @param fn       Callback to invoke.  Receives the raw connection pointer
 *                 and user_ctx.
 * @param user_ctx Opaque user data forwarded to fn.
 * @return The return value of fn, or -1 on invalid arguments / no connection.
 *
 * @example
 * @code
 * int my_query(void* conn, void* ctx) {
 *     sqlite_conn_t* s = (sqlite_conn_t*)conn;
 *     // drive sqlite3_exec(s->db, "SELECT ...") directly
 *     return 0;
 * }
 * csilk_db_with_conn(pool, my_query, my_ctx);
 * @endcode
 */
int
csilk_db_with_conn(csilk_db_pool_t* pool, csilk_db_with_conn_fn fn, void* user_ctx)
{
    if (!pool || !fn) {
        CSILK_LOG_E("csilk_db_with_conn: invalid pool or fn");
        return -1;
    }

    csilk_thread_t me = csilk_thread_self();
    int            slot = -1;
    void*          conn = NULL;
    bool           reentrant = false;

    csilk_mutex_lock(&pool->mutex);
    if (pool->pool_closing || !_db_pool_has_any_conn_locked(pool)) {
        csilk_mutex_unlock(&pool->mutex);
        CSILK_LOG_E("csilk_db_with_conn: pool '%s' has no open connection",
                    pool->driver ? pool->driver->name : "(null)");
        return -1;
    }
    while (!_db_claim_slot_locked(pool, me, false, &slot, &conn, &reentrant)) {
        csilk_cond_wait(&pool->pool_cond, &pool->mutex);
        if (pool->pool_closing || !_db_pool_has_any_conn_locked(pool)) {
            csilk_mutex_unlock(&pool->mutex);
            return -1;
        }
    }
    /* Release pool->mutex immediately after acquiring a connection slot so
     * slow callbacks do not block other pool operations or idle slots. */
    csilk_mutex_unlock(&pool->mutex);

    csilk_db_pool_t* prev_pool = tls_bound_pool;
    void*            prev_conn = tls_bound_conn;
    tls_bound_pool = pool;
    tls_bound_conn = conn;

    int rc = fn(conn, user_ctx);

    tls_bound_pool = prev_pool;
    tls_bound_conn = prev_conn;

    if (!reentrant) {
        csilk_mutex_lock(&pool->mutex);
        _db_release_slot_locked(pool, slot);
        csilk_cond_signal(&pool->pool_cond);
        csilk_mutex_unlock(&pool->mutex);
    }
    return rc;
}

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

/** @brief Execute a SQL query and return the result as a csilk_json array. */
