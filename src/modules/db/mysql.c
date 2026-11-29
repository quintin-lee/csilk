#ifdef HAS_MYSQL
/**
 * @file mysql.c
 * @brief MySQL database driver for the csilk pluggable DB interface.
 *
 * Implements the csilk_db_driver_t vtable using libmysqlclient.
 * Key design points:
 *   - DSN format: "host=...;port=...;user=...;password=...;dbname=..."
 *   - Uses mysql_real_connect for TCP connections (no Unix socket support yet).
 *   - Query results are fully buffered via mysql_store_result.
 *   - Transactions use raw SQL sentinel strings (BEGIN/COMMIT/ROLLBACK).
 *
 * @copyright MIT License
 */

#if __has_include(<mysql/mysql.h>)
#include <mysql/mysql.h>
#elif __has_include(<mysql.h>)
#include <mysql.h>
#endif
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/sys_io.h"
#include "csilk/csilk.h"
#include "csilk/drivers/db.h"
#include "db_internal.h"

/* MySQL 8.0+ removed `my_bool` in favour of standard C `bool`, while MariaDB
 * Connector/C still defines `my_bool` as `char`.  Infer the exact indicator
 * pointee type directly from MYSQL_BIND::is_null using C23 `typeof` so
 * mysql.c builds warning-free on both MySQL 8.0+ and MariaDB. */
typedef typeof(*((MYSQL_BIND*)0)->is_null) csilk_mysql_bool_t;

/* strndup is POSIX.1-2008 but may not be visible on musl-based systems
 * (Alpine Linux) without the correct feature test macros. We always
 * use this local wrapper instead of calling strndup directly. */
static inline char*
csilk_strndup(const char* s, size_t n)
{
    size_t len = strnlen(s, n);
    char*  copy = (char*)malloc(len + 1);
    if (copy) {
        memcpy(copy, s, len);
        copy[len] = '\0';
    }
    return copy;
}

/** @brief Per-connection data for the MySQL driver. */
typedef struct {
    MYSQL* db; /**< libmysqlclient connection handle. */
} mysql_conn_t;

/**
 * @brief Parse a semicolon-delimited DSN string into connection parameters.
 *
 * Expected format (all fields optional except as noted):
 *   "host=...;port=...;user=...;password=...;dbname=..."
 * Port defaults to 3306 if omitted.  Unknown keys are silently ignored.
 * The input string is duplicated internally for tokenisation.
 *
 * @param dsn      Raw DSN string (may be NULL).
 * @param host     [out] Heap-allocated host string (or NULL).
 * @param port     [out] Port number (defaults to 3306).
 * @param user     [out] Heap-allocated username (or NULL).
 * @param password [out] Heap-allocated password (or NULL).
 * @param dbname   [out] Heap-allocated database name (or NULL).
 */
static void
mysql_parse_dsn(
    const char* dsn, char** host, int* port, char** user, char** password, char** dbname)
{
    *host = NULL;
    *port = 3306;
    *user = NULL;
    *password = NULL;
    *dbname = NULL;
    if (!dsn) {
        return;
    }

    char* buf = strdup(dsn);
    if (!buf) {
        return;
    }

    char* saveptr = NULL;
    char* token = strtok_r(buf, ";", &saveptr);
    while (token) {
        while (*token == ' ') {
            token++;
        }
        char* eq = strchr(token, '=');
        if (!eq) {
            token = strtok_r(NULL, ";", &saveptr);
            continue;
        }
        *eq = '\0';
        const char* key = token;
        const char* val = eq + 1;

        if (strcmp(key, "host") == 0) {
            free(*host);
            *host = strdup(val);
        } else if (strcmp(key, "port") == 0) {
            char* endp = NULL;
            errno = 0;
            long parsed = strtol(val, &endp, 10);
            if (errno == 0 && endp != val && *endp == '\0' && parsed > 0 && parsed <= 65535) {
                *port = (int)parsed;
            }
        } else if (strcmp(key, "user") == 0) {
            free(*user);
            *user = strdup(val);
        } else if (strcmp(key, "password") == 0) {
            free(*password);
            *password = strdup(val);
        } else if (strcmp(key, "dbname") == 0) {
            free(*dbname);
            *dbname = strdup(val);
        }

        token = strtok_r(NULL, ";", &saveptr);
    }
    free(buf);
}

/**
 * @brief Open a MySQL connection using the given DSN.
 *
 * Allocates a connection struct, initialises the MYSQL handle, parses the DSN,
 * and calls mysql_real_connect.  On failure the connection and struct are
 * cleaned up before returning -1.
 */
static int
mysql_drv_connect(csilk_db_pool_t* pool, const char* dsn)
{
    if (!pool || !dsn) {
        return -1;
    }

    mysql_conn_t* conn = calloc(1, sizeof(mysql_conn_t));
    if (!conn) {
        return -1;
    }

    conn->db = mysql_init(NULL);
    if (!conn->db) {
        CSILK_LOG_E("csilk_db_mysql: mysql_init failed");
        free(conn);
        return -1;
    }

    char *host = NULL, *user = NULL, *password = NULL, *dbname = NULL;
    int   port = 3306;
    mysql_parse_dsn(dsn, &host, &port, &user, &password, &dbname);

    /* TCP connection; no client flags set */
    MYSQL* ret = mysql_real_connect(conn->db, host, user, password, dbname, port, NULL, 0);
    free(host);
    free(user);
    free(password);
    free(dbname);

    if (!ret) {
        CSILK_LOG_E("csilk_db_mysql: connect failed: %s", mysql_error(conn->db));
        mysql_close(conn->db);
        free(conn);
        return -1;
    }

    csilk_db_pool_set_connection(pool, conn);
    return 0;
}

/**
 * @brief Close the MySQL connection and free the connection struct.
 */
