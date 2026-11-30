/**
 * @file db.c
 * @brief Unified database interface implementation.
 *
 * ## Architecture
 * The DB layer uses a pluggable driver registry pattern:
 *
 *   csilk_db_driver_t (abstract interface)
 *     ├── connect(pool, dsn) → establishes connection
 *     ├── query(pool, sql, result) → returns tabular results
 *     ├── exec(pool, sql) → executes non-query statements
 *     ├── free_result(result) → releases query results
 *     └── disconnect(pool) → tears down connection
 *
 * Drivers self-register at startup (e.g., csilk_db_sqlite_init() calls
 * csilk_db_register_driver()). The registry is a simple fixed-size array
 * protected by a mutex.
 *
 * ## Pool lifecycle
 * csilk_db_pool_new() → driver->connect() → [query/exec] → pool_free() →
 * driver->disconnect()
 *
 * The pool itself is a thin wrapper: it holds a driver pointer, a mutex
 * (for serializing access to the single connection), and driver-specific
 * state in an opaque `handle` field.
 *
 * ## JSON result conversion
 * csilk_db_query_json() and friends convert the driver's tabular result
 * (csilk_db_result_t) into a csilk_json array of objects — one object per row,
 * with column names as keys. This is the format expected by the HTTP layer
 * for JSON API responses.
 *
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

/* --- Global DB Metrics --- */
CSILK_INTERNAL atomic_uint_fast64_t db_queries_total = 0;
CSILK_INTERNAL atomic_uint_fast64_t db_execs_total = 0;
CSILK_INTERNAL atomic_uint_fast64_t db_errors_total = 0;
CSILK_INTERNAL atomic_uint_fast64_t db_duration_us_total = 0;

/* --- Thread-local active connection & error binding for unlocked execution --- */
CSILK_INTERNAL _Thread_local csilk_db_pool_t* tls_bound_pool = NULL;
CSILK_INTERNAL _Thread_local void*            tls_bound_conn = NULL;
CSILK_INTERNAL _Thread_local csilk_db_err_t   tls_last_err = CSILK_DB_OK;

/* --- Driver Registry --- */
static csilk_db_driver_t* drivers[16];
static int                driver_count = 0;
static csilk_mutex_t      registry_mutex;
static int                registry_initialized = 0;

char*
_csilk_sql_rewrite_placeholders(const char* sql, int* out_param_count)
{
    if (!sql || !out_param_count) {
        return NULL;
    }

    /* First pass: count unquoted ? occurrences to size the output buffer. */
    int  param_count = 0;
    bool in_quote = false;
    for (const char* p = sql; *p; p++) {
        if (*p == '\'') {
            if (in_quote && *(p + 1) == '\'') {
                p++;
            } else {
                in_quote = !in_quote;
            }
        } else if (*p == '?' && !in_quote) {
            param_count++;
        }
    }

    size_t src_len = strlen(sql);
    size_t extra = (size_t)param_count * 12;
    char*  out = malloc(src_len + extra + 1);
    if (!out) {
        return NULL;
    }

    char* dst = out;
    int   idx = 1;
    in_quote = false;
    for (const char* p = sql; *p; p++) {
        if (*p == '\'') {
            *dst++ = *p;
            if (in_quote && *(p + 1) == '\'') {
                *dst++ = *(++p);
            } else {
                in_quote = !in_quote;
            }
        } else if (*p == '?' && !in_quote) {
            dst += sprintf(dst, "$%d", idx++);
        } else {
            *dst++ = *p;
        }
    }
    *dst = '\0';

    *out_param_count = param_count;
    return out;
}

#ifndef HAS_MYSQL
char*
_csilk_mysql_interpolate_params(void* mysql_ptr, const char* sql, const char** params)
{
    (void)mysql_ptr;
    (void)sql;
    (void)params;
    return NULL;
}
#endif

/** @brief Read aggregated database metrics atomically.
 * @param stats [out] Pointer to a csilk_db_stats_t struct to populate.
 * @note Safe to call from any thread. */
void
csilk_db_get_stats(csilk_db_stats_t* stats)
{
    if (!stats) {
        return;
    }
    stats->queries_total = atomic_load(&db_queries_total);
    stats->execs_total = atomic_load(&db_execs_total);
    stats->errors_total = atomic_load(&db_errors_total);
    stats->duration_us_total = atomic_load(&db_duration_us_total);
}

static void
db_metrics_collect(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer)
{
    (void)c;
    csilk_db_stats_t db = {0};
    csilk_db_get_stats(&db);
    if (db.queries_total + db.execs_total > 0) {
        emit(writer,
             "csilk_db_operations_total{type=\"query\"} %llu\n",
             (unsigned long long)db.queries_total);
        emit(writer,
             "csilk_db_operations_total{type=\"exec\"} %llu\n",
             (unsigned long long)db.execs_total);
        emit(writer, "csilk_db_errors_total %llu\n", (unsigned long long)db.errors_total);
    }
}

