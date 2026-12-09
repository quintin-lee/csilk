#pragma once
/**
 * @file ai_internal.h
 * @brief Shared observability, metrics, and monitor hooks within csilk_ai.
 * @copyright MIT License
 */

#include <stdint.h>
#include "csilk/core/types.h"
#include "csilk/drivers/ai.h"

CSILK_INTERNAL void _csilk_ai_cmodel_init_drivers(void);
CSILK_INTERNAL bool _csilk_ai_is_cmodel_driver(const csilk_ai_driver_t* driver);
CSILK_INTERNAL void _csilk_ai_register_observability(void);
CSILK_INTERNAL void _csilk_ai_metrics_inc_requests(void);
CSILK_INTERNAL void _csilk_ai_metrics_record_result(
    uint64_t duration_us, int ok, int total_tokens, int prompt_tokens, int completion_tokens);
CSILK_INTERNAL void _csilk_ai_broadcast(const char* event,
                                        const char* model,
                                        int         status,
                                        int         prompt_tokens,
                                        int         completion_tokens,
                                        uint64_t    duration_us,
                                        const char* error);