static int
mysql_drv_disconnect(csilk_db_pool_t* pool)
{
    if (!pool || !csilk_db_pool_get_connection(pool)) {
        return -1;
    }

    mysql_conn_t* conn = (mysql_conn_t*)csilk_db_pool_get_connection(pool);
    if (conn->db) {
        mysql_close(conn->db);
    }
    free(conn);
    csilk_db_pool_set_connection(pool, NULL);
    return 0;
}

/**
 * @brief Free all memory associated with a query result set.
 *
 * Iterates over rows (freeing each value string, the values array, and the
 * row struct), then frees column names and the top-level arrays.  Counts
 * are reset to zero to prevent double-free.
 */
static void
mysql_free_csilk_result(csilk_db_result_t* result)
{
    if (!result) {
        return;
    }
    for (int i = 0; i < result->row_count; i++) {
        csilk_db_row_t* row = result->rows[i];
        if (row) {
            for (int j = 0; j < row->count; j++) {
                free(row->values[j]);
            }
            free(row->values);
            free(row);
        }
    }
    free(result->rows);
    for (int i = 0; i < result->column_count; i++) {
        free(result->column_names[i]);
    }
    free(result->column_names);
    result->rows = NULL;
    result->column_names = NULL;
    result->row_count = 0;
    result->column_count = 0;
}

/**
 * @brief Execute a SELECT query and buffer the full result set.
 *
 * Flow:
 *   1. Execute via mysql_real_query.
 *   2. Buffer the entire result with mysql_store_result (all rows in memory).
 *      If the query produces no result set (e.g. a non-SELECT), return 0
 *      with an empty result.
 *   3. Extract column names from the MYSQL_FIELD metadata.
 *   4. Iterate mysql_fetch_row, allocating a csilk_db_row_t per row.
 *      Each cell is duplicated via strndup (respecting binary-safe lengths).
 *   5. On any allocation failure, partial results are freed immediately.
 *
 * @note Uses strndup with mysql_fetch_lengths for binary-safe field copies.
 *       NULL SQL values remain NULL in the result row.
 */
static int
mysql_drv_query(csilk_db_pool_t* pool, const char* sql, csilk_db_result_t* result)
{
    if (!pool || !csilk_db_pool_get_connection(pool) || !sql || !result) {
        return -1;
    }

    mysql_conn_t* conn = (mysql_conn_t*)csilk_db_pool_get_connection(pool);
    if (!conn || !conn->db) {
        return -1;
    }

    if (mysql_real_query(conn->db, sql, strlen(sql)) != 0) {
        CSILK_LOG_E("csilk_db_mysql: query failed: %s", mysql_error(conn->db));
        return -1;
    }

    /* Buffer the entire result set client-side */
    MYSQL_RES* mysql_res = mysql_store_result(conn->db);
    if (!mysql_res) {
        return 0;
    }

    /* --- Extract column metadata --- */
    MYSQL_FIELD* fields = mysql_fetch_fields(mysql_res);
    unsigned int num_fields = mysql_num_fields(mysql_res);

    result->column_count = (int)num_fields;
    result->column_names = calloc(num_fields, sizeof(char*));
    if (!result->column_names) {
        mysql_free_result(mysql_res);
        return -1;
    }
    for (unsigned int i = 0; i < num_fields; i++) {
        result->column_names[i] = strdup(fields[i].name ? fields[i].name : "");
        if (!result->column_names[i]) {
            mysql_free_result(mysql_res);
            mysql_free_csilk_result(result);
            return -1;
        }
    }

    /* --- Iterate rows --- */
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(mysql_res))) {
        unsigned long* lengths = mysql_fetch_lengths(mysql_res);

        csilk_db_row_t* drow = calloc(1, sizeof(csilk_db_row_t));
        if (!drow) {
            mysql_free_result(mysql_res);
            mysql_free_csilk_result(result);
            return -1;
        }

        drow->count = (int)num_fields;
        drow->values = calloc(num_fields, sizeof(char*));
        if (!drow->values) {
            free(drow);
            mysql_free_result(mysql_res);
            mysql_free_csilk_result(result);
            return -1;
        }

        /* Copy each field using the binary-safe length from mysql_fetch_lengths */
        for (unsigned int i = 0; i < num_fields; i++) {
            drow->values[i] = row[i] ? csilk_strndup(row[i], lengths[i]) : NULL;
        }

        /* Append row to the result array */
        csilk_db_row_t** new_rows =
            realloc(result->rows, (result->row_count + 1) * sizeof(csilk_db_row_t*));
        if (!new_rows) {
            for (unsigned int i = 0; i < num_fields; i++) {
                free(drow->values[i]);
            }
            free(drow->values);
            free(drow);
            mysql_free_result(mysql_res);
            mysql_free_csilk_result(result);
            return -1;
        }
        result->rows = new_rows;
        result->rows[result->row_count++] = drow;
    }

    mysql_free_result(mysql_res);
    return 0;
}

/**
 * @brief Execute a SQL statement that returns no result rows.
 *
 * After execution, any result set is consumed and discarded via
 * mysql_store_result + mysql_free_result.  This handles cases where
 * the statement produces rows even though the caller expects none.
 */
static int
mysql_drv_exec(csilk_db_pool_t* pool, const char* sql)
{
    if (!pool || !csilk_db_pool_get_connection(pool) || !sql) {
        return -1;
    }

    mysql_conn_t* conn = (mysql_conn_t*)csilk_db_pool_get_connection(pool);
    if (!conn || !conn->db) {
        return -1;
    }

    if (mysql_real_query(conn->db, sql, strlen(sql)) != 0) {
        CSILK_LOG_E("csilk_db_mysql: exec failed: %s", mysql_error(conn->db));
        return -1;
    }

    /* Drain any remaining result (important for multi-statement or
   * statements that unexpectedly produce rows) */
    MYSQL_RES* res = mysql_store_result(conn->db);
    if (res) {
        mysql_free_result(res);
    }

    return 0;
}