static csilk_json_t*
db_admin_stats(csilk_ctx_t* c)
{
    (void)c;
    csilk_db_stats_t db_stats = {0};
    csilk_db_get_stats(&db_stats);
    csilk_json_t* db = csilk_json_object();
    if (!db) {
        return NULL;
    }
    csilk_json_add_number(db, "queries", (double)db_stats.queries_total);
    csilk_json_add_number(db, "execs", (double)db_stats.execs_total);
    csilk_json_add_number(db, "errors", (double)db_stats.errors_total);
    csilk_json_add_number(db,
                          "avg_duration",
                          db_stats.queries_total + db_stats.execs_total > 0
                              ? (double)db_stats.duration_us_total /
                                    (db_stats.queries_total + db_stats.execs_total) / 1000.0
                              : 0);
    return db;
}

static void
db_register_observability(void)
{
    _csilk_metrics_register_collector("db", db_metrics_collect);
    _csilk_admin_register_stats("db", db_admin_stats);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void
_csilk_db_obs_ctor(void)
{
    db_register_observability();
}
#endif

/** @brief Get the raw driver-level connection handle.
 * @return The connection pointer, or NULL if pool is NULL.
 * @deprecated Use csilk_db_with_conn() for safe cross-thread access, or
 *             csilk_db_pool_acquire()/csilk_db_pool_put() for explicit
 *             acquire/release pairs.  The bare getter returns a raw pointer
 *             with no holder tracking, no lifetime constraint, and no
 *             mutex acquisition — cross-thread use of the returned pointer
 *             is undefined behaviour and was the root cause of the
 *             heap-use-after-free reported in csilk#1 (Minefolio dual-thread
 *             model driving the same SQLite/PG connection from two threads).
 *
 * @note The caller must hold the pool mutex if concurrent access is possible.
 * @note For new code, prefer csilk_db_with_conn(pool, fn, ctx) which holds
 *       pool->mutex for the duration of fn and performs holder tracking,
 *       or csilk_db_pool_acquire() + csilk_db_pool_put() for explicit
 *       RAII-style acquire/release pairs.
 */

static void
ensure_registry_init(void)
{
    if (!registry_initialized) {
        csilk_mutex_init(&registry_mutex);
        registry_initialized = 1;
    }
}

/** @brief Initialise the database subsystem.
 *
 * Registers all built-in drivers (SQLite3, MySQL, PostgreSQL, etc.).
 * Must be called once before any csilk_db_pool_new call.
 * Safe to call multiple times. */
void
csilk_db_init(void)
{
    db_register_observability();
    ensure_registry_init();
    csilk_db_sqlite_init();
#ifdef HAS_MYSQL
    csilk_db_mysql_init();
#endif
#ifdef HAS_POSTGRES
    csilk_db_postgres_init();
#endif
#ifdef HAS_MONGODB
    csilk_db_mongodb_init();
#endif
#ifdef HAS_REDIS
    csilk_db_redis_init();
#endif
}

/** @brief Register a database driver in the global registry.
 *
 * The driver's vtable (with connect/query/exec/disconnect callbacks) must
 * remain valid for the process lifetime.  Up to 16 drivers can be registered.
 *
 * @param name   Unique driver name for later lookup.
 * @param driver Heap-allocated driver vtable (not copied, only the pointer is
 *               stored). Must outlive the registry.
 * @return 0 on success, -1 if name/driver is NULL or registry is full. */
int
csilk_db_register_driver(const char* name, csilk_db_driver_t* driver)
{
    if (!name || !driver) {
        CSILK_LOG_E("Failed to register database driver: name or driver is NULL");
        return -1;
    }
    ensure_registry_init();

    csilk_mutex_lock(&registry_mutex);
    for (int i = 0; i < driver_count; i++) {
        if (strcmp(drivers[i]->name, name) == 0) {
            drivers[i] = driver;
            CSILK_LOG_I("Overwrote database driver: '%s'", name);
            csilk_mutex_unlock(&registry_mutex);
            return 0;
        }
    }
    if (driver_count >= 16) {
        CSILK_LOG_E("Failed to register database driver '%s': registry is full", name);
        csilk_mutex_unlock(&registry_mutex);
        return -1;
    }
    drivers[driver_count++] = driver;
    CSILK_LOG_I("Registered database driver: '%s'", name);
    csilk_mutex_unlock(&registry_mutex);
    return 0;
}

/** @brief Look up a registered database driver by name.
 *
 * Linear search of the driver registry (at most 16 entries, so O(1) in
 * practice).  Must call csilk_db_init() first to register built-in drivers.
 *
 * @param name Driver name (case-sensitive, e.g. "sqlite3").
 * @return Driver pointer, or NULL if not found or @p name is NULL. */
csilk_db_driver_t*
csilk_db_get_driver(const char* name)
{
    if (!name) {
        return NULL;
    }
    ensure_registry_init();

    csilk_mutex_lock(&registry_mutex);
    for (int i = 0; i < driver_count; i++) {
        if (strcmp(drivers[i]->name, name) == 0) {
            csilk_mutex_unlock(&registry_mutex);
            return drivers[i];
        }
    }
    csilk_mutex_unlock(&registry_mutex);
    return NULL;
}
