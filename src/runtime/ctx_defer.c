/**
 * @file ctx_defer.c
 * @brief Panic-safe deferred resource cleanup for csilk context.
 *
 * Deferred cleanups are registered during normal handler execution and
 * invoked once the handler chain has fully unwound: by the recovery
 * middleware after a panic, or by csilk_ctx_cleanup() when no recovery
 * middleware is installed.  They are deliberately not run inside
 * csilk_panic(), which returns to its caller and therefore cannot know
 * whether frames above it still reference the registered resources.
 *
 * @copyright MIT License
 */

#include "internal/ctx_internal.h"
#include "internal/internal.h"

/** @brief Register a cleanup function to run on panic.
 *
 * The function will be executed by csilk_ctx_defer_free() when recovery
 * catches a panic.  Allocated in arena memory so it is cleaned up with
 * the request context after the response is sent.
 *
 * @param c   The request context.
 * @param fn  Cleanup function (e.g. close an fd, release a mutex).
 * @param arg User data passed to @p fn.
 * @return 0 if registered, -1 if context/arena/fn is invalid. */
int
csilk_ctx_defer(csilk_ctx_t* c, void (*fn)(void*), void* arg)
{
    if (!c || !fn || !c->arena) {
        return -1;
    }

    csilk_defer_item_t* item = csilk_arena_alloc(c->arena, sizeof(csilk_defer_item_t));
    if (!item) {
        return -1;
    }

    item->fn = fn;
    item->arg = arg;
    item->next = c->defer_head;
    c->defer_head = item;

    return 0;
}

/** @brief Execute all registered deferred cleanups in reverse order.
 *
 * Called by the recovery handler after catching a panic.  Walks the
 * deferred item linked list (LIFO — most recently registered first) and
 * invokes each cleanup function.
 *
 * The list is detached before callbacks run, so a cleanup that re-enters
 * csilk_ctx_defer_free() cannot double-invoke the remaining items, and
 * cleanups registered during the sweep are executed by a follow-up pass.
 * The pass count is bounded so a callback that always re-registers itself
 * cannot spin forever.
 *
 * @param c The request context. */
void
csilk_ctx_defer_free(csilk_ctx_t* c)
{
    if (!c) {
        return;
    }

    for (int pass = 0; pass < 8; pass++) {
        csilk_defer_item_t* item = c->defer_head;
        if (!item) {
            return;
        }
        c->defer_head = NULL;

        while (item) {
            csilk_defer_item_t* next = item->next;
            if (item->fn) {
                item->fn(item->arg);
            }
            item = next;
        }
    }

    /* Pathological re-registration: drop the remainder instead of looping. */
    c->defer_head = NULL;
}