/** @brief Begin a transaction (sends "BEGIN"). */
static int
mysql_drv_transaction_begin(csilk_db_pool_t* pool)
{
    return mysql_drv_exec(pool, "BEGIN");
}

/** @brief Commit the current transaction (sends "COMMIT"). */
static int
mysql_drv_transaction_commit(csilk_db_pool_t* pool)
{
    return mysql_drv_exec(pool, "COMMIT");
}

/** @brief Rollback the current transaction (sends "ROLLBACK"). */
static int
mysql_drv_transaction_rollback(csilk_db_pool_t* pool)
{
    return mysql_drv_exec(pool, "ROLLBACK");
}

/** @brief Check whether the connection currently has an active transaction. */
static int
mysql_drv_in_transaction(csilk_db_pool_t* pool)
{
    if (!pool || !csilk_db_pool_get_connection(pool)) {
        return 0;
    }
    mysql_conn_t* conn = (mysql_conn_t*)csilk_db_pool_get_connection(pool);
    return (conn->db && (conn->db->server_status & SERVER_STATUS_IN_TRANS)) ? 1 : 0;
}

/* -----------------------------------------------------------------------
 * Native Prepared Statements (MYSQL_STMT + MYSQL_BIND)
 * ----------------------------------------------------------------------- */

typedef struct {
    enum enum_field_types type;
    long long             i64;
    double                dbl;
    char*                 str;
    unsigned long         str_len;
    csilk_mysql_bool_t    is_null;
} mysql_param_slot_t;

typedef struct {
    MYSQL*              db;
    MYSQL_STMT*         stmt;
    unsigned int        param_count;
    MYSQL_BIND*         binds;
    mysql_param_slot_t* slots;
} mysql_stmt_wrap_t;

static void
mysql_stmt_free_param_storage(mysql_stmt_wrap_t* w)
{
    if (!w || !w->slots) {
        return;
    }
    for (unsigned int i = 0; i < w->param_count; i++) {
        free(w->slots[i].str);
        w->slots[i].str = NULL;
    }
}

static int
mysql_drv_stmt_prepare(csilk_db_pool_t* pool, const char* sql, csilk_stmt_t** out_stmt)
{
    if (!pool || !sql || !out_stmt) {
        return -1;
    }
    mysql_conn_t* conn = (mysql_conn_t*)csilk_db_pool_get_connection(pool);
    if (!conn || !conn->db) {
        return -1;
    }

    MYSQL_STMT* mstmt = mysql_stmt_init(conn->db);
    if (!mstmt) {
        return -1;
    }
    if (mysql_stmt_prepare(mstmt, sql, (unsigned long)strlen(sql)) != 0) {
        CSILK_LOG_E("csilk_db_mysql: mysql_stmt_prepare failed: %s", mysql_stmt_error(mstmt));
        mysql_stmt_close(mstmt);
        return -1;
    }

    unsigned int       param_count = mysql_stmt_param_count(mstmt);
    mysql_stmt_wrap_t* wrap = calloc(1, sizeof(mysql_stmt_wrap_t));
    if (!wrap) {
        mysql_stmt_close(mstmt);
        return -1;
    }
    wrap->db = conn->db;
    wrap->stmt = mstmt;
    wrap->param_count = param_count;
    if (param_count > 0) {
        wrap->binds = calloc(param_count, sizeof(MYSQL_BIND));
        wrap->slots = calloc(param_count, sizeof(mysql_param_slot_t));
        if (!wrap->binds || !wrap->slots) {
            free(wrap->binds);
            free(wrap->slots);
            free(wrap);
            mysql_stmt_close(mstmt);
            return -1;
        }
        for (unsigned int i = 0; i < param_count; i++) {
            wrap->slots[i].is_null = 1;
            wrap->binds[i].buffer_type = MYSQL_TYPE_NULL;
            wrap->binds[i].is_null = &wrap->slots[i].is_null;
        }
    }

    csilk_stmt_t* stmt = calloc(1, sizeof(csilk_stmt_t));
    if (!stmt) {
        free(wrap->binds);
        free(wrap->slots);
        free(wrap);
        mysql_stmt_close(mstmt);
        return -1;
    }
    stmt->pool = pool;
    stmt->handle = wrap;
    *out_stmt = stmt;
    return 0;
}

static int
mysql_drv_stmt_bind_int64(csilk_stmt_t* stmt, int index, int64_t val)
{
    if (!stmt || !stmt->handle || index < 1) {
        return -1;
    }
    mysql_stmt_wrap_t* w = (mysql_stmt_wrap_t*)stmt->handle;
    unsigned int       i = (unsigned int)(index - 1);
    if (i >= w->param_count) {
        return -1;
    }
    free(w->slots[i].str);
    w->slots[i].str = NULL;
    w->slots[i].i64 = (long long)val;
    w->slots[i].is_null = 0;
    memset(&w->binds[i], 0, sizeof(MYSQL_BIND));
    w->binds[i].buffer_type = MYSQL_TYPE_LONGLONG;
    w->binds[i].buffer = &w->slots[i].i64;
    w->binds[i].is_unsigned = 0;
    w->binds[i].is_null = &w->slots[i].is_null;
    return 0;
}

static int
mysql_drv_stmt_bind_double(csilk_stmt_t* stmt, int index, double val)
{
    if (!stmt || !stmt->handle || index < 1) {
        return -1;
    }
    mysql_stmt_wrap_t* w = (mysql_stmt_wrap_t*)stmt->handle;
    unsigned int       i = (unsigned int)(index - 1);
    if (i >= w->param_count) {
        return -1;
    }
    free(w->slots[i].str);
    w->slots[i].str = NULL;
    w->slots[i].dbl = val;
    w->slots[i].is_null = 0;
    memset(&w->binds[i], 0, sizeof(MYSQL_BIND));
    w->binds[i].buffer_type = MYSQL_TYPE_DOUBLE;
    w->binds[i].buffer = &w->slots[i].dbl;
    w->binds[i].is_null = &w->slots[i].is_null;
    return 0;
}

