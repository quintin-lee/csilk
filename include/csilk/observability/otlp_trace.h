/**
 * @file otlp_trace.h
 * @brief OpenTelemetry distributed tracing and APM Dashboard for csilk.
 * @copyright MIT License
 */

#ifndef CSILK_OTLP_TRACE_H
#define CSILK_OTLP_TRACE_H

#include <stddef.h>
#include <stdint.h>

#include "csilk/app/app.h"
#include "csilk/core/middleware.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief OpenTelemetry Span record structure. */
typedef struct {
    char     trace_id[33];       /**< Hex 16-byte Trace ID. */
    char     span_id[17];        /**< Hex 8-byte Span ID. */
    char     parent_span_id[17]; /**< Parent Span ID or empty string. */
    char     name[128];          /**< Span operation name (e.g., "GET /api/v1/users"). */
    uint64_t start_time_ns;      /**< Start timestamp in nanoseconds. */
    uint64_t end_time_ns;        /**< End timestamp in nanoseconds. */
    int      status_code;        /**< HTTP status code (200, 500, etc.). */
} csilk_otlp_span_t;

/** @brief Opaque OTLP Exporter instance handle. */
typedef struct csilk_otlp_exporter_s csilk_otlp_exporter_t;

/**
 * @brief Starts a new OpenTelemetry Trace Span.
 * @param name Operation name.
 * @param parent_span_id Optional parent span ID string (NULL if root span).
 * @return Allocated span handle.
 */
csilk_otlp_span_t* csilk_otlp_tracer_start_span(const char* name, const char* parent_span_id);

/**
 * @brief Starts a child span associated with an explicit request context.
 * @param c The request context.
 * @param name Operation name.
 * @return Allocated child span handle.
 */
csilk_otlp_span_t* csilk_otlp_tracer_start_span_ctx(csilk_ctx_t* c, const char* name);

/**
 * @brief Push a trace/span context to the current thread-local trace stack.
 * @param trace_id Trace ID string (or NULL).
 * @param span_id Span ID string (or NULL).
 */
void csilk_otlp_push_trace_context(const char* trace_id, const char* span_id);

/**
 * @brief Pop the top trace/span context from the current thread-local trace stack.
 */
void csilk_otlp_pop_trace_context(void);

/**
 * @brief Retrieve the current active trace context for the calling thread.
 * @param out_trace_id Destination buffer for trace ID (min 33 bytes, or NULL).
 * @param tid_sz Capacity of out_trace_id.
 * @param out_span_id Destination buffer for span ID (min 17 bytes, or NULL).
 * @param sid_sz Capacity of out_span_id.
 * @return 0 on success, -1 if no active trace context.
 */
int csilk_otlp_get_current_trace_context(char*  out_trace_id,
                                         size_t tid_sz,
                                         char*  out_span_id,
                                         size_t sid_sz);

/**
 * @brief Ends the span, records nanosecond duration, and pushes to ring buffer.
 * @param span Span handle.
 * @param status_code Status (0: UNSET, 1: OK, 2: ERROR).
 */
void csilk_otlp_tracer_end_span(csilk_otlp_span_t* span, int status_code);

/**
 * @brief HTTP handler that serves the embedded APM UI HTML page.
 * @param c The request context.
 */
void csilk_otlp_apm_ui_handler(csilk_ctx_t* c);

/**
 * @brief HTTP handler that returns JSON array of buffered telemetry spans.
 * @param c The request context.
 */
void csilk_otlp_apm_spans_handler(csilk_ctx_t* c);

/**
 * @brief Registers embedded APM Web Dashboard UI routes.
 * @param app Application handle.
 * @param path Base URL path (e.g., "/admin/apm").
 */
void csilk_otlp_serve_apm_ui(csilk_app_t* app, const char* path);

/**
 * @brief Set the sampling rate applied when the span ring buffer is full.
 * @param rate Sampling interval (0 = always overwrite, N = 1/N sampling). Default 1000.
 */
void csilk_otlp_tracer_set_sample_rate(int rate);

/**
 * @brief Set the span ring buffer capacity (must be called before first span record).
 * @param cap New capacity (must be > 0). Default 2048.
 */
void csilk_otlp_tracer_set_buffer_size(size_t cap);

/* --- OpenTelemetry (OTLP) Tracing Middleware --- */

/** @brief OpenTelemetry W3C Trace Context middleware.
 * Parses incoming W3C 'traceparent' header or generates a new trace ID & span ID,
 * sets response headers ('traceparent' & 'X-Trace-Id'), and stores trace context in storage.
 * @param c Request context. */
void csilk_trace_middleware(csilk_ctx_t* c);

/** @brief Get the active W3C trace ID from request context.
 * @param c Request context.
 * @return Hex string of the 16-byte trace_id. */
const char* csilk_ctx_get_trace_id(csilk_ctx_t* c);

/** @brief Get the active W3C span ID from request context.
 * @param c Request context.
 * @return Hex string of the 8-byte span_id. */
const char* csilk_ctx_get_span_id(csilk_ctx_t* c);

/* --- OpenTelemetry (OTLP) Span Exporter --- */

/** @brief Create a new OTLP Span Exporter instance.
 * @param endpoint_url Collector endpoint URL (e.g., "http://localhost:4318/v1/traces").
 * @param batch_size Maximum spans to buffer before flush.
 * @return Exporter handle. */
csilk_otlp_exporter_t* csilk_otlp_exporter_new(const char* endpoint_url, int batch_size);

/** @brief Buffer a span for export.
 * @param exp Exporter handle.
 * @param span Span data to record. */
void csilk_otlp_exporter_record_span(csilk_otlp_exporter_t* exp, const csilk_otlp_span_t* span);

/** @brief Serialise buffered spans as a protobuf ExportTraceServiceRequest
 * and wrap it in a 5-byte gRPC frame (uncompressed, big-endian length) for
 * OTLP/gRPC collectors (Jaeger, Zipkin, OTel Collector).
 * @param exp Exporter handle.
 * @param[out] out_buf Output binary buffer.
 * @param buf_size Capacity of output buffer.
 * @return Total binary gRPC frame length in bytes, or -1 on error. */
int csilk_otlp_exporter_export_grpc(csilk_otlp_exporter_t* exp, uint8_t* out_buf, size_t buf_size);

/** @brief Start background asynchronous span export worker thread.
 * @param exp Exporter handle.
 * @param flush_interval_ms Flush interval in milliseconds (defaults to 1000 if <= 0).
 * @return 0 on success, -1 on error. */
int csilk_otlp_exporter_start(csilk_otlp_exporter_t* exp, int flush_interval_ms);

/** @brief Stop background asynchronous span export worker thread.
 * @param exp Exporter handle. */
void csilk_otlp_exporter_stop(csilk_otlp_exporter_t* exp);

/** @brief Set custom flush callback invoked by the background worker.
 * @param exp Exporter handle.
 * @param cb Callback receiving serialized OTLP JSON string and user data.
 * @param user_data User context pointer. */
void csilk_otlp_exporter_set_flush_cb(csilk_otlp_exporter_t* exp,
                                      void (*cb)(const char* json, void* user_data),
                                      void* user_data);

/** @brief Free an OTLP Exporter instance.
 * @param exp Exporter handle. */
void csilk_otlp_exporter_free(csilk_otlp_exporter_t* exp);

#ifdef __cplusplus
}
#endif

#endif /* CSILK_OTLP_TRACE_H */
