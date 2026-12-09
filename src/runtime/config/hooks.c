/**
 * @file hooks.c
 * @brief Thread-safe RCU & Copy-On-Write lifecycle hook system for csilk.
 *
 * Design:
 *   - Readers (Hot Path): Lock-free, zero-allocation O(N) linear array traversal
 *     over contiguous memory (csilk_hook_array_t).
 *   - Writers (Registration/Removal): Copy-On-Write (CoW) guarded by s->hook_mutex,
 *     atomic pointer publication (memory_order_release), and EBR/RCU grace-period
 *     synchronization before reclaiming retired arrays.
 *
 * @copyright MIT License
 */

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/core/config/hooks.h"
#include "csilk/core/server/server.h"
#include "internal/srv_internal.h"

void csilk_server_wait_grace_period(csilk_server_t* server);

/* Queue an unpublished hook array for a deferred, grace-period-safe free.
 * The caller holds hook_mutex.  Freeing inline would require waiting for every
 * reader slot to go idle; a hook handler that registers/removes a hook while
 * holding its own RCU lease would then wait on itself forever. */
static void
hooks_retire_locked(csilk_server_t* s, csilk_hook_array_t* arr)
{
    if (!arr) {
        return;
    }
    if (s->retired_hook_count == s->retired_hook_cap) {
        size_t cap = s->retired_hook_cap ? s->retired_hook_cap * 2 : 8;
        /* retired_hook_arrays is an array of csilk_hook_array_t* pointers.
         * Use sizeof(void*) for the element size: all object pointers have
         * the same size on supported platforms, and this avoids the
         * bugprone-sizeof-expression warning on sizeof(T*) / sizeof(*ptr)
         * (which clang-tidy reports as pointer-to-aggregate). */
        csilk_hook_array_t** grown = realloc(s->retired_hook_arrays, cap * sizeof(void*));
        if (!grown) {
            /* Leaking is the only safe option: freeing now could race a
             * reader that still holds a pointer to the array. */
            CSILK_LOG_W("Hooks: OOM while queuing retired array; leaking it");
            return;
        }
        s->retired_hook_arrays = grown;
        s->retired_hook_cap = cap;
    }
    s->retired_hook_arrays[s->retired_hook_count++] = arr;
}

CSILK_INTERNAL void
_csilk_hooks_reclaim_retired(csilk_server_t* s)
{
    if (!s) {
        return;
    }
    csilk_hook_array_t** arrays = NULL;
    size_t               count = 0;

    csilk_mutex_lock(&s->hook_mutex);
    if (s->retired_hook_count > 0) {
        arrays = s->retired_hook_arrays;
        count = s->retired_hook_count;
        s->retired_hook_arrays = NULL;
        s->retired_hook_count = 0;
        s->retired_hook_cap = 0;
    }
    csilk_mutex_unlock(&s->hook_mutex);

    for (size_t i = 0; i < count; i++) {
        free(arrays[i]);
    }
    free(arrays);
}

/** @brief Register a lifecycle hook on the server with Copy-On-Write semantics.
 *
 * Hooks are invoked at specific points in the request lifecycle
 * (conn_open, conn_close, request_begin, request_end, server_start,
 * server_stop). Multiple handlers can be registered for the same hook type;
 * they are called in reverse order of registration (LIFO).
 *
 * @param s       The server instance.
 * @param type    Hook type (CSILK_HOOK_SERVER_START through CSILK_HOOK_REQUEST_END).
 * @param handler Function pointer matching the hook signature. */
void
csilk_server_add_hook(csilk_server_t* s, csilk_hook_type_t type, void* handler)
{
    if (!s || (unsigned)type >= CSILK_HOOK_COUNT || !handler) {
        return;
    }

    csilk_mutex_lock(&s->hook_mutex);

    csilk_hook_array_t* old_arr = atomic_load_explicit(&s->hooks[type], memory_order_relaxed);
    size_t              old_count = old_arr ? old_arr->count : 0;
    size_t              new_count = old_count + 1;

    csilk_hook_array_t* new_arr = malloc(sizeof(csilk_hook_array_t) + new_count * sizeof(void*));
    if (!new_arr) {
        csilk_mutex_unlock(&s->hook_mutex);
        return;
    }

    new_arr->count = new_count;
    /* LIFO: New handler goes to index 0 */
    new_arr->handlers[0] = handler;
    if (old_count > 0 && old_arr) {
        memcpy(&new_arr->handlers[1], old_arr->handlers, old_count * sizeof(void*));
    }

    /* Atomically publish the new immutable array */
    atomic_store_explicit(&s->hooks[type], new_arr, memory_order_release);

    /* The old array is unreachable for new readers but may still be in use;
     * hand it to the deferred list so no grace wait happens under the lock. */
    hooks_retire_locked(s, old_arr);

    csilk_mutex_unlock(&s->hook_mutex);
}