static int
mysql_drv_stmt_bind_text(csilk_stmt_t* stmt, int index, const char* val)
{
    if (!stmt || !stmt->handle || index < 1) {
        return -1;
    }
    mysql_stmt_wrap_t* w = (mysql_stmt_wrap_t*)stmt->handle;
    unsigned int       i = (unsigned int)(index - 1);
    if (i >= w->param_count) {
        return -1;
    }
    free(w->slots[i].str);
    w->slots[i].str = val ? strdup(val) : NULL;
    if (val && !w->slots[i].str) {
        w->slots[i].str_len = 0;
        w->slots[i].is_null = 1;
        memset(&w->binds[i], 0, sizeof(MYSQL_BIND));
        w->binds[i].buffer_type = MYSQL_TYPE_NULL;
        w->binds[i].is_null = &w->slots[i].is_null;
        return -1;
    }
    memset(&w->binds[i], 0, sizeof(MYSQL_BIND));
    if (val) {
        w->slots[i].str_len = (unsigned long)strlen(w->slots[i].str);
        w->slots[i].is_null = 0;
        w->binds[i].buffer_type = MYSQL_TYPE_STRING;
        w->binds[i].buffer = w->slots[i].str;
        w->binds[i].buffer_length = w->slots[i].str_len;
        w->binds[i].length = &w->slots[i].str_len;
    } else {
        w->slots[i].str_len = 0;
        w->slots[i].is_null = 1;
        w->binds[i].buffer_type = MYSQL_TYPE_NULL;
    }
    w->binds[i].is_null = &w->slots[i].is_null;
    return 0;
}

static int
mysql_drv_stmt_bind_null(csilk_stmt_t* stmt, int index)
{
    if (!stmt || !stmt->handle || index < 1) {
        return -1;
    }
    mysql_stmt_wrap_t* w = (mysql_stmt_wrap_t*)stmt->handle;
    unsigned int       i = (unsigned int)(index - 1);
    if (i >= w->param_count) {
        return -1;
    }
    free(w->slots[i].str);
    w->slots[i].str = NULL;
    w->slots[i].str_len = 0;
    w->slots[i].is_null = 1;
    memset(&w->binds[i], 0, sizeof(MYSQL_BIND));
    w->binds[i].buffer_type = MYSQL_TYPE_NULL;
    w->binds[i].is_null = &w->slots[i].is_null;
    return 0;
}

static int
mysql_drv_stmt_execute(csilk_stmt_t* stmt, int64_t* out_affected_rows)
{
    if (!stmt || !stmt->handle) {
        return -1;
    }
    mysql_stmt_wrap_t* w = (mysql_stmt_wrap_t*)stmt->handle;
    if (w->param_count > 0 && mysql_stmt_bind_param(w->stmt, w->binds) != 0) {
        CSILK_LOG_E("csilk_db_mysql: mysql_stmt_bind_param failed: %s", mysql_stmt_error(w->stmt));
        return -1;
    }
    if (mysql_stmt_execute(w->stmt) != 0) {
        CSILK_LOG_E("csilk_db_mysql: mysql_stmt_execute failed: %s", mysql_stmt_error(w->stmt));
        return -1;
    }
    if (out_affected_rows) {
        *out_affected_rows = (int64_t)mysql_stmt_affected_rows(w->stmt);
    }
    mysql_stmt_reset(w->stmt);
    return 0;
}

