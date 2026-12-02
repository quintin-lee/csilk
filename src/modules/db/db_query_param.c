/**
 * @file db_query_param.c
 * @brief Parameterized database query/exec and opt-in JSON column decoding.
 * @copyright MIT License
 */

#include "csilk/drivers/db.h"
#include "db_internal.h"
#include "csilk/csilk.h"
#include "csilk/core/log.h"
#include "csilk/core/sync.h"
#include "csilk/core/trace_hooks.h"
#include "internal/json_ops.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <csilk/core/sys_io.h>

#include "csilk/core/json/json.h"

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
