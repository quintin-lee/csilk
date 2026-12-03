/**
 * @file otlp_exporter.c
 * @brief OpenTelemetry (OTLP) Tracing Span exporter implementation.
 *
 * Provides batching, thread-safe queuing, and formatting of OpenTelemetry spans.
 * The background flush path serializes spans into standard OTLP/JSON
 * (`resourceSpans` / `scopeSpans` schema); the `csilk_otlp_exporter_export_grpc`
 * entry point encodes a genuine protobuf `ExportTraceServiceRequest`
 * (ResourceSpans -> ScopeSpans -> Span) wrapped in a gRPC frame. Both are
 * consumable by OpenTelemetry Collectors, Jaeger, or Zipkin.
 */

#include "csilk/csilk.h"
#include "csilk/core/middleware.h"
#include "csilk/core/sync.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "otlp_internal.h"

/**
 * @brief Internal OTLP Exporter state structure.
 */
struct csilk_otlp_exporter_s {
    char               endpoint_url[256]; /**< Exporter HTTP/gRPC endpoint URL */
    int                batch_size;        /**< Maximum spans buffer capacity */
    csilk_otlp_span_t* spans;             /**< Array of buffered spans */
    int                count;             /**< Current buffered span count */
    csilk_mutex_t      mutex;             /**< Mutex protecting span buffer */
    csilk_cond_t       cond;              /**< Condition variable for worker wakeups */
    csilk_thread_t     worker;            /**< Background worker thread handle */
    atomic_bool        running;           /**< Worker active flag */
    bool               thread_started;    /**< True if worker thread was spawned */
    int                interval_ms;       /**< Flush interval in milliseconds */
    void (*flush_cb)(const char* json, void* user_data); /**< Optional flush callback */
    void* user_data;                                     /**< User context for flush callback */
};

/**
 * @brief Create a new OpenTelemetry Span Exporter instance.
 *
 * @param endpoint_url OTLP Collector endpoint URL (e.g. "http://localhost:4318/v1/traces").
 * @param batch_size Maximum buffer size for span batching before flushing.
 * @return Exporter handle, or NULL on memory allocation failure.
 */
csilk_otlp_exporter_t*
csilk_otlp_exporter_new(const char* endpoint_url, int batch_size)
{
    csilk_otlp_exporter_t* exp = malloc(sizeof(csilk_otlp_exporter_t));
    if (!exp) {
        return NULL;
    }
    snprintf(exp->endpoint_url,
             sizeof(exp->endpoint_url),
             "%s",
             endpoint_url ? endpoint_url : "http://localhost:4318/v1/traces");
    exp->batch_size = batch_size > 0 ? batch_size : 100;
    exp->spans = calloc((size_t)exp->batch_size, sizeof(csilk_otlp_span_t));
    exp->count = 0;
    csilk_mutex_init(&exp->mutex);
    csilk_cond_init(&exp->cond);
    atomic_init(&exp->running, false);
    exp->thread_started = false;
    exp->interval_ms = 1000;
    exp->flush_cb = NULL;
    exp->user_data = NULL;
    return exp;
}

/**
 * @brief Record a finished span into the exporter's queue.
 *
 * @param exp Exporter instance.
 * @param span Pointer to completed span record to copy into buffer.
 */
void
csilk_otlp_exporter_record_span(csilk_otlp_exporter_t* exp, const csilk_otlp_span_t* span)
{
    if (!exp || !span) {
        return;
    }
    csilk_mutex_lock(&exp->mutex);
    if (exp->count < exp->batch_size) {
        exp->spans[exp->count] = *span;
        exp->count++;
        if (exp->count >= exp->batch_size) {
            csilk_cond_signal(&exp->cond);
        }
    }
    csilk_mutex_unlock(&exp->mutex);
}

/**
 * @brief Serialize buffered spans into OpenTelemetry OTLP/JSON payload (`resourceSpans`).
 *
 * Flushes the current queue upon successful formatting.
 *
 * @param exp Exporter instance.
 * @param[out] out_buf Destination character buffer.
 * @param buf_size Capacity of @p out_buf.
 * @return Number of exported spans, or -1 on error.
 */