static csilk_json_t*
mysql_drv_stmt_query_json(csilk_stmt_t* stmt)
{
    if (!stmt || !stmt->handle) {
        return NULL;
    }
    mysql_stmt_wrap_t* w = (mysql_stmt_wrap_t*)stmt->handle;
    if (w->param_count > 0 && mysql_stmt_bind_param(w->stmt, w->binds) != 0) {
        CSILK_LOG_E("csilk_db_mysql: mysql_stmt_bind_param failed: %s", mysql_stmt_error(w->stmt));
        return NULL;
    }
    if (mysql_stmt_execute(w->stmt) != 0) {
        CSILK_LOG_E("csilk_db_mysql: mysql_stmt_execute failed: %s", mysql_stmt_error(w->stmt));
        return NULL;
    }

    csilk_json_t* arr = csilk_json_array();
    if (!arr) {
        mysql_stmt_reset(w->stmt);
        return NULL;
    }

    MYSQL_RES* meta = mysql_stmt_result_metadata(w->stmt);
    if (!meta) {
        mysql_stmt_reset(w->stmt);
        return arr;
    }

    unsigned int num_fields = mysql_num_fields(meta);
    MYSQL_FIELD* fields = mysql_fetch_fields(meta);
    if (num_fields == 0) {
        mysql_free_result(meta);
        mysql_stmt_reset(w->stmt);
        return arr;
    }

    MYSQL_BIND*         res_binds = calloc(num_fields, sizeof(MYSQL_BIND));
    char**              col_bufs = calloc(num_fields, sizeof(char*));
    unsigned long*      col_lens = calloc(num_fields, sizeof(unsigned long));
    csilk_mysql_bool_t* col_nulls = calloc(num_fields, sizeof(csilk_mysql_bool_t));
    csilk_mysql_bool_t* col_errs = calloc(num_fields, sizeof(csilk_mysql_bool_t));
    if (!res_binds || !col_bufs || !col_lens || !col_nulls || !col_errs) {
        free(res_binds);
        free(col_bufs);
        free(col_lens);
        free(col_nulls);
        free(col_errs);
        mysql_free_result(meta);
        csilk_json_free(arr);
        mysql_stmt_reset(w->stmt);
        return NULL;
    }

    size_t* buf_caps = calloc(num_fields, sizeof(size_t));
    if (!buf_caps) {
        free(res_binds);
        free(col_bufs);
        free(col_lens);
        free(col_nulls);
        free(col_errs);
        mysql_free_result(meta);
        csilk_json_free(arr);
        mysql_stmt_reset(w->stmt);
        return NULL;
    }

    for (unsigned int i = 0; i < num_fields; i++) {
        size_t cap = 256;
        col_bufs[i] = malloc(cap);
        if (!col_bufs[i]) {
            for (unsigned int k = 0; k < i; k++) {
                free(col_bufs[k]);
            }
            free(buf_caps);
            free(res_binds);
            free(col_bufs);
            free(col_lens);
            free(col_nulls);
            free(col_errs);
            mysql_free_result(meta);
            csilk_json_free(arr);
            mysql_stmt_reset(w->stmt);
            return NULL;
        }
        buf_caps[i] = cap;
        res_binds[i].buffer_type = MYSQL_TYPE_STRING;
        res_binds[i].buffer = col_bufs[i];
        res_binds[i].buffer_length = (unsigned long)cap;
        res_binds[i].length = &col_lens[i];
        res_binds[i].is_null = &col_nulls[i];
        res_binds[i].error = &col_errs[i];
    }

    if (mysql_stmt_bind_result(w->stmt, res_binds) != 0 || mysql_stmt_store_result(w->stmt) != 0) {
        CSILK_LOG_E("csilk_db_mysql: bind/store result failed: %s", mysql_stmt_error(w->stmt));
        for (unsigned int i = 0; i < num_fields; i++) {
            free(col_bufs[i]);
        }
        free(buf_caps);
        free(res_binds);
        free(col_bufs);
        free(col_lens);
        free(col_nulls);
        free(col_errs);
        mysql_free_result(meta);
        csilk_json_free(arr);
        mysql_stmt_reset(w->stmt);
        return NULL;
    }

    for (;;) {
        int fr = mysql_stmt_fetch(w->stmt);
        if (fr == MYSQL_NO_DATA) {
            break;
        }
        if (fr == 1) {
            CSILK_LOG_E("csilk_db_mysql: mysql_stmt_fetch failed: %s", mysql_stmt_error(w->stmt));
            break;
        }

        csilk_json_t* row = csilk_json_object();
        if (!row) {
            continue;
        }
        for (unsigned int i = 0; i < num_fields; i++) {
            const char* cname = fields[i].name ? fields[i].name : "";
            if (col_nulls[i]) {
                csilk_json_add_null(row, cname);
                continue;
            }
            size_t cap_now = buf_caps[i];
            if (fr == MYSQL_DATA_TRUNCATED && col_lens[i] >= cap_now &&
                col_lens[i] < (unsigned long)(16 * 1024 * 1024)) {
                size_t new_cap = (size_t)col_lens[i] + 1;
                char*  nb = malloc(new_cap);
                if (nb) {
                    free(col_bufs[i]);
                    col_bufs[i] = nb;
                    buf_caps[i] = new_cap;
                    cap_now = new_cap;
                    res_binds[i].buffer = nb;
                    res_binds[i].buffer_length = (unsigned long)new_cap;
                    MYSQL_BIND fetch_one = res_binds[i];
                    mysql_stmt_fetch_column(w->stmt, &fetch_one, i, 0);
                }
            }
            char*  cbuf = col_bufs[i];
            size_t flen = (size_t)col_lens[i];
            if (!cbuf || cap_now == 0) {
                continue;
            }
            if (flen >= cap_now) {
                flen = cap_now - 1;
            }
            memset(cbuf + flen, 0, 1);

            enum enum_field_types ft = fields[i].type;
            if (ft == MYSQL_TYPE_TINY || ft == MYSQL_TYPE_SHORT || ft == MYSQL_TYPE_LONG ||
                ft == MYSQL_TYPE_LONGLONG || ft == MYSQL_TYPE_INT24) {
                csilk_json_add_int(row, cname, strtoll(cbuf, NULL, 10));
            } else if (ft == MYSQL_TYPE_FLOAT || ft == MYSQL_TYPE_DOUBLE ||
                       ft == MYSQL_TYPE_DECIMAL || ft == MYSQL_TYPE_NEWDECIMAL) {
                csilk_json_add_number(row, cname, strtod(cbuf, NULL));
            } else {
                csilk_json_add_string(row, cname, cbuf);
            }
        }
        csilk_json_array_append(arr, row);
    }

    for (unsigned int i = 0; i < num_fields; i++) {
        free(col_bufs[i]);
    }
    free(buf_caps);
    free(res_binds);
    free(col_bufs);
    free(col_lens);
    free(col_nulls);
    free(col_errs);
    mysql_free_result(meta);
    mysql_stmt_free_result(w->stmt);
    mysql_stmt_reset(w->stmt);
    return arr;
}

static void
mysql_drv_stmt_close(csilk_stmt_t* stmt)
{
    if (!stmt) {
        return;
    }
    if (stmt->handle) {
        mysql_stmt_wrap_t* w = (mysql_stmt_wrap_t*)stmt->handle;
        mysql_stmt_free_param_storage(w);
        free(w->binds);
        free(w->slots);
        if (w->stmt) {
            mysql_stmt_close(w->stmt);
        }
        free(w);
        stmt->handle = NULL;
    }
    free(stmt);
}

static int
mysql_drv_last_error(csilk_db_pool_t* pool, csilk_db_err_t* out_err)
{
    if (!pool || !out_err) {
        return -1;
    }
    mysql_conn_t* conn = (mysql_conn_t*)csilk_db_pool_get_connection(pool);
    if (!conn || !conn->db) {
        *out_err = CSILK_DB_ERR_CONN;
        return 0;
    }
    unsigned int code = mysql_errno(conn->db);
    if (code == 0) {
        *out_err = CSILK_DB_OK;
    } else if (code == 1205 || code == 1213) { /* ER_LOCK_WAIT_TIMEOUT / ER_LOCK_DEADLOCK */
        *out_err = CSILK_DB_ERR_BUSY;
    } else if (code == 2002 || code == 2003 || code == 2006 || code == 2013) {
        *out_err = CSILK_DB_ERR_CONN;
    } else {
        *out_err = CSILK_DB_ERR_SQL;
    }
    return 0;
}

