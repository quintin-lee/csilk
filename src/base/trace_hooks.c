/**
 * @file trace_hooks.c
 * @brief Cross-module lightweight tracer hook registry.
 *
 * Stores the start/end span callbacks installed via csilk_tracer_set_hooks()
 * and forwards csilk_trace_span_*() calls to them.  Context-free: the
 * per-request key-value storage that used to live alongside these hooks
 * now resides in src/http/ctx/ctx_storage.c.
 *
 * @copyright MIT License
 */

#include <stdatomic.h>

#include "internal/internal.h"

typedef void* (*csilk_trace_start_fn_t)(const char* name, const char* parent_span_id, void* scope);
typedef void (*csilk_trace_end_fn_t)(void* span, int status_code, void* scope);

/* --- Cross-module lightweight trace hooks --- */
static _Atomic(csilk_trace_start_fn_t) g_trace_start_hook = NULL;
static _Atomic(csilk_trace_end_fn_t)   g_trace_end_hook = NULL;

void
csilk_tracer_set_hooks(const csilk_tracer_hooks_t* hooks)
{
    csilk_trace_start_fn_t start_fn = hooks ? hooks->start_span : NULL;
    csilk_trace_end_fn_t   end_fn = hooks ? hooks->end_span : NULL;
    atomic_store_explicit(&g_trace_start_hook, start_fn, memory_order_release);
    atomic_store_explicit(&g_trace_end_hook, end_fn, memory_order_release);
}

void*
csilk_trace_span_start(const char* name)
{
    return csilk_trace_span_start_scoped(name, NULL, NULL);
}

void
csilk_trace_span_end(void* span, int status_code)
{
    csilk_trace_span_end_scoped(span, status_code, NULL);
}

void*
csilk_trace_span_start_scoped(const char* name, const char* parent_span_id, void* scope)
{
    csilk_trace_start_fn_t start_fn =
        atomic_load_explicit(&g_trace_start_hook, memory_order_acquire);
    if (start_fn) {
        return start_fn(name, parent_span_id, scope);
    }
    return NULL;
}

void
csilk_trace_span_end_scoped(void* span, int status_code, void* scope)
{
    csilk_trace_end_fn_t end_fn = atomic_load_explicit(&g_trace_end_hook, memory_order_acquire);
    if (span && end_fn) {
        end_fn(span, status_code, scope);
    }
}
