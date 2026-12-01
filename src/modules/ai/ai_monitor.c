/**
 * @file ai_monitor.c
 * @brief AI atomic telemetry metrics, WebSocket monitor broadcast, and admin hooks.
 *
 * Extracted from ai.c.
 *
 * @copyright MIT License
 */

#include "ai_internal.h"
#include "csilk/drivers/ai.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <csilk/core/sys_io.h>

#include "csilk/core/json/json.h"
#include "csilk/core/log.h"
#include "csilk/core/sync.h"
#include "csilk/protocols/websocket.h"
#include "internal/module_spi.h"
#include "internal/obs_registry.h"

/* --- Global AI Metrics --- */
static atomic_uint_fast64_t ai_requests_total = 0;
static atomic_uint_fast64_t ai_tokens_total = 0;
static atomic_uint_fast64_t ai_prompt_tokens = 0;
static atomic_uint_fast64_t ai_completion_tokens = 0;
static atomic_uint_fast64_t ai_errors_total = 0;
static atomic_uint_fast64_t ai_duration_us_total = 0;

/* --- AI Monitor Registry --- */
static csilk_ctx_t*  g_ai_monitors[16];
static size_t        g_ai_monitor_count = 0;
static csilk_mutex_t g_ai_monitor_mutex;
static csilk_once_t  g_ai_monitor_once = CSILK_ONCE_INIT;

/** @brief Lazily initialise the AI monitor registry mutex (idempotent). */
static void
ai_monitor_sync_init(void)
{
    csilk_mutex_init(&g_ai_monitor_mutex);
}

static void
ai_ensure_monitor_init(void)
{
    csilk_once(&g_ai_monitor_once, ai_monitor_sync_init);
}

typedef struct ai_ws_broadcast_task_s {
    csilk_client_t* client;
    csilk_ctx_t*    ctx;
    char*           json;
    size_t          len;
} ai_ws_broadcast_task_t;

static void
_ai_broadcast_dispatch_cb(void* arg)
{
    ai_ws_broadcast_task_t* t = (ai_ws_broadcast_task_t*)arg;
    if (!t) {
        return;
    }
    if (!csilk_ctx_is_closed(t->ctx)) {
        csilk_ws_send(t->ctx, (const uint8_t*)t->json, t->len, 0x1);
    }
    _csilk_client_unref(t->client);
    free(t->json);
    free(t);
}

/** @brief Broadcast an AI telemetry event to all registered monitor sockets.
 *
 * Builds a JSON event object (event, model, status, token counts, duration,
 * optional error) and pushes it over each registered context's WebSocket.
 * No-op when no monitors are registered. */