static int
mysql_drv_set_nonblocking(csilk_db_pool_t* pool, int enable)
{
    (void)pool;
    (void)enable;
    return 0;
}

char*
_csilk_mysql_interpolate_params(void* mysql_ptr, const char* sql, const char** params)
{
    if (!sql) {
        return NULL;
    }
    if (!params || !params[0]) {
        return strdup(sql);
    }

    MYSQL* mysql = (MYSQL*)mysql_ptr;

    /* Count unquoted ? placeholders */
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

    if (param_count == 0) {
        return strdup(sql);
    }

    /* Escape all params upfront and compute required buffer length */
    char** escaped_params = calloc((size_t)param_count, sizeof(char*));
    if (!escaped_params) {
        return NULL;
    }

    size_t total_len = strlen(sql);
    for (int i = 0; i < param_count; i++) {
        const char* val = params[i];
        if (!val) {
            escaped_params[i] = strdup("NULL");
            if (!escaped_params[i]) {
                for (int j = 0; j < i; j++) {
                    free(escaped_params[j]);
                }
                free(escaped_params);
                return NULL;
            }
            total_len += 4;
        } else {
            size_t val_len = strlen(val);
            char*  esc = malloc(val_len * 2 + 1);
            if (!esc) {
                for (int j = 0; j < i; j++) {
                    free(escaped_params[j]);
                }
                free(escaped_params);
                return NULL;
            }
            unsigned long esc_len = 0;
            if (mysql) {
                esc_len = mysql_real_escape_string(mysql, esc, val, (unsigned long)val_len);
            } else {
                unsigned long d = 0;
                for (size_t s = 0; s < val_len; s++) {
                    if (val[s] == '\'' || val[s] == '\\') {
                        esc[d++] = '\\';
                    }
                    esc[d++] = val[s];
                }
                esc[d] = '\0';
                esc_len = d;
            }
            char* quoted = malloc(esc_len + 3);
            if (!quoted) {
                free(esc);
                for (int j = 0; j < i; j++) {
                    free(escaped_params[j]);
                }
                free(escaped_params);
                return NULL;
            }
            quoted[0] = '\'';
            memcpy(quoted + 1, esc, esc_len);
            quoted[esc_len + 1] = '\'';
            quoted[esc_len + 2] = '\0';
            free(esc);

            escaped_params[i] = quoted;
            total_len += esc_len + 2;
        }
    }

    char* out = malloc(total_len + 1);
    if (!out) {
        for (int i = 0; i < param_count; i++) {
            free(escaped_params[i]);
        }
        free(escaped_params);
        return NULL;
    }

    char* dst = out;
    int   p_idx = 0;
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
            if (p_idx < param_count) {
                const char* rep = escaped_params[p_idx++];
                size_t      rlen = strlen(rep);
                memcpy(dst, rep, rlen);
                dst += rlen;
            } else {
                *dst++ = '?';
            }
        } else {
            *dst++ = *p;
        }
    }
    *dst = '\0';

    for (int i = 0; i < param_count; i++) {
        free(escaped_params[i]);
    }
    free(escaped_params);
    return out;
}

#ifdef MYSQL_WAIT_READ
static csilk_json_t*
mysql_res_to_json(MYSQL_RES* res)
{
    if (!res) {
        return csilk_json_array();
    }
    csilk_json_t* array = csilk_json_array();
    if (!array) {
        return NULL;
    }
    MYSQL_FIELD* fields = mysql_fetch_fields(res);
    unsigned int num_fields = mysql_num_fields(res);
    MYSQL_ROW    row;
    while ((row = mysql_fetch_row(res))) {
        csilk_json_t* obj = csilk_json_object();
        if (!obj) {
            csilk_json_free(array);
            return NULL;
        }
        for (unsigned int i = 0; i < num_fields; i++) {
            const char* key = fields[i].name ? fields[i].name : "col";
            const char* val = row[i];
            if (val) {
                csilk_json_add_object(obj, key, csilk_json_string_new(val));
            }
        }
        csilk_json_array_append(array, obj);
    }
    return array;
}

typedef enum {
    MYSQL_ASYNC_QUERYING = 0,
    MYSQL_ASYNC_STORING,
    MYSQL_ASYNC_CLOSING
} mysql_async_state_t;

typedef struct {
    csilk_db_pool_t*        pool;
    void*                   raw_conn;
    int                     lease_id;
    mysql_conn_t*           conn;
    char*                   interpolated_sql;
    csilk_io_loop_t*        loop;
    csilk_io_poll_t         poll;
    csilk_io_timer_t        timer;
    mysql_async_state_t     state;
    bool                    is_query;
    csilk_db_query_async_cb query_cb;
    csilk_db_exec_async_cb  exec_cb;
    void*                   user_data;
    bool                    poll_started;
    bool                    timer_started;
    int                     closing_count;
    int                     query_ret;
    MYSQL_RES*              res;
    csilk_json_t*           result_json;
    csilk_db_err_t          result_err;
    int                     result_exec_rc;
} mysql_async_op_t;

static void
on_mysql_handle_closed(csilk_io_handle_t* handle)
{
    mysql_async_op_t* op = (mysql_async_op_t*)handle->data;
    if (!op) {
        return;
    }
    op->closing_count--;
    if (op->closing_count == 0) {
        if (op->is_query) {
            if (op->query_cb) {
                op->query_cb(op->result_json, op->result_err, op->user_data);
            } else if (op->result_json) {
                csilk_json_free(op->result_json);
            }
        } else {
            if (op->exec_cb) {
                op->exec_cb(op->result_exec_rc, op->user_data);
            }
        }
        if (op->interpolated_sql) {
            free(op->interpolated_sql);
        }
        free(op);
    }
}