CSILK_INTERNAL int
_csilk_otlp_exporter_export_json(csilk_otlp_exporter_t* exp, char* out_buf, size_t buf_size)
{
    if (!exp || !out_buf || buf_size == 0) {
        return -1;
    }
    csilk_mutex_lock(&exp->mutex);
    int exported_count = exp->count;

    /* Build OTLP JSON hierarchy bottom-up: spans -> scope_span -> scope_spans -> res_span -> resource_spans -> root */
    csilk_json_t* spans_arr = csilk_json_array();
    for (int i = 0; i < exp->count; i++) {
        csilk_json_t* s = csilk_json_object();
        csilk_json_add_string(s, "traceId", exp->spans[i].trace_id);
        csilk_json_add_string(s, "spanId", exp->spans[i].span_id);
        if (exp->spans[i].parent_span_id[0] != '\0') {
            csilk_json_add_string(s, "parentSpanId", exp->spans[i].parent_span_id);
        }
        csilk_json_add_string(s, "name", exp->spans[i].name);
        csilk_json_add_number(s, "startTimeUnixNano", (double)exp->spans[i].start_time_ns);
        csilk_json_add_number(s, "endTimeUnixNano", (double)exp->spans[i].end_time_ns);
        csilk_json_add_number(s, "statusCode", exp->spans[i].status_code);
        csilk_json_array_append(spans_arr, s);
    }

    csilk_json_t* scope_span = csilk_json_object();
    csilk_json_add_object(scope_span, "spans", spans_arr);

    csilk_json_t* scope_spans = csilk_json_array();
    csilk_json_array_append(scope_spans, scope_span);

    csilk_json_t* res_span = csilk_json_object();
    csilk_json_add_object(res_span, "scopeSpans", scope_spans);

    csilk_json_t* resource_spans = csilk_json_array();
    csilk_json_array_append(resource_spans, res_span);

    csilk_json_t* root = csilk_json_object();
    csilk_json_add_object(root, "resourceSpans", resource_spans);

    char* json_str = csilk_json_serialize(root, NULL);
    if (json_str) {
        snprintf(out_buf, buf_size, "%s", json_str);
        free(json_str);
    }
    csilk_json_free(root);

    /* Reset buffer count after flush */
    exp->count = 0;
    csilk_mutex_unlock(&exp->mutex);
    return exported_count;
}

/* --- Minimal protobuf wire encoding for OTLP/gRPC --- */

static size_t
pb_put_varint(uint8_t* out, uint64_t value)
{
    size_t n = 0;
    do {
        uint8_t byte = (uint8_t)(value & 0x7F);
        value >>= 7;
        if (value) {
            byte |= 0x80;
        }
        out[n++] = byte;
    } while (value);
    return n;
}

static size_t
pb_put_tag(uint8_t* out, uint32_t field, uint32_t wire_type)
{
    return pb_put_varint(out, ((uint64_t)field << 3) | wire_type);
}

static size_t
pb_put_bytes(uint8_t* out, uint32_t field, const void* data, size_t len)
{
    size_t pos = pb_put_tag(out, field, 2);
    pos += pb_put_varint(out + pos, (uint64_t)len);
    if (len > 0) {
        memcpy(out + pos, data, len);
    }
    return pos + len;
}

static size_t
pb_put_varint_field(uint8_t* out, uint32_t field, uint64_t value)
{
    size_t pos = pb_put_tag(out, field, 0);
    pos += pb_put_varint(out + pos, value);
    return pos;
}

static size_t
pb_put_fixed64(uint8_t* out, uint32_t field, uint64_t value)
{
    size_t pos = pb_put_tag(out, field, 1);
    for (int i = 0; i < 8; i++) {
        out[pos++] = (uint8_t)((value >> (8 * i)) & 0xFF);
    }
    return pos;
}

