#pragma once
/**
 * @file db_extra.h
 * @brief Optional extra database drivers (MySQL, Redis, MongoDB) from `contrib/db-drivers`.
 *
 * Registers extra database drivers with `csilk_db` via csilk_db_register_driver().
 *
 * @copyright MIT License
 */

#include "csilk/drivers/db.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef HAS_MYSQL
/** @brief Register the MySQL driver with csilk_db. */
void csilk_db_mysql_init(void);
#endif

#ifdef HAS_MONGODB
/** @brief Register the MongoDB driver with csilk_db. */
void csilk_db_mongodb_init(void);
#endif

#ifdef HAS_REDIS
/** @brief Register the Redis driver with csilk_db. */
void csilk_db_redis_init(void);

/**
 * @brief Create a csilk_storage_driver_t backed by a Redis connection pool.
 *
 * @param pool Active Redis connection pool.
 * @return Heap-allocated storage driver (caller frees), or NULL on failure.
 */
csilk_storage_driver_t* csilk_redis_storage_driver_new(csilk_db_pool_t* pool);
#endif

/**
 * @brief Register all compiled-in extra database drivers (MySQL, MongoDB, Redis).
 *
 * Also invoked automatically via a constructor when the library is loaded.
 * Safe to call multiple times after csilk_db_init().
 */
void csilk_db_drivers_init(void);

#ifdef __cplusplus
}
#endif