static void
mysql_async_finish(
    mysql_async_op_t* op, csilk_json_t* json, csilk_db_err_t err, int exec_rc, bool is_healthy)
{
    if (!op || op->state == MYSQL_ASYNC_CLOSING) {
        return;
    }
    op->state = MYSQL_ASYNC_CLOSING;

    op->result_json = json;
    op->result_err = err;
    op->result_exec_rc = exec_rc;

    if (op->timer_started) {
        csilk_io_timer_stop(&op->timer);
        op->timer_started = false;
    }
    if (op->poll_started) {
        csilk_io_poll_stop(&op->poll);
        op->poll_started = false;
    }

    if (op->raw_conn) {
        csilk_db_pool_put_async(op->pool, op->raw_conn, op->lease_id, is_healthy);
        op->raw_conn = NULL;
    }

    op->closing_count = 2;
    op->poll.data = op;
    op->timer.data = op;
    csilk_io_close((csilk_io_handle_t*)&op->poll, on_mysql_handle_closed);
    csilk_io_close((csilk_io_handle_t*)&op->timer, on_mysql_handle_closed);
}

static void
on_mysql_async_timeout(csilk_io_timer_t* timer)
{
    mysql_async_op_t* op = (mysql_async_op_t*)timer->data;
    if (!op || op->state == MYSQL_ASYNC_CLOSING) {
        return;
    }
    mysql_async_finish(op, NULL, CSILK_DB_ERR_BUSY, -1, false);
}

static void
on_mysql_async_poll(csilk_io_poll_t* handle, int status, int events)
{
    mysql_async_op_t* op = (mysql_async_op_t*)handle->data;
    if (!op || op->state == MYSQL_ASYNC_CLOSING) {
        return;
    }

    if (status < 0) {
        mysql_async_finish(op, NULL, CSILK_DB_ERR_CONN, -1, false);
        return;
    }

    int mysql_status = 0;
    if (events & CSILK_IO_READABLE) {
        mysql_status |= MYSQL_WAIT_READ;
    }
    if (events & CSILK_IO_WRITABLE) {
        mysql_status |= MYSQL_WAIT_WRITE;
    }

    if (op->state == MYSQL_ASYNC_QUERYING) {
        int wait_status = mysql_real_query_cont(&op->query_ret, op->conn->db, mysql_status);
        if (wait_status != 0) {
            int new_events = 0;
            if (wait_status & MYSQL_WAIT_READ) {
                new_events |= CSILK_IO_READABLE;
            }
            if (wait_status & MYSQL_WAIT_WRITE) {
                new_events |= CSILK_IO_WRITABLE;
            }
            csilk_io_poll_start(&op->poll, new_events, on_mysql_async_poll);
            return;
        }

        if (op->query_ret != 0) {
            mysql_async_finish(op, NULL, CSILK_DB_ERR_SQL, -1, true);
            return;
        }

        if (!op->is_query) {
            mysql_async_finish(op, NULL, CSILK_DB_OK, 0, true);
            return;
        }

        op->state = MYSQL_ASYNC_STORING;
        wait_status = mysql_store_result_start(&op->res, op->conn->db);
        if (wait_status == 0) {
            csilk_json_t*  json = NULL;
            csilk_db_err_t err = CSILK_DB_OK;
            if (op->res) {
                json = mysql_res_to_json(op->res);
                mysql_free_result(op->res);
                op->res = NULL;
            } else if (mysql_field_count(op->conn->db) > 0) {
                err = CSILK_DB_ERR_SQL;
            } else {
                json = csilk_json_array();
            }
            mysql_async_finish(op, json, err, 0, true);
            return;
        }

        int new_events = 0;
        if (wait_status & MYSQL_WAIT_READ) {
            new_events |= CSILK_IO_READABLE;
        }
        if (wait_status & MYSQL_WAIT_WRITE) {
            new_events |= CSILK_IO_WRITABLE;
        }
        csilk_io_poll_start(&op->poll, new_events, on_mysql_async_poll);
        return;
    }

    if (op->state == MYSQL_ASYNC_STORING) {
        int wait_status = mysql_store_result_cont(&op->res, op->conn->db, mysql_status);
        if (wait_status != 0) {
            int new_events = 0;
            if (wait_status & MYSQL_WAIT_READ) {
                new_events |= CSILK_IO_READABLE;
            }
            if (wait_status & MYSQL_WAIT_WRITE) {
                new_events |= CSILK_IO_WRITABLE;
            }
            csilk_io_poll_start(&op->poll, new_events, on_mysql_async_poll);
            return;
        }

        csilk_json_t*  json = NULL;
        csilk_db_err_t err = CSILK_DB_OK;
        if (op->res) {
            json = mysql_res_to_json(op->res);
            mysql_free_result(op->res);
            op->res = NULL;
        } else if (mysql_field_count(op->conn->db) > 0) {
            err = CSILK_DB_ERR_SQL;
        } else {
            json = csilk_json_array();
        }
        mysql_async_finish(op, json, err, 0, true);
        return;
    }
}

