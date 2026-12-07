/**
 * @file logger.c
 * @brief Request logging middleware — text and JSON structured formats.
 *
 * @copyright MIT License
 */

#include <time.h>

#include "csilk/core/platform.h"
#include "internal/internal.h"

/* ---- middleware handler ---- */

/**
 * @brief Request logging middleware — logs method, path, status, and duration.
 *
 * Records the start time of the request using a high-resolution monotonic
 * clock (CLOCK_MONOTONIC), proceeds to the next handler via csilk_next(),
 * and then calculates the total elapsed time. It automatically selects
 * between plain-text logging and structured JSON logging based on the
 * global logger configuration.
 *
 * In JSON mode, the request details are populated directly into a
 * csilk_json_t object and emitted via _csilk_log_structured(). In text
 * mode, a simple "[HTTP] METHOD PATH STATUS DURATION" line is emitted.
 *
 * If a request ID is set on the context, it is propagated to the logger's
 * thread-local state for correlating log entries.
 *
 * @param c  The request context.
 *
 * @note This middleware should be one of the first in the pipeline so that
 *       the timing covers the entire request lifecycle.
 * @warning csilk_next() is called BEFORE the log output; the response
 *          status must therefore be set by downstream handlers before
 *          returning.
 */
void
csilk_logger_handler(csilk_ctx_t* c)
{
    uint64_t start_ns = csilk_monotonic_ns();

    csilk_next(c);

    uint64_t end_ns = csilk_monotonic_ns();
    double   duration = (double)(end_ns - start_ns) / 1e9;

    const char* method = csilk_ctx_get_method(c) ? csilk_ctx_get_method(c) : "UNKNOWN";
    const char* path = csilk_ctx_get_path(c) ? csilk_ctx_get_path(c) : "UNKNOWN";
    const char* rid = csilk_ctx_get_request_id(c);

    if (csilk_log_is_json()) {
        if (rid && rid[0] != '\0') {
            csilk_log_set_request_id(rid);
        }
        csilk_json_t* extra = csilk_json_object();
        if (extra) {
            const char* ip = csilk_ctx_get_client_ip(c);
            csilk_json_add_string(extra, "method", method);
            csilk_json_add_string(extra, "path", path);
            csilk_json_add_int(extra, "status", (int64_t)csilk_ctx_get_status(c));
            csilk_json_add_number(extra, "duration", duration);
            csilk_json_add_string(extra, "remote_addr", ip ? ip : "");
        }
        _csilk_log_structured(
            CSILK_LOG_INFO, __FILE__, __LINE__, __func__, extra, "request completed");
    } else {
        if (rid && rid[0] != '\0') {
            csilk_log_set_request_id(rid);
        }
        CSILK_LOG_I("[HTTP] %s %s %d %.6f s", method, path, csilk_ctx_get_status(c), duration);
    }
}
