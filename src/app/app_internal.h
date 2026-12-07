/**
 * @file app_internal.h
 * @brief Internal definition of struct csilk_app_s for cross-file use.
 *
 * Shared between app.c and app_routes.c.
 *
 * @copyright MIT License
 */

#ifndef CSILK_APP_INTERNAL_H
#define CSILK_APP_INTERNAL_H

#include "csilk/csilk.h"
#include "csilk/core/sync.h"
#include <stdatomic.h>

/** @brief Maximum number of static file routes per app. */
enum { CSILK_MAX_STATIC = 32 };

/** @brief Maximum number of route groups per app. */
enum { CSILK_MAX_GROUPS = 32 };

/** @brief Maximum number of dual-parameter middleware thunks per app (csilk#9c).
 *  Override at compile time via -DCSILK_MAX_MW_THUNKS=<N> if more slots are needed. */
#ifndef CSILK_MAX_MW_THUNKS
#define CSILK_MAX_MW_THUNKS 32
#endif

/** @brief Initial capacity for group middleware array. */
enum { CSILK_GROUP_MW_INIT_CAP = 4 };

/** @brief Route group — holds a URL prefix, middleware chain, and optional
 * parent group for nesting.
 *
 * Groups form a tree via the parent pointer. The full middleware chain
 * for any route is the concatenation of parent middleware (recursively)
 * followed by this group's middleware, followed by the route handlers.
 */
struct csilk_group_s {
    char*            prefix;
    csilk_router_t*  router;
    csilk_handler_t* middlewares;
    size_t           middleware_count;
    size_t           middleware_capacity;
    csilk_group_t*   parent;
    int              has_routes;  /**< Set when any route registered (csilk#9e). */
    int              exact_match; /**< Exact prefix match only (csilk#9e). */
};

/** @brief Internal: thunk capturing a csilk_middleware_t + user_data pair so a
 * dual-parameter middleware can be registered as a csilk_handler_t (csilk#9c). */
typedef struct {
    csilk_middleware_t fn;
    void*              user_data;
} mw_thunk_t;

/** @brief Internal: descriptor for a static file serving route mapping URL
 * prefix to filesystem directory. */
typedef struct {
    char url_prefix[128];
    char root_dir[256];
} static_route_t;

/** @brief Internal: cached route group lookup entry for fast prefix-to-group
 * mapping. */
typedef struct {
    char           prefix[128];
    csilk_group_t* group;
} cached_group_t;

/** @brief Main application structure containing config, router, server, and
 * groups.
 *
 * Lifecycle: created in csilk_app_new(), destroyed in csilk_app_free().
 * Ownership: owns everything.  The static-route table, middleware thunk
 * pool, and OpenAPI enable-flag are per-app so multiple app instances in
 * the same process do not share global state. */
struct csilk_app_s {
    csilk_config_t  config;
    csilk_router_t* router;
    csilk_server_t* server;
    csilk_group_t*  root_group;
    cached_group_t  groups[CSILK_MAX_GROUPS];
    int             group_count;

    /* ---- Per-app static-file route table (was a process-global array). ---- */
    static_route_t static_routes[CSILK_MAX_STATIC];
    int            static_n;

    /* ---- Per-app dual-parameter middleware thunk pool (was process-global). ---- */
    mw_thunk_t  mw_thunk_pool[CSILK_MAX_MW_THUNKS];
    _Atomic int mw_thunk_used;

    /* ---- Per-app OpenAPI endpoint enable flag. ---- */
    _Atomic int openapi_enabled;

    /* ---- Per-app mutex protecting the static-route table. ---- */
    csilk_mutex_t app_mutex;
};

csilk_group_t* find_or_create_group(csilk_app_t* app, const char* prefix);

#endif
