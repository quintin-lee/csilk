/**
 * @file db_drivers_init.c
 * @brief Combined registration entrypoint for `contrib/db-drivers`.
 * @copyright MIT License
 */

#include "csilk/drivers/db_extra.h"

void
csilk_db_drivers_init(void)
{
#ifdef HAS_MYSQL
    csilk_db_mysql_init();
#endif
#ifdef HAS_MONGODB
    csilk_db_mongodb_init();
#endif
#ifdef HAS_REDIS
    csilk_db_redis_init();
#endif
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void
_csilk_db_drivers_ctor(void)
{
    csilk_db_drivers_init();
}
#endif
