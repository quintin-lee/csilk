#ifndef CSILK_DB_INTERNAL_H
#define CSILK_DB_INTERNAL_H

/**
 * @file db_internal.h
 * @brief Internal definitions for the unified database layer.
 *
 * Declares the private connection-pool struct shared between the core DB
 * registry (db.c) and the individual driver implementations (sqlite.c,
 * mysql.c, postgres.c, redis.c, mongodb.c).
 *
 * @copyright MIT License
 */

#include <csilk/core/sys_io.h>
#include "csilk/core/sync.h"

#include <stdbool.h>
#include <stdatomic.h>

#include "csilk/drivers/db.h"

/** @brief Maximum connections per pool (csilk#6). */
#define CSILK_DB_POOL_MAX_CONNS 32

typedef struct csilk_db_async_waiter_s csilk_db_async_waiter_t;
typedef void (*csilk_db_async_resume_fn)(void* arg, void* raw_conn, int lease_id);

struct csilk_db_async_waiter_s {
    csilk_db_async_resume_fn resume_fn;
    void*                    arg;
    csilk_db_async_waiter_t* next;
};

struct csilk_db_pool_s {
    csilk_db_driver_t* driver;
    void*              connections[CSILK_DB_POOL_MAX_CONNS]; /**< Connection array (csilk#6). */
    int                max_conns;    /**< Number of connections in this pool. */
    void*              connection;   /**< = connections[0], backward compat. */
    csilk_mutex_t      mutex;
    csilk_cond_t       pool_cond;    /**< Signalled when a connection slot is released. */
    int                pool_closing; /**< Set by csilk_db_pool_free to wake all waiters. */
    /*
     * Per-connection holder tracking (csilk#6).
     * conn_holder[i] / conn_holder_set[i] track which thread owns connections[i].
     * For single-connection pools (max_conns == 1), conn_holder and conn_holder_set
     * remain as the primary fields (backward compat with all existing code).
     * For multi-connection pools, the arrays are used by acquire/put to track
     * per-connection ownership.
     */
    csilk_thread_t conn_holder;     /**< Holder of connections[0] (primary). */
    bool           conn_holder_set; /**< True when connections[0] is held. */
    csilk_thread_t conn_holders[CSILK_DB_POOL_MAX_CONNS]; /**< Per-conn holder (multi-conn mode). */
    bool           conn_holder_flags[CSILK_DB_POOL_MAX_CONNS]; /**< Per-conn held flag. */
    uint32_t       conn_async_lease
        [CSILK_DB_POOL_MAX_CONNS]; /**< Per-conn async lease ID (0 = sync / idle). */
    uint32_t                        next_async_lease_id; /**< Monotonic async lease ID counter. */
    struct csilk_db_async_waiter_s* async_wait_head; /**< FIFO wait queue head for async queries */
    struct csilk_db_async_waiter_s* async_wait_tail; /**< FIFO wait queue tail for async queries */
    /*
     * Most recent error category (csilk#8).  Set by the core layer when a
     * high-level call (csilk_db_exec / csilk_db_query_json / ...) fails,
     * using either the driver's last_error callback (when present) or the
     * generic fallback.  Read by csilk_db_last_error().
     */
    csilk_db_err_t last_err;
    /*
     * Optional on-open hook (csilk#4).  If non-NULL, invoked by the
     * driver's connect() callback right after the connection is established,
     * letting the downstream apply dialect optimisations (PRAGMA / SET) at
     * connect time rather than in a separate db_init step.
     */
    void (*on_open_cb)(csilk_db_pool_t* pool, void* ctx);
    void* on_open_ctx;
    bool  is_nonblocking;
};

struct csilk_stmt_s {
    csilk_db_pool_t* pool;
    void*            handle;
};

/**
 * @brief Rewrite standard ? SQL placeholders to PostgreSQL $1, $2, ... format.
 * Skips ? characters contained within single-quoted string literals.
 * @param sql Input SQL query string.
 * @param out_param_count Receives count of placeholders rewritten.
 * @return Heap-allocated rewritten SQL string (caller frees), or NULL on OOM.
 */
CSILK_INTERNAL char* _csilk_sql_rewrite_placeholders(const char* sql, int* out_param_count);

/**
 * @brief Interpolate SQL ? placeholders with client-side escaped parameters for MySQL.
 * @param mysql Raw MYSQL* handle (optional, if NULL a fallback escape is used).
 * @param sql Input SQL query string.
 * @param params Null-terminated array of string parameters.
 * @return Heap-allocated interpolated SQL string (caller frees), or NULL on OOM.
 */
CSILK_INTERNAL char*
_csilk_mysql_interpolate_params(void* mysql, const char* sql, const char** params);

CSILK_INTERNAL int
_csilk_db_pool_queue_waiter(csilk_db_pool_t* pool, csilk_db_async_resume_fn fn, void* arg);

/** @brief RAII slot guard shared by db_pool.c / db_query.c / db_stmt.c. */
typedef struct {
    csilk_db_pool_t* pool;
    csilk_db_pool_t* prev_pool;
    void*            prev_conn;
    void*            conn;
    int              slot;
    bool             reentrant;
    bool             active;
} db_slot_guard_t;

/* Shared internals defined in db_pool.c. */
CSILK_INTERNAL int _db_slot_enter(csilk_db_pool_t* pool, db_slot_guard_t* g, bool pin_slot0);
CSILK_INTERNAL void
_db_slot_leave_with_err(db_slot_guard_t* g, bool update_err, csilk_db_err_t err);
CSILK_INTERNAL csilk_json_t*
_db_query_json_locked(csilk_db_pool_t* pool, const char* sql, const char* const* json_columns);
CSILK_INTERNAL csilk_db_err_t _csilk_db_classify_error(csilk_db_pool_t* pool, bool had_connection);
CSILK_INTERNAL void           _csilk_db_record_error(csilk_db_pool_t* pool, bool had_connection);

csilk_io_loop_t* _csilk_worker_get_current_loop(void);

/* Shared state defined in db.c and used by the split db_pool.c / db_query.c
 * translation units. Non-csilk_ symbols are hidden by cmake/libcsilk.map. */
extern CSILK_INTERNAL atomic_uint_fast64_t           db_queries_total;
extern CSILK_INTERNAL atomic_uint_fast64_t           db_execs_total;
extern CSILK_INTERNAL atomic_uint_fast64_t           db_errors_total;
extern CSILK_INTERNAL atomic_uint_fast64_t           db_duration_us_total;
extern CSILK_INTERNAL _Thread_local csilk_db_pool_t* tls_bound_pool;
extern CSILK_INTERNAL _Thread_local void*            tls_bound_conn;
extern CSILK_INTERNAL _Thread_local csilk_db_err_t   tls_last_err;

#endif
