#pragma once
/**
 * @file metrics.h
 * @brief Prometheus metrics middleware & endpoint (T2 observability module).
 *
 * Moved out of T1 Web Core at SOVERSION 5 (sv5 C7a); now exported by
 * libcsilk-observability and guarded by CSILK_HAS_OBSERVABILITY in the
 * umbrella header.
 *
 * @copyright MIT License
 */

#include <stdint.h>

#include "csilk/core/ctx/context.h"

/**
 * @brief Prometheus metrics middleware.
 *
 * Tracks request-level metrics: QPS, latency distribution histogram, and
 * HTTP status code counters.  Should be added early in the middleware chain.
 *
 * @param c   The request context.
 * @param arg Optional config string (currently unused, pass NULL).
 */
void csilk_metrics_middleware(csilk_ctx_t* c, const char* arg);

/**
 * @brief Prometheus /metrics endpoint handler.
 *
 * Exposes collected metrics in the standard Prometheus text exposition format
 * (content-type: text/plain; version=0.0.4).
 *
 * @param c  The request context.
 */
void csilk_metrics_handler(csilk_ctx_t* c);
/** @brief Get the total number of requests processed.
 *  @return Total request count since the server started. */
uint64_t csilk_metrics_get_total_requests(void);
/** @brief Get the cumulative request processing duration.
 *  @return Total duration in microseconds since the server started. */
uint64_t csilk_metrics_get_total_duration(void);