/** @brief Remove a previously registered hook handler using Copy-On-Write and RCU.
 *
 * @param s       The server instance.
 * @param type    The hook type.
 * @param handler Pointer to the callback function to remove.
 * @return 0 if found and removed, -1 if not found. */
int
csilk_server_remove_hook(csilk_server_t* s, csilk_hook_type_t type, void* handler)
{
    if (!s || (unsigned)type >= CSILK_HOOK_COUNT || !handler) {
        return -1;
    }

    csilk_mutex_lock(&s->hook_mutex);

    csilk_hook_array_t* old_arr = atomic_load_explicit(&s->hooks[type], memory_order_relaxed);
    if (!old_arr || old_arr->count == 0) {
        csilk_mutex_unlock(&s->hook_mutex);
        return -1;
    }

    /* Find target handler */
    size_t found_idx = (size_t)-1;
    for (size_t i = 0; i < old_arr->count; i++) {
        if (old_arr->handlers[i] == handler) {
            found_idx = i;
            break;
        }
    }

    if (found_idx == (size_t)-1) {
        csilk_mutex_unlock(&s->hook_mutex);
        return -1;
    }

    if (old_arr->count == 1) {
        atomic_store_explicit(&s->hooks[type], NULL, memory_order_release);
        hooks_retire_locked(s, old_arr);
        csilk_mutex_unlock(&s->hook_mutex);
        return 0;
    }

    size_t              new_count = old_arr->count - 1;
    csilk_hook_array_t* new_arr = malloc(sizeof(csilk_hook_array_t) + new_count * sizeof(void*));
    if (!new_arr) {
        csilk_mutex_unlock(&s->hook_mutex);
        return -1;
    }

    new_arr->count = new_count;
    size_t dst = 0;
    for (size_t i = 0; i < old_arr->count; i++) {
        if (i == found_idx) {
            continue;
        }
        new_arr->handlers[dst++] = old_arr->handlers[i];
    }

    atomic_store_explicit(&s->hooks[type], new_arr, memory_order_release);
    hooks_retire_locked(s, old_arr);

    csilk_mutex_unlock(&s->hook_mutex);
    return 0;
}

/** @brief Clear all registered hooks for a given hook type.
 *
 * @param s    The server instance.
 * @param type The hook type to clear. */
void
csilk_server_clear_hooks(csilk_server_t* s, csilk_hook_type_t type)
{
    if (!s || (unsigned)type >= CSILK_HOOK_COUNT) {
        return;
    }

    csilk_mutex_lock(&s->hook_mutex);

    csilk_hook_array_t* old_arr = atomic_load_explicit(&s->hooks[type], memory_order_relaxed);
    if (old_arr) {
        atomic_store_explicit(&s->hooks[type], NULL, memory_order_release);
        hooks_retire_locked(s, old_arr);
    }

    csilk_mutex_unlock(&s->hook_mutex);
}

/** @brief Internal: invoke all registered handlers for a given hook type.
 *
 * Hot path: Lock-free O(N) sequential array execution over contiguous memory.
 *
 * @param s    The server instance.
 * @param c    The request context (may be NULL for server-level hooks).
 * @param type Hook type to trigger. */
CSILK_INTERNAL void
_csilk_trigger_hooks(csilk_server_t* s, csilk_ctx_t* c, csilk_hook_type_t type)
{
    if (!s || (unsigned)type >= CSILK_HOOK_COUNT) {
        return;
    }

    /* Fast path: avoid RCU read-side fence/store overhead when no hook is registered. */
    if (__builtin_expect(atomic_load_explicit(&s->hooks[type], memory_order_relaxed) == NULL, 1)) {
        return;
    }

    csilk_rcu_token_t rcu_tok;
    (void)csilk_server_router_acquire(s, &rcu_tok);

    csilk_hook_array_t* arr = atomic_load_explicit(&s->hooks[type], memory_order_acquire);
    if (!arr || arr->count == 0) {
        csilk_server_router_release(s, &rcu_tok);
        return;
    }

    size_t count = arr->count;
    void** handlers = arr->handlers;

    if (type <= CSILK_HOOK_SERVER_STOP) {
        for (size_t i = 0; i < count; i++) {
            csilk_server_hook_handler_t handler = NULL;
            memcpy(&handler, &handlers[i], sizeof(handler));
            handler(s);
        }
    } else if (c) {
        for (size_t i = 0; i < count; i++) {
            csilk_ctx_hook_handler_t handler = NULL;
            memcpy(&handler, &handlers[i], sizeof(handler));
            handler(c);
        }
    }

    csilk_server_router_release(s, &rcu_tok);
}
