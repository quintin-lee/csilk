/**
 * @file db_pool.c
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
            if (pool->connections[i] && !pool->conn_holder_flags[i] &&
                pool->conn_async_lease[i] == 0) {
                return true;
            }
        }
        return false;
    }
    return (pool->connection != NULL && !pool->conn_holder_set && pool->conn_async_lease[0] == 0);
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
            if (!pool->conn_holder_flags[i] && pool->conn_async_lease[i] == 0) {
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
    /* Slot 0 may be leased to an asynchronous (non-blocking) operation;
     * the sync holder fields do not track that, so check both. */
    if (pool->conn_async_lease[0] != 0) {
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
            /* Free slot — claim it (never steal an asynchronously-leased slot). */
            if (!pool->conn_holder_flags[i] && pool->conn_async_lease[i] == 0) {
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
    if (pool->conn_async_lease[0] != 0) {
        CSILK_LOG_W("csilk_db_pool_acquire: pool '%s' connection is leased to an "
                    "asynchronous operation; refusing concurrent acquire",
                    pool->driver ? pool->driver->name : "(null)");
        csilk_mutex_unlock(&pool->mutex);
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
            if (!pool->conn_holder_flags[i] && pool->conn_async_lease[i] == 0) {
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
        if (pool->conn_async_lease[0] == 0) {
            if (!pool->conn_holder_set) {
                pool->conn_holder = csilk_thread_self();
                pool->conn_holder_set = true;
                *conn = pool->connection;
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
            if (pool->conn_holder == csilk_thread_self()) {
                *conn = pool->connection;
                csilk_mutex_unlock(&pool->mutex);
                return 0;
            }
        }
        /* Held by another thread or leased asynchronously — timed wait. */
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
                if (!pool->conn_holder_flags[i] && pool->conn_async_lease[i] == 0) {
                    pool->conn_holder_flags[i] = true;
                    pool->conn_holders[i] = me;
                    *conn = pool->connections[i];
                    csilk_mutex_unlock(&pool->mutex);
                    return 0;
                }
            }
        } else {
            if (!pool->connection) {
                /* Single-connection pool lost its only connection. */
                csilk_mutex_unlock(&pool->mutex);
                return -1;
            }
            if (pool->conn_async_lease[0] != 0) {
                /* Leased to an asynchronous operation — keep waiting. */
            } else if (pool->conn_holder_set) {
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
    if (pool->conn_async_lease[0] != 0) {
        CSILK_LOG_W("csilk_db_pool_put: connection is leased to an asynchronous "
                    "operation (driver '%s'); refusing sync release",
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
        /* Single-connection pools track sync ownership in conn_holder_set,
         * which the per-slot flags do not mirror. */
        bool sync_busy = (n == 1 && pool->conn_holder_set);
        if (!sync_busy && !pool->conn_holder_flags[i] && pool->conn_async_lease[i] == 0) {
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
                /* Close exactly this slot's connection: bind it in TLS so the
                 * driver's disconnect() (which reads csilk_db_pool_get_connection)
                 * cannot target a different slot on this thread. */
                void* doomed = pool->connections[i];
                pool->connections[i] = NULL;
                if (pool->driver && pool->driver->disconnect) {
                    csilk_db_pool_t* prev_pool = tls_bound_pool;
                    void*            prev_conn = tls_bound_conn;
                    tls_bound_pool = pool;
                    tls_bound_conn = doomed;
                    pool->connection = doomed;
                    pool->driver->disconnect(pool);
                    pool->connection = NULL;
                    tls_bound_pool = prev_pool;
                    tls_bound_conn = prev_conn;
                }
                /* Refresh the backward-compat alias to a still-live slot. */
                for (int j = 0; j < n; j++) {
                    if (pool->connections[j]) {
                        pool->connection = pool->connections[j];
                        break;
                    }
                }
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
