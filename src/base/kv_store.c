/**
 * @file kv_store.c
 * @brief Context key-value storage implementation.
 *
 * Provides the default in-memory linked-list storage for per-request
 * key-value pairs, plus delegation to pluggable storage drivers
 * (e.g., Redis).  All local allocations come from the request arena.
 *
 * @copyright MIT License
 */

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal/ctx_internal.h"
#include "csilk/core/internal.h"

typedef void* (*csilk_trace_start_fn_t)(const char* name, const char* parent_span_id, void* scope);
typedef void (*csilk_trace_end_fn_t)(void* span, int status_code, void* scope);

/* --- Cross-module lightweight trace hooks --- */
static _Atomic(csilk_trace_start_fn_t) g_trace_start_hook = NULL;
static _Atomic(csilk_trace_end_fn_t)   g_trace_end_hook = NULL;

/** @brief Store a value in the context's key-value storage with an optional destructor.
 *
 * If a storage driver is set on the context, delegates to it. Otherwise,
 * uses a simple linked list allocated from the arena. If the key already
 * exists, its previous value is freed with its free_fn (if non-NULL) and replaced.
 * There is a hard limit of CSILK_MAX_STORAGE items per request.
 *
 * @param c        The request context.
 * @param key      Storage key (null-terminated string).
 * @param value    Opaque pointer to store (may be NULL to clear a previous value).
 * @param free_fn  Destructor function to free @p value upon overwrite/clearing/cleanup.
 */
void
csilk_set_ex(csilk_ctx_t* c, const char* key, void* value, void (*free_fn)(void*))
{
    if (!c || !key) {
        return;
    }

    if (c->storage_driver && c->storage_driver->set) {
        c->storage_driver->set(c, key, value);
        return;
    }

    if (!c->arena) {
        return;
    }

    csilk_storage_item_t* item = c->storage_head;
    int                   count = 0;
    while (item) {
        if (strcmp(item->key, key) == 0) {
            if (item->free_fn && item->value && item->value != value) {
                item->free_fn(item->value);
            }
            item->value = value;
            item->free_fn = free_fn;
            return;
        }
        count++;
        item = item->next;
    }

    /* Limit storage items to prevent excessive allocation in a single request */
    if (count >= CSILK_MAX_STORAGE) {
        fprintf(stderr,
                "Context: storage limit reached (%d items) for key: %s\n",
                CSILK_MAX_STORAGE,
                key);
        return;
    }

    csilk_storage_item_t* new_item = csilk_arena_alloc(c->arena, sizeof(csilk_storage_item_t));
    if (new_item) {
        new_item->key = csilk_arena_strdup(c->arena, key);
        new_item->value = value;
        new_item->free_fn = free_fn;
        new_item->next = c->storage_head;
        c->storage_head = new_item;
    }
}

/** @brief Store a value in the context's key-value storage.
 *
 * Calls csilk_set_ex() with NULL destructor.
 *
 * @param c     The request context.
 * @param key   Storage key (null-terminated string).
 * @param value Opaque pointer to store (may be NULL to clear a previous value).
 */
void
csilk_set(csilk_ctx_t* c, const char* key, void* value)
{
    csilk_set_ex(c, key, value, NULL);
}

/** @brief Retrieve a value from the context's key-value storage.
 *
 * If a storage driver is set on the context, delegates to it. Otherwise,
 * searches the internal linked list for the given key.
 *
 * @param c   The request context.
 * @param key Storage key to look up.
 * @return The value pointer previously stored with csilk_set(), or NULL if
 *         the key is not found or the context is NULL. */
void*
csilk_get(csilk_ctx_t* c, const char* key)
{
    if (!c || !key) {
        return NULL;
    }

    if (c->storage_driver && c->storage_driver->get) {
        return c->storage_driver->get(c, key);
    }

    csilk_storage_item_t* item = c->storage_head;
    while (item) {
        if (strcmp(item->key, key) == 0) {
            return item->value;
        }
        item = item->next;
    }
    return NULL;
}

/** @brief Store a string value with an optional TTL.
 *
 * Delegates to the storage driver if available. Falls back to arena-backed
 * in-memory storage (TTL is ignored in fallback mode since the key lives
 * only for the request lifecycle).
 *
 * @param c        The request context.
 * @param key      Storage key.
 * @param value    String value to store.
 * @param ttl_sec  Time-to-live in seconds (0 = no expiry).
 * @return 0 on success, -1 on error. */
int
csilk_set_string(csilk_ctx_t* c, const char* key, const char* value, int ttl_sec)
{
    if (!c || !key || !value) {
        return -1;
    }
    if (c->storage_driver && c->storage_driver->set_string) {
        return c->storage_driver->set_string(c, key, value, ttl_sec);
    }
    /* Fallback: allocate the string in the arena and use standard set
     * (ignores TTL because local storage lives only for the request). */
    if (!c->arena) {
        return -1;
    }
    char* arena_val = csilk_arena_strdup(c->arena, value);
    csilk_set(c, key, arena_val);
    return 0;
}

/** @brief Retrieve a string value by key.
 *
 * Delegates to the storage driver if available. Falls back to returning
 * a strdup'd copy of the arena-stored value (caller must free).
 *
 * @param c    The request context.
 * @param key  Storage key.
 * @return Heap-allocated string (caller must free), or NULL if not found. */
char*
csilk_get_string(csilk_ctx_t* c, const char* key)
{
    if (!c || !key) {
        return NULL;
    }
    if (c->storage_driver && c->storage_driver->get_string) {
        return c->storage_driver->get_string(c, key);
    }
    /* Fallback: return a strdup of the arena-stored string so caller can free it */
    void* val = csilk_get(c, key);
    if (val) {
        return strdup((const char*)val);
    }
    return NULL;
}

/** @brief Increment a numeric value by 1 with an optional TTL.
 *
 * Delegates to the storage driver if available. Falls back to incrementing
 * in the local in-memory store (TTL is ignored in fallback mode).
 *
 * @param c        The request context.
 * @param key      Storage key.
 * @param ttl_sec  Time-to-live in seconds (0 = no expiry; only meaningful
 *                 when a storage driver is set).
 * @return The new value after incrementing, or -1 on error. */
long long
csilk_incr_with_ttl(csilk_ctx_t* c, const char* key, int ttl_sec, long long* out_ttl_ms)
{
    if (out_ttl_ms) {
        *out_ttl_ms = (long long)ttl_sec * 1000;
    }
    if (!c || !key) {
        return -1;
    }
    if (c->storage_driver) {
        if (c->storage_driver->incr_with_ttl) {
            return c->storage_driver->incr_with_ttl(c, key, ttl_sec, out_ttl_ms);
        }
        if (c->storage_driver->incr) {
            return c->storage_driver->incr(c, key, ttl_sec);
        }
    }
    /* Fallback: increment inside the request context's local map */
    long long val = 0;
    void*     existing = csilk_get(c, key);
    if (existing) {
        val = atoll((const char*)existing);
    }
    val++;
    char buf[32];
    snprintf(buf, sizeof(buf), "%lld", val);
    char* arena_val = csilk_arena_strdup(c->arena, buf);
    if (!arena_val) {
        return -1;
    }
    csilk_set(c, key, arena_val);
    return val;
}

long long
csilk_incr(csilk_ctx_t* c, const char* key, int ttl_sec)
{
    return csilk_incr_with_ttl(c, key, ttl_sec, NULL);
}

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