CSILK_INTERNAL void
_csilk_ai_broadcast(const char* event,
                    const char* model,
                    int         status,
                    int         prompt_tokens,
                    int         completion_tokens,
                    uint64_t    duration_us,
                    const char* error)
{
    ai_ensure_monitor_init();

    csilk_ctx_t* inline_targets[16];
    size_t       inline_count = 0;
    csilk_ctx_t* dispatch_targets[16];
    size_t       dispatch_count = 0;

    csilk_mutex_lock(&g_ai_monitor_mutex);
    for (size_t i = 0; i < g_ai_monitor_count;) {
        csilk_ctx_t* mc = g_ai_monitors[i];
        if (!mc || csilk_ctx_is_closed(mc)) {
            for (size_t j = i; j + 1 < g_ai_monitor_count; j++) {
                g_ai_monitors[j] = g_ai_monitors[j + 1];
            }
            g_ai_monitor_count--;
            continue;
        }
        csilk_client_t* client = (csilk_client_t*)_csilk_get_internal_client(mc);
        if (client != NULL) {
            _csilk_client_ref(client);
            dispatch_targets[dispatch_count++] = mc;
        } else {
            inline_targets[inline_count++] = mc;
        }
        i++;
    }
    csilk_mutex_unlock(&g_ai_monitor_mutex);

    if (inline_count == 0 && dispatch_count == 0) {
        return;
    }

    csilk_json_t* root = csilk_json_object();
    if (!root) {
        for (size_t i = 0; i < dispatch_count; i++) {
            csilk_client_t* cl = (csilk_client_t*)_csilk_get_internal_client(dispatch_targets[i]);
            if (cl) {
                _csilk_client_unref(cl);
            }
        }
        return;
    }
    csilk_json_add_string(root, "event", event);
    if (model) {
        csilk_json_add_string(root, "model", model);
    }
    csilk_json_add_number(root, "status", status);
    csilk_json_add_number(root, "prompt_tokens", (double)prompt_tokens);
    csilk_json_add_number(root, "completion_tokens", (double)completion_tokens);
    csilk_json_add_number(root, "duration_ms", (double)duration_us / 1000.0);
    if (error) {
        csilk_json_add_string(root, "error", error);
    }
    csilk_json_add_number(root, "timestamp", (double)time(NULL));

    char*  json = csilk_json_serialize(root, NULL);
    size_t json_len = json ? strlen(json) : 0;
    csilk_json_free(root);

    if (json) {
        for (size_t i = 0; i < inline_count; i++) {
            if (!csilk_ctx_is_closed(inline_targets[i])) {
                csilk_ws_send(inline_targets[i], (const uint8_t*)json, json_len, 0x1);
            }
        }
        for (size_t i = 0; i < dispatch_count; i++) {
            csilk_ctx_t*            mc = dispatch_targets[i];
            csilk_client_t*         cl = (csilk_client_t*)_csilk_get_internal_client(mc);
            ai_ws_broadcast_task_t* t = malloc(sizeof(ai_ws_broadcast_task_t));
            char*                   jcopy = malloc(json_len + 1);
            if (!t || !jcopy) {
                free(t);
                free(jcopy);
                if (cl) {
                    _csilk_client_unref(cl);
                }
                continue;
            }
            memcpy(jcopy, json, json_len + 1);
            t->client = cl;
            t->ctx = mc;
            t->json = jcopy;
            t->len = json_len;
            if (_csilk_dispatch_try(mc, _ai_broadcast_dispatch_cb, t) != 0) {
                if (cl) {
                    _csilk_client_unref(cl);
                }
                free(t->json);
                free(t);
            }
        }
        free(json);
    } else {
        for (size_t i = 0; i < dispatch_count; i++) {
            csilk_client_t* cl = (csilk_client_t*)_csilk_get_internal_client(dispatch_targets[i]);
            if (cl) {
                _csilk_client_unref(cl);
            }
        }
    }
}

/**
 * @brief Snapshot the global AI metrics atomically.
 *
 * Copies the cumulative request, token, error and duration counters into the
 * caller's struct. Safe to call from any thread.
 *
 * @param[out] stats Destination for the snapshot (must not be NULL). */
void
csilk_ai_get_stats(csilk_ai_stats_t* stats)
{
    if (!stats) {
        return;
    }
    stats->requests_total = atomic_load(&ai_requests_total);
    stats->tokens_total = atomic_load(&ai_tokens_total);
    stats->prompt_tokens = atomic_load(&ai_prompt_tokens);
    stats->completion_tokens = atomic_load(&ai_completion_tokens);
    stats->errors_total = atomic_load(&ai_errors_total);
    stats->duration_us_total = atomic_load(&ai_duration_us_total);
}

/**
 * @brief Serialise the AI metrics into a JSON string.
 *
 * Produces the same fields as csilk_ai_get_stats() as a JSON object encoded as
 * a NUL-terminated string.
 *
 * @param stats Source metrics snapshot (must not be NULL).
 * @return Heap-allocated JSON string (caller frees), or NULL on OOM. */
char*
csilk_ai_stats_to_json(const csilk_ai_stats_t* stats)
{
    if (!stats) {
        return NULL;
    }
    csilk_json_t* root = csilk_json_object();
    csilk_json_add_number(root, "requests_total", (double)stats->requests_total);
    csilk_json_add_number(root, "tokens_total", (double)stats->tokens_total);
    csilk_json_add_number(root, "prompt_tokens", (double)stats->prompt_tokens);
    csilk_json_add_number(root, "completion_tokens", (double)stats->completion_tokens);
    csilk_json_add_number(root, "errors_total", (double)stats->errors_total);
    csilk_json_add_number(root, "duration_us_total", (double)stats->duration_us_total);
    char* json = csilk_json_serialize(root, NULL);
    csilk_json_free(root);
    return json;
}

/**
 * @brief Register a request context as an AI telemetry monitor.
 *
 * Adds the context to the global monitor list so it receives _ai_broadcast()
 * events over its WebSocket. Up to 16 monitors are kept; excess registrations
 * are rejected with an error log.
 *
 * @param c Request context to register (must not be NULL). */
