/**
 * @file recovery.c
 * @brief Panic recovery middleware implementation.
 * @copyright MIT License
 */

#include <stdio.h>
#include <stdlib.h>

#include "internal/ctx_internal.h"
#include "internal/internal.h"

/**
 * @brief Panic recovery middleware — catches panics and returns 500.
 *
 * Calls csilk_next(). If any downstream handler triggers csilk_panic(),
 * the context is marked as panicked, and this middleware performs deferred
 * cleanups and returns a 500 status.
 *
 * @param c  The request context.
 */
void
csilk_recovery_handler(csilk_ctx_t* c)
{
    CSILK_LOG_T("Recovery: executing handler chain");
    csilk_next(c);
    if (c->panicked) {
        /* Panic path: a downstream handler called csilk_panic().
           Execute deferred cleanups to release heap memory, file
           descriptors, and mutexes, then send a generic 500. */
        CSILK_LOG_W("Recovery: panic recovered in request handler! Executing deferred cleanups.");
        csilk_ctx_defer_free(c);
        csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "Internal Server Error");
    }
}

/**
 * @brief Trigger a panic (safely aborts context and sets panicked flag).
 *
 * Marks the context as panicked and aborted, which makes every subsequent
 * csilk_next() a no-op.  Deferred cleanups are intentionally NOT run here:
 * csilk_panic returns to its caller (there is no stack unwind), so frames
 * above it may still touch resources registered as deferred cleanups.
 * Releasing them now would hand those frames freed memory.  The recovery
 * middleware runs the deferred list once the whole chain has unwound, and
 * csilk_ctx_cleanup() covers panics without a recovery middleware.
 *
 * @param c  The request context.
 */
void
csilk_panic(csilk_ctx_t* c)
{
    if (!c) {
        CSILK_LOG_F("Recovery: fatal - csilk_panic called with null context.");
        exit(1);
    }
    CSILK_LOG_W("Recovery: triggering panic (safe error propagation)");
    c->panicked = 1;
    csilk_abort(c);
}
