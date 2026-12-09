/**
 * @file example_custom_mw.c
 * @brief Writing a custom csilk middleware.
 *
 * Demonstrates:
 *   1. Defining a middleware handler with csilk_middleware_t signature
 *   2. Using csilk_next() to pass control downstream (onion model)
 *   3. Using csilk_is_aborted() to detect early chain termination
 *   4. Registering middleware globally via csilk_app_use_mw
 *
 * Build (requires CSILK_BUILD_STABLE or CSILK_ENABLE_MIDDLEWARE=ON):
 *   cmake -B build -S . -DCMAKE_BUILD_TYPE=Release \
 *         -DCSILK_ENABLE_MIDDLEWARE=ON
 *   cmake --build build -j$(nproc)
 *   ./build/examples/middleware/example_custom_mw
 *
 * Then:
 *   curl http://localhost:8080/hi
 *   curl http://localhost:8080/abort
 *
 * @copyright MIT License
 */

#include <stdio.h>
#include <time.h>

#include "csilk/csilk.h"
#include "csilk/app/app.h"
#include "csilk/core/middleware.h"

/**
 * @brief Timing middleware — logs request duration after the handler runs.
 *
 * The "onion model": code before csilk_next() runs on the way in,
 * code after csilk_next() runs on the way out.
 *
 * @param c        The request context.
 * @param user_data Caller-supplied opaque pointer (unused here).
 */
static void
timing_middleware(csilk_ctx_t* c, void* user_data)
{
    (void)user_data;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    /* Pass control to the next handler in the chain. */
    csilk_next(c);

    /* If a downstream handler called csilk_abort(), the rest of the chain
     * is skipped but code after csilk_next() in THIS middleware still runs. */
    if (csilk_is_aborted(c)) {
        CSILK_LOG_W("[timing] %s %s -> aborted", csilk_ctx_get_method(c), csilk_ctx_get_path(c));
        return;
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;

    CSILK_LOG_I("[timing] %s %s -> %.2f ms", csilk_ctx_get_method(c), csilk_ctx_get_path(c), ms);
}

/** Simple route handler. */
static void
hi_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "hi with timing middleware");
}

/** Handler that aborts the chain — downstream handlers are skipped. */
static void
abort_handler(csilk_ctx_t* c)
{
    csilk_abort(c);
    csilk_string(c, CSILK_STATUS_OK, "this body is never sent");
}

int
main(void)
{
    csilk_app_t* app = csilk_app_new(nullptr);
    if (!app) {
        fprintf(stderr, "Failed to create app\n");
        return 1;
    }

    /* Register the timing middleware globally — it wraps every route. */
    csilk_app_use_mw(app, timing_middleware, nullptr);

    /* Register routes. */
    csilk_app_get(app, "/hi", hi_handler);
    csilk_app_get(app, "/abort", abort_handler);

    printf("csilk middleware demo listening on http://localhost:8080\n");
    fflush(stdout);

    csilk_app_run(app, 8080);

    csilk_app_free(app);
    return 0;
}