static int
hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/** Decode exactly @p n bytes from a 2n-character hex string. */
static int
hex_to_bytes(const char* hex, uint8_t* out, size_t n)
{
    if (!hex) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        int hi = hex_val(hex[2 * i]);
        int lo = hex_val(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return 0;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return hex[2 * n] == '\0';
}

/** Map an HTTP/explicit status to the OTLP span StatusCode enum. */
static uint64_t
span_status_code(int status)
{
    if (status <= 0) {
        return 0;                /* UNSET */
    }
    if (status <= 2) {
        return (uint64_t)status; /* explicit OTel code 1=OK, 2=ERROR */
    }
    return status >= 400 ? 2 : 1;
}

/**
 * @brief Encode one Span message (otlp.proto trace/v1 Span).
 *
 * Field numbers: trace_id=1, span_id=2, parent_span_id=4, name=5,
 * start=7, end=8, status=15 (nested Status.code = field 1; omitted when UNSET).
 */
static size_t
encode_span(const csilk_otlp_span_t* span, uint8_t* out)
{
    size_t  pos = 0;
    uint8_t id[16];

    if (hex_to_bytes(span->trace_id, id, 16)) {
        pos += pb_put_bytes(out + pos, 1, id, 16);
    }
    if (hex_to_bytes(span->span_id, id, 8)) {
        pos += pb_put_bytes(out + pos, 2, id, 8);
    }
    if (span->parent_span_id[0] != '\0' && hex_to_bytes(span->parent_span_id, id, 8)) {
        pos += pb_put_bytes(out + pos, 4, id, 8);
    }

    const char* nul = memchr(span->name, '\0', sizeof(span->name));
    size_t      name_len = nul ? (size_t)(nul - span->name) : sizeof(span->name);
    pos += pb_put_bytes(out + pos, 5, span->name, name_len);

    pos += pb_put_fixed64(out + pos, 7, span->start_time_ns);
    pos += pb_put_fixed64(out + pos, 8, span->end_time_ns);

    uint64_t code = span_status_code(span->status_code);
    if (code != 0) {
        uint8_t status_msg[8];
        size_t  status_len = pb_put_varint_field(status_msg, 1, code);
        pos += pb_put_bytes(out + pos, 15, status_msg, status_len);
    }

    return pos;
}

/**
 * @brief Serialize buffered spans as an OTLP ExportTraceServiceRequest.
 *
 * Layout: request.resource_spans(1) -> ScopeSpans.spans(2),
 * ScopeSpans.scope(1) = InstrumentationScope{name, version}.
 *
 * @return Protobuf payload length, or -1 on error/empty batch.
 */
static int
otlp_encode_protobuf(csilk_otlp_exporter_t* exp, uint8_t* out_buf, size_t out_cap)
{
    csilk_mutex_lock(&exp->mutex);
    int count = exp->count;
    if (count <= 0) {
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }

    /* A span encodes to well under 256 bytes (fixed IDs + 127-byte name). */
    size_t   ss_cap = (size_t)count * 320 + 256;
    uint8_t* ss = malloc(ss_cap);
    if (!ss) {
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }

    uint8_t scope[128];
    size_t  scope_len = pb_put_bytes(scope, 1, "csilk", 5);
    scope_len += pb_put_bytes(scope + scope_len, 2, CSILK_VERSION, strlen(CSILK_VERSION));

    size_t ss_len = pb_put_bytes(ss, 1, scope, scope_len);
    for (int i = 0; i < count; i++) {
        uint8_t span_buf[320];
        size_t  span_len = encode_span(&exp->spans[i], span_buf);
        if (ss_len + span_len + 8 > ss_cap) {
            free(ss);
            csilk_mutex_unlock(&exp->mutex);
            return -1;
        }
        ss_len += pb_put_bytes(ss + ss_len, 2, span_buf, span_len);
    }

    uint8_t* rs = malloc(ss_len + 8);
    if (!rs) {
        free(ss);
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }
    size_t rs_len = pb_put_bytes(rs, 2, ss, ss_len);

    if (5 + rs_len + 8 > out_cap) {
        free(rs);
        free(ss);
        csilk_mutex_unlock(&exp->mutex);
        return -1;
    }
    size_t out_len = pb_put_bytes(out_buf, 1, rs, rs_len);

    free(rs);
    free(ss);
    exp->count = 0;
    csilk_mutex_unlock(&exp->mutex);
    return (int)out_len;
}

/**
 * @brief Serialize buffered spans into an OTLP/gRPC frame.
 *
 * Encodes a protobuf ExportTraceServiceRequest and prefixes it with the
 * standard 5-byte gRPC frame header (uncompressed, big-endian length).
 *
 * @param exp       Exporter instance. Must not be NULL.
 * @param[out] out_buf  Destination buffer for the gRPC frame.
 * @param buf_size Capacity of @p out_buf (must be at least 16 bytes).
 *
 * @return The total gRPC frame length in bytes on success, or -1 on error
 *         (NULL arguments, too-small buffer, or no spans to export).
 */
int
csilk_otlp_exporter_export_grpc(csilk_otlp_exporter_t* exp, uint8_t* out_buf, size_t buf_size)
{
    if (!exp || !out_buf || buf_size < 16) {
        return -1;
    }

    int payload_len = otlp_encode_protobuf(exp, out_buf + 5, buf_size - 5);
    if (payload_len <= 0) {
        return -1;
    }

    /* Write the gRPC envelope in front of the protobuf payload. */
    out_buf[0] = 0x00; /* uncompressed */
    uint32_t len_be = (uint32_t)payload_len;
    out_buf[1] = (uint8_t)((len_be >> 24) & 0xFF);
    out_buf[2] = (uint8_t)((len_be >> 16) & 0xFF);
    out_buf[3] = (uint8_t)((len_be >> 8) & 0xFF);
    out_buf[4] = (uint8_t)(len_be & 0xFF);
    return payload_len + 5;
}

static void
_exporter_worker_fn(void* arg)
{
    csilk_otlp_exporter_t* exp = (csilk_otlp_exporter_t*)arg;
    char                   batch_buf[65536];

    while (atomic_load(&exp->running)) {
        csilk_mutex_lock(&exp->mutex);
        if (exp->count == 0 && atomic_load(&exp->running)) {
            uint64_t timeout_ns = (uint64_t)exp->interval_ms * 1000000ULL;
            csilk_cond_timedwait(&exp->cond, &exp->mutex, timeout_ns);
        }
        int pending = exp->count;
        void (*cb)(const char* json, void* user_data) = exp->flush_cb;
        void* udata = exp->user_data;
        csilk_mutex_unlock(&exp->mutex);

        if (!atomic_load(&exp->running) && pending == 0) {
            break;
        }

        int exported = _csilk_otlp_exporter_export_json(exp, batch_buf, sizeof(batch_buf));
        if (exported > 0 && cb) {
            cb(batch_buf, udata);
        }
    }
}

int
csilk_otlp_exporter_start(csilk_otlp_exporter_t* exp, int flush_interval_ms)
{
    if (!exp) {
        return -1;
    }
    if (exp->thread_started) {
        return 0;
    }
    exp->interval_ms = flush_interval_ms > 0 ? flush_interval_ms : 1000;
    atomic_store(&exp->running, true);
    int rc = csilk_thread_create(&exp->worker, _exporter_worker_fn, exp);
    if (rc == 0) {
        exp->thread_started = true;
    } else {
        atomic_store(&exp->running, false);
    }
    return rc;
}

void
csilk_otlp_exporter_stop(csilk_otlp_exporter_t* exp)
{
    if (!exp || !exp->thread_started) {
        return;
    }
    atomic_store(&exp->running, false);
    csilk_mutex_lock(&exp->mutex);
    csilk_cond_broadcast(&exp->cond);
    csilk_mutex_unlock(&exp->mutex);

    csilk_thread_join(&exp->worker);
    exp->thread_started = false;
}

void
csilk_otlp_exporter_set_flush_cb(csilk_otlp_exporter_t* exp,
                                 void (*cb)(const char* json, void* user_data),
                                 void* user_data)
{
    if (!exp) {
        return;
    }
    csilk_mutex_lock(&exp->mutex);
    exp->flush_cb = cb;
    exp->user_data = user_data;
    csilk_mutex_unlock(&exp->mutex);
}

/**
 * @brief Free resources associated with an OTLP Exporter.
 *
 * @param exp Exporter instance.
 */
void
csilk_otlp_exporter_free(csilk_otlp_exporter_t* exp)
{
    if (!exp) {
        return;
    }
    csilk_otlp_exporter_stop(exp);
    csilk_cond_destroy(&exp->cond);
    csilk_mutex_destroy(&exp->mutex);
    if (exp->spans) {
        free(exp->spans);
    }
    free(exp);
}