void
csilk_ai_register_monitor(void* c)
{
    ai_ensure_monitor_init();
    csilk_mutex_lock(&g_ai_monitor_mutex);
    if (g_ai_monitor_count < 16) {
        g_ai_monitors[g_ai_monitor_count++] = (csilk_ctx_t*)c;
        CSILK_LOG_I("Registered AI monitor: %p", c);
    } else {
        CSILK_LOG_E("Failed to register AI monitor: monitor registry is full");
    }
    csilk_mutex_unlock(&g_ai_monitor_mutex);
}

/**
 * @brief Unregister a request context from AI telemetry monitors.
 * @param c Request context to unregister.
 */
void
csilk_ai_unregister_monitor(void* c)
{
    if (!c) {
        return;
    }
    ai_ensure_monitor_init();
    csilk_mutex_lock(&g_ai_monitor_mutex);
    for (size_t i = 0; i < g_ai_monitor_count; i++) {
        if (g_ai_monitors[i] == (csilk_ctx_t*)c) {
            for (size_t j = i; j + 1 < g_ai_monitor_count; j++) {
                g_ai_monitors[j] = g_ai_monitors[j + 1];
            }
            g_ai_monitor_count--;
            CSILK_LOG_I("Unregistered AI monitor: %p", c);
            break;
        }
    }
    csilk_mutex_unlock(&g_ai_monitor_mutex);
}

static void
ai_metrics_collect(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer)
{
    (void)c;
    csilk_ai_stats_t ai = {0};
    csilk_ai_get_stats(&ai);
    if (ai.requests_total > 0) {
        emit(writer, "csilk_ai_requests_total %llu\n", (unsigned long long)ai.requests_total);
        emit(writer, "csilk_ai_tokens_total %llu\n", (unsigned long long)ai.tokens_total);
        emit(writer, "csilk_ai_errors_total %llu\n", (unsigned long long)ai.errors_total);
    }
}

static csilk_json_t*
ai_admin_stats(csilk_ctx_t* c)
{
    (void)c;
    csilk_ai_stats_t ai_stats = {0};
    csilk_ai_get_stats(&ai_stats);
    csilk_json_t* ai = csilk_json_object();
    if (!ai) {
        return NULL;
    }
    csilk_json_add_number(ai, "requests", (double)ai_stats.requests_total);
    csilk_json_add_number(ai, "tokens", (double)ai_stats.tokens_total);
    csilk_json_add_number(ai, "errors", (double)ai_stats.errors_total);
    csilk_json_add_number(ai,
                          "avg_duration",
                          ai_stats.requests_total > 0 ? (double)ai_stats.duration_us_total /
                                                            ai_stats.requests_total / 1000.0
                                                      : 0);
    return ai;
}

static void
ai_admin_monitor_open(csilk_ctx_t* c)
{
    csilk_ai_register_monitor(c);
}

static void
ai_admin_monitor_close(csilk_ctx_t* c)
{
    csilk_ai_unregister_monitor(c);
}

CSILK_INTERNAL void
_csilk_ai_register_observability(void)
{
    _csilk_metrics_register_collector("ai", ai_metrics_collect);
    _csilk_admin_register_stats("ai", ai_admin_stats);
    _csilk_admin_register_monitor("ai", ai_admin_monitor_open, ai_admin_monitor_close);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void
_csilk_ai_obs_ctor(void)
{
    _csilk_ai_register_observability();
}
#endif

CSILK_INTERNAL void
_csilk_ai_metrics_inc_requests(void)
{
    atomic_fetch_add(&ai_requests_total, 1);
}

CSILK_INTERNAL void
_csilk_ai_metrics_record_result(
    uint64_t duration_us, int ok, int total_tokens, int prompt_tokens, int completion_tokens)
{
    if (duration_us > 0) {
        atomic_fetch_add(&ai_duration_us_total, duration_us);
    }
    if (ok) {
        atomic_fetch_add(&ai_tokens_total, total_tokens);
        atomic_fetch_add(&ai_prompt_tokens, prompt_tokens);
        atomic_fetch_add(&ai_completion_tokens, completion_tokens);
    } else {
        atomic_fetch_add(&ai_errors_total, 1);
    }
}
