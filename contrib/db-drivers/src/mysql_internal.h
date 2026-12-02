#ifndef CSILK_MYSQL_INTERNAL_H
#define CSILK_MYSQL_INTERNAL_H

/**
 * @file mysql_internal.h
 * @brief Internal shared declarations for mysql.c and mysql_async.c.
 * @copyright MIT License
 */

#ifdef HAS_MYSQL

#if __has_include(<mysql/mysql.h>)
#include <mysql/mysql.h>
#elif __has_include(<mysql.h>)
#include <mysql.h>
#endif

#include "csilk/core/sys_io.h"
#include "csilk/drivers/db.h"

CSILK_INTERNAL char*
_csilk_mysql_interpolate_params(void* mysql, const char* sql, const char** params);

/** @brief Per-connection data for the MySQL driver. */
typedef struct {
    MYSQL* db; /**< libmysqlclient connection handle. */
} mysql_conn_t;

#ifdef MYSQL_WAIT_READ
CSILK_INTERNAL int _csilk_mysql_drv_query_async(csilk_db_pool_t*        pool,
                                                const char*             sql,
                                                const char**            params,
                                                csilk_io_loop_t*        loop,
                                                csilk_db_query_async_cb cb,
                                                void*                   user_data);

CSILK_INTERNAL int _csilk_mysql_drv_exec_async(csilk_db_pool_t*       pool,
                                               const char*            sql,
                                               const char**           params,
                                               csilk_io_loop_t*       loop,
                                               csilk_db_exec_async_cb cb,
                                               void*                  user_data);
#endif

#endif /* HAS_MYSQL */

#endif /* CSILK_MYSQL_INTERNAL_H */
