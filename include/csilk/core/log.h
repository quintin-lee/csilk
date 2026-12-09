#pragma once
/**
 * @file log.h
 * @brief Asynchronous structured logger (base layer).
 *
 * The logger only depends on the base layer (JSON engine, sync primitives), so
 * every layer - including csilk_base itself - may log without linking
 * csilk_runtime. csilk/core/server/server.h re-exports this header.
 *
 * @version 2.0.2
 * @copyright MIT License
 */

#include <stdatomic.h>

#include "csilk/core/types.h"
#include "csilk/core/json/json.h"

/* --- Logging API --- */

/** @brief Initialize the global logger with config.
 * @param config Logger configuration.
 * @return 0 on success, -1 on failure. */
int csilk_log_init(csilk_log_config_t config);

/** @brief Internal log function (use macros instead).
 * @param lv Log severity level.
 * @param file Source file name (__FILE__).
 * @param line Source line number (__LINE__).
 * @param func Function name (__func__).
 * @param fmt Printf-style format string.
 * @param ... Format arguments. */
CSILK_INTERNAL void _csilk_log_internal(
    csilk_log_level_t lv, const char* file, int line, const char* func, const char* fmt, ...);

/** @brief Close the global logger. */
void csilk_log_close();

/** @brief Log a structured JSON message with extra key-value fields.
 *
 *  Produces a JSON log line with the standard fields
 *  (time/level/file/line/func/msg) plus any fields in @p extra.  If json_format
 *  is off this behaves like a normal log line (extra fields are ignored).
 *
 *  @param lv    Log severity level.
 *  @param file    Source file name (__FILE__).
 *  @param line    Source line number (__LINE__).
 *  @param func    Function name (__func__).
 *  @param extra   cJSON object with extra structured fields (can be NULL).
 *                 Ownership is taken — do not use after the call.
 *  @param fmt     Printf-style format string for the log message.
 *  @param ...     Format arguments. */
CSILK_INTERNAL void _csilk_log_structured(csilk_log_level_t lv,
                                          const char*       file,
                                          int               line,
                                          const char*       func,
                                          csilk_json_t*     extra,
                                          const char*       fmt,
                                          ...);

/** @brief Check whether the logger is in JSON format mode.
 * @return 1 if json_format is enabled, 0 otherwise. */
int csilk_log_is_json(void);

/** @brief Set the Request ID for the current thread (for log correlation).
 * @param request_id The Request ID string, or NULL to clear. */
void csilk_log_set_request_id(const char* request_id);

/** @brief Create a simple key-value cJSON object for structured logging.
 *
 *  Convenience helper that builds a cJSON object from alternating key/value
 *  string pairs terminated by a NULL key.
 *
 *  @code
 *    csilk_json_t* fields = csilk_log_make_kv("method", method, "path", path, NULL);
 *    _csilk_log_structured(CSILK_LOG_INFO, __FILE__, __LINE__, __func__, fields,
 *                          "request completed");
 *  @endcode
 *
 *  @param key   First key.
 *  @param ...   Value, then key, value, ... terminated by NULL.
 *  @return New cJSON object (caller owns). */
csilk_json_t* csilk_log_make_kv(const char* key, ...);

/** @brief Flush any pending asynchronous log messages to disk. */
void csilk_log_flush(void);

/** @brief Whether a log level is currently enabled.
 *  Exported function (not raw data access) so cross-module DLL consumers
 *  resolve it through the import library reliably, including in the
 *  monolithic csilk_shared image where per-module dllexport/dllimport
 *  data annotations would conflict. */
int csilk_log_level_enabled(csilk_log_level_t lv);

/** @brief Fast inline check whether a log level is currently enabled. */
static inline int
csilk_log_is_enabled(csilk_log_level_t lv)
{
    return csilk_log_level_enabled(lv);
}

/** @name Logging Macros
 *  Convenience macros that capture source location with zero-overhead disabled filtering.
 *  @{ */
/** @brief Log a TRACE-level message. */
#define CSILK_LOG_T(...)                                                                           \
    do {                                                                                           \
        if (csilk_log_is_enabled(CSILK_LOG_TRACE)) {                                               \
            _csilk_log_internal(CSILK_LOG_TRACE, __FILE__, __LINE__, __func__, __VA_ARGS__);       \
        }                                                                                          \
    } while (0)
/** @brief Log a DEBUG-level message. */
#define CSILK_LOG_D(...)                                                                           \
    do {                                                                                           \
        if (csilk_log_is_enabled(CSILK_LOG_DEBUG)) {                                               \
            _csilk_log_internal(CSILK_LOG_DEBUG, __FILE__, __LINE__, __func__, __VA_ARGS__);       \
        }                                                                                          \
    } while (0)
/** @brief Log an INFO-level message. */
#define CSILK_LOG_I(...)                                                                           \
    do {                                                                                           \
        if (csilk_log_is_enabled(CSILK_LOG_INFO)) {                                                \
            _csilk_log_internal(CSILK_LOG_INFO, __FILE__, __LINE__, __func__, __VA_ARGS__);        \
        }                                                                                          \
    } while (0)
/** @brief Log a WARN-level message. */
#define CSILK_LOG_W(...)                                                                           \
    do {                                                                                           \
        if (csilk_log_is_enabled(CSILK_LOG_WARN)) {                                                \
            _csilk_log_internal(CSILK_LOG_WARN, __FILE__, __LINE__, __func__, __VA_ARGS__);        \
        }                                                                                          \
    } while (0)
/** @brief Log an ERROR-level message. */
#define CSILK_LOG_E(...)                                                                           \
    do {                                                                                           \
        if (csilk_log_is_enabled(CSILK_LOG_ERROR)) {                                               \
            _csilk_log_internal(CSILK_LOG_ERROR, __FILE__, __LINE__, __func__, __VA_ARGS__);       \
        }                                                                                          \
    } while (0)
/** @brief Log a FATAL-level message. */
#define CSILK_LOG_F(...)                                                                           \
    do {                                                                                           \
        if (csilk_log_is_enabled(CSILK_LOG_FATAL)) {                                               \
            _csilk_log_internal(CSILK_LOG_FATAL, __FILE__, __LINE__, __func__, __VA_ARGS__);       \
        }                                                                                          \
    } while (0)

/** @brief Log a structured JSON message (only meaningful when json_format is
 *  on).
 *  @param level Log level.
 *  @param extra  csilk_json_t* with extra fields (can be NULL).
 *  @param ...    printf-style format and args for the message string. */
#define CSILK_LOG_STRUCT(level, extra, ...)                                                        \
    do {                                                                                           \
        if (csilk_log_is_enabled(level)) {                                                         \
            _csilk_log_structured(level, __FILE__, __LINE__, __func__, extra, __VA_ARGS__);        \
        } else if (extra) {                                                                        \
            csilk_json_free(extra);                                                                \
        }                                                                                          \
    } while (0)
/** @} */
