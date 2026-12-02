#pragma once
/**
 * @file middleware_internal.h
 * @brief Module-private declarations for the csilk_middleware T2 module.
 *
 * Test hooks and cross-TU helpers shared between the module's translation
 * units and its unit tests (tests/modules/middleware/).  Not installed.
 *
 * @copyright MIT License
 */

#include <time.h>

#include "csilk/csilk.h"
#include "csilk/middleware/middleware.h"

/** UUID v4 string buffer size (36 chars + NUL). */
enum { CSILK_MW_UUID_BUF_SIZE = 37 };

/* --- Rate limiter test hooks (ratelimit.c) --- */
CSILK_INTERNAL void _csilk_rate_limit_local(csilk_ctx_t* c, const char* ip, int limit);
CSILK_INTERNAL void _csilk_ratelimit_reset_tables(void);
CSILK_INTERNAL void _csilk_ratelimit_set_time_offset(time_t offset_secs);

/* --- Security counters owned by the Web Core metrics middleware (app layer) --- */
CSILK_INTERNAL void _csilk_metrics_inc_rate_limit_blocks(void);
CSILK_INTERNAL void _csilk_metrics_inc_csrf_violations(void);