static int
mysql_submit_async_op(csilk_db_pool_t*        pool,
                      const char*             sql,
                      const char**            params,
                      csilk_io_loop_t*        loop,
                      bool                    is_query,
                      csilk_db_query_async_cb query_cb,
                      csilk_db_exec_async_cb  exec_cb,
                      void*                   user_data)
{
    if (!pool || !sql || (is_query && !query_cb) || (!is_query && !exec_cb)) {
        return -1;
    }

    void* raw_conn = NULL;
    int   lease_id = 0;
    if (csilk_db_pool_acquire_async(pool, &raw_conn, &lease_id) != 0 || !raw_conn) {
        if (is_query) {
            query_cb(NULL, CSILK_DB_ERR_CONN, user_data);
        } else {
            exec_cb(-1, user_data);
        }
        return -1;
    }

    mysql_conn_t* conn = (mysql_conn_t*)raw_conn;

    char* query_str = _csilk_mysql_interpolate_params(conn->db, sql, params);
    if (!query_str) {
        csilk_db_pool_put_async(pool, raw_conn, lease_id, true);
        if (is_query) {
            query_cb(NULL, CSILK_DB_ERR_OOM, user_data);
        } else {
            exec_cb(-1, user_data);
        }
        return -1;
    }

    mysql_async_op_t* op = calloc(1, sizeof(*op));
    if (!op) {
        free(query_str);
        csilk_db_pool_put_async(pool, raw_conn, lease_id, true);
        if (is_query) {
            query_cb(NULL, CSILK_DB_ERR_OOM, user_data);
        } else {
            exec_cb(-1, user_data);
        }
        return -1;
    }

    op->pool = pool;
    op->raw_conn = raw_conn;
    op->lease_id = lease_id;
    op->conn = conn;
    op->interpolated_sql = query_str;
    op->loop = loop ? loop : csilk_io_default_loop();
    op->is_query = is_query;
    op->query_cb = query_cb;
    op->exec_cb = exec_cb;
    op->user_data = user_data;

    int sock = (int)mysql_get_socket(conn->db);
    if (sock < 0) {
        csilk_db_pool_put_async(pool, raw_conn, lease_id, false);
        free(query_str);
        free(op);
        if (is_query) {
            query_cb(NULL, CSILK_DB_ERR_CONN, user_data);
        } else {
            exec_cb(-1, user_data);
        }
        return -1;
    }

    csilk_io_poll_init_socket(op->loop, &op->poll, sock);
    op->poll.data = op;

    csilk_io_timer_init(op->loop, &op->timer);
    op->timer.data = op;
    csilk_io_timer_start(&op->timer, on_mysql_async_timeout, 30000, 0);
    op->timer_started = true;

    op->state = MYSQL_ASYNC_QUERYING;
    int wait_status = mysql_real_query_start(
        &op->query_ret, conn->db, query_str, (unsigned long)strlen(query_str));
    if (wait_status == 0) {
        if (op->query_ret != 0) {
            mysql_async_finish(op, NULL, CSILK_DB_ERR_SQL, -1, true);
            return 0;
        }
        if (!is_query) {
            mysql_async_finish(op, NULL, CSILK_DB_OK, 0, true);
            return 0;
        }
        op->state = MYSQL_ASYNC_STORING;
        wait_status = mysql_store_result_start(&op->res, conn->db);
        if (wait_status == 0) {
            csilk_json_t*  json = NULL;
            csilk_db_err_t err = CSILK_DB_OK;
            if (op->res) {
                json = mysql_res_to_json(op->res);
                mysql_free_result(op->res);
                op->res = NULL;
            } else if (mysql_field_count(conn->db) > 0) {
                err = CSILK_DB_ERR_SQL;
            } else {
                json = csilk_json_array();
            }
            mysql_async_finish(op, json, err, 0, true);
            return 0;
        }
    }

    int events_needed = 0;
    if (wait_status & MYSQL_WAIT_READ) {
        events_needed |= CSILK_IO_READABLE;
    }
    if (wait_status & MYSQL_WAIT_WRITE) {
        events_needed |= CSILK_IO_WRITABLE;
    }
    csilk_io_poll_start(&op->poll, events_needed, on_mysql_async_poll);
    op->poll_started = true;
    return 0;
}

static int
mysql_drv_query_async(csilk_db_pool_t*        pool,
                      const char*             sql,
                      const char**            params,
                      csilk_io_loop_t*        loop,
                      csilk_db_query_async_cb cb,
                      void*                   user_data)
{
    return mysql_submit_async_op(pool, sql, params, loop, true, cb, NULL, user_data);
}

static int
mysql_drv_exec_async(csilk_db_pool_t*       pool,
                     const char*            sql,
                     const char**           params,
                     csilk_io_loop_t*       loop,
                     csilk_db_exec_async_cb cb,
                     void*                  user_data)
{
    return mysql_submit_async_op(pool, sql, params, loop, false, NULL, cb, user_data);
}
#endif

/** @brief Pre-built driver vtable for MySQL. */
csilk_db_driver_t csilk_db_mysql_driver = {
    .name = "mysql",
    .connect = mysql_drv_connect,
    .disconnect = mysql_drv_disconnect,
    .query = mysql_drv_query,
    .exec = mysql_drv_exec,
    .transaction_begin = mysql_drv_transaction_begin,
    .transaction_commit = mysql_drv_transaction_commit,
    .transaction_rollback = mysql_drv_transaction_rollback,
    .in_transaction = mysql_drv_in_transaction,
    .stmt_prepare = mysql_drv_stmt_prepare,
    .stmt_bind_int64 = mysql_drv_stmt_bind_int64,
    .stmt_bind_double = mysql_drv_stmt_bind_double,
    .stmt_bind_text = mysql_drv_stmt_bind_text,
    .stmt_bind_null = mysql_drv_stmt_bind_null,
    .stmt_execute = mysql_drv_stmt_execute,
    .stmt_query_json = mysql_drv_stmt_query_json,
    .stmt_close = mysql_drv_stmt_close,
    .free_result = mysql_free_csilk_result,
    .last_error = mysql_drv_last_error,
    .set_nonblocking = mysql_drv_set_nonblocking,
#ifdef MYSQL_WAIT_READ
    .query_async = mysql_drv_query_async,
    .exec_async = mysql_drv_exec_async,
#endif
};

/**
 * @brief Register the MySQL driver with the database subsystem.
 * Only compiled when HAS_MYSQL is defined.
 */
void
csilk_db_mysql_init(void)
{
    csilk_db_register_driver("mysql", &csilk_db_mysql_driver);
}

#endif /* HAS_MYSQL */
