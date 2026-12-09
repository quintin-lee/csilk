/**
 * @file router.c
 * @brief Router implementation: node management, route registration, and public API.
 *
 * SIMD segment extraction and trie matching live in router_trie.c
 * (SIMD kernel in router_simd.c).
 *
 * @copyright MIT License
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/plugin_spi.h"
#include "runtime/router/router_internal.h"
#include "internal/ctx_internal.h"
#include "internal/srv_internal.h"
#include "internal/internal.h"

/**
 * @brief Allocate and initialize a router trie node.
 * @param[in] segment Node segment string (validated non-NULL); copied.
 * @param[in] type    Node type (static/param/wildcard).
 * @return A newly allocated node, or NULL on allocation/strdup failure.
 */
csilk_router_node_t*
node_new(const char* segment, csilk_node_type_t type)
{
    csilk_router_node_t* node = calloc(1, sizeof(csilk_router_node_t));
    if (!node) {
        CSILK_LOG_E("Router: failed to allocate memory for router node");
        return NULL;
    }
    node->segment = strdup(segment);
    if (!node->segment) {
        CSILK_LOG_E("Router: failed to duplicate segment string '%s'", segment);
        free(node);
        return NULL;
    }
    node->segment_len = strlen(node->segment);
    node->type = type;
    node->children_cap = CSILK_ROUTER_INLINE_CHILDREN;
    node->children_count = 0;
    node->static_first = NULL; /* Lazily allocated on first static-child insertion */
    node->overflow_children = NULL;
    CSILK_LOG_T("Router: allocated new node (segment: '%s', type: %d)", segment, type);
    return node;
}

static inline int
node_cmp_key(csilk_node_type_t type, const char* segment, const csilk_router_node_t* node)
{
    if (type != node->type) {
        return (type < node->type) ? -1 : 1;
    }
    return strcmp(segment, node->segment);
}

static int
node_find_child(const csilk_router_node_t* parent,
                csilk_node_type_t          type,
                const char*                segment,
                int*                       out_insert_pos)
{
    csilk_router_node_t** children = node_children(parent);
    int                   low = 0;
    int                   high = parent->children_count - 1;

    while (low <= high) {
        int mid = low + (high - low) / 2;
        int cmp = node_cmp_key(type, segment, children[mid]);
        if (cmp == 0) {
            if (out_insert_pos) {
                *out_insert_pos = mid;
            }
            return mid;
        }
        if (cmp < 0) {
            high = mid - 1;
        } else {
            low = mid + 1;
        }
    }

    if (out_insert_pos) {
        *out_insert_pos = low;
    }
    return -1;
}

static int
node_add_child(csilk_router_node_t* parent, csilk_router_node_t* child, int insert_pos)
{
    if (!parent || !child || insert_pos < 0 || insert_pos > (int)parent->children_count) {
        return -1;
    }

    if (parent->children_count >= parent->children_cap) {
        uint16_t new_cap = (uint16_t)(parent->children_cap * 2);
        if (new_cap < 16) {
            new_cap = 16;
        }
        csilk_router_node_t** new_arr = malloc(sizeof(csilk_router_node_t*) * new_cap);
        if (!new_arr) {
            return -1;
        }
        csilk_router_node_t** old_arr = node_children(parent);
        memcpy(new_arr, old_arr, sizeof(csilk_router_node_t*) * parent->children_count);
        if (parent->overflow_children) {
            free(parent->overflow_children);
        }
        parent->overflow_children = new_arr;
        parent->children_cap = new_cap;
    }

    csilk_router_node_t** children = node_children(parent);
    if (parent->children_count > insert_pos) {
        memmove(&children[insert_pos + 1],
                &children[insert_pos],
                sizeof(csilk_router_node_t*) * (size_t)(parent->children_count - insert_pos));
    }
    children[insert_pos] = child;
    parent->children_count++;
    if (child->type == CSILK_NODE_STATIC && child->segment_len > 0) {
        /* Lazily allocate the 256-entry static_first lookup table on first
         * static-child insertion.  Saves 512 B per node for parameter-only
         * or wildcard-only subtrees. */
        if (!parent->static_first) {
            parent->static_first = (int16_t*)malloc(256 * sizeof(int16_t));
            if (parent->static_first) {
                for (size_t i = 0; i < 256; i++) {
                    parent->static_first[i] = -1;
                }
            }
        }
        if (parent->static_first) {
            unsigned char first = (unsigned char)child->segment[0];
            for (int i = 0; i < 256; i++) {
                if (parent->static_first[i] >= insert_pos) {
                    parent->static_first[i]++;
                }
            }
            if (parent->static_first[first] < 0) {
                parent->static_first[first] = (int16_t)insert_pos;
            }
        }
    }
    return 0;
}

/**
 * @brief Recursively free a router node and all its resources.
 * @param[in] node Node to free (no-op if NULL).
 * @note Frees the segment, every method-handler chain, and all child nodes.
 */
void
node_free(csilk_router_node_t* node)
{
    if (!node) {
        return;
    }
    CSILK_LOG_T("Router: freeing node (segment: '%s', type: %d)", node->segment, node->type);
    free(node->segment);
    csilk_method_handler_t* mh = node->handlers;
    while (mh) {
        csilk_method_handler_t* next = mh->next;
        free(mh->method);
        free(mh->raw_handlers);
        free(mh->handlers);
        free(mh->path);
        free(mh);
        mh = next;
    }
    csilk_router_node_t** children = node_children(node);
    for (int i = 0; i < node->children_count; i++) {
        node_free(children[i]);
    }
    if (node->overflow_children) {
        free(node->overflow_children);
        node->overflow_children = NULL;
    }
    free(node->static_first);
    free(node);
}

/**
 * @brief Create a new, empty router with a root node.
 * @return A newly allocated router, or NULL on allocation failure.
 */
csilk_router_t*
csilk_router_new()
{
    csilk_router_t* r = calloc(1, sizeof(csilk_router_t));
    if (!r) {
        return NULL;
    }
    r->root = node_new("", CSILK_NODE_STATIC);
    if (!r->root) {
        free(r);
        return NULL;
    }
    r->global_middleware_count = 0;
    r->route_count = 0;
    return r;
}

/**
 * @brief Recursively compile handler chains on all method handlers under a trie node.
 */
static int
node_compile_handlers(csilk_router_node_t*   node,
                      const csilk_handler_t* global_mws,
                      size_t                 global_count)
{
    if (!node) {
        return 0;
    }
    csilk_method_handler_t* mh = node->handlers;
    while (mh) {
        if (global_count > SIZE_MAX - mh->raw_handler_count ||
            global_count + mh->raw_handler_count > (SIZE_MAX / sizeof(csilk_handler_t)) - 1) {
            CSILK_LOG_E("Router: compiled handler chain size overflow");
            return -1;
        }
        size_t           total = global_count + mh->raw_handler_count;
        csilk_handler_t* compiled = malloc(sizeof(csilk_handler_t) * (total + 1));
        if (!compiled) {
            CSILK_LOG_E("Router: failed to allocate compiled handler chain (count=%zu)", total);
            return -1;
        }
        if (global_count > 0 && global_mws) {
            memcpy(compiled, global_mws, sizeof(csilk_handler_t) * global_count);
        }
        if (mh->raw_handler_count > 0 && mh->raw_handlers) {
            memcpy(compiled + global_count,
                   mh->raw_handlers,
                   sizeof(csilk_handler_t) * mh->raw_handler_count);
        }
        compiled[total] = NULL;
        free(mh->handlers);
        mh->handlers = compiled;
        mh->handler_count = total;
        mh = mh->next;
    }
    csilk_router_node_t** children = node_children(node);
    for (int i = 0; i < node->children_count; i++) {
        if (node_compile_handlers(children[i], global_mws, global_count) != 0) {
            return -1;
        }
    }
    return 0;
}

/**
 * @brief Compile/finalize handler chains for all routes in the router by prepending
 *        global middlewares.
 */
int
csilk_router_compile(csilk_router_t* r, const csilk_handler_t* global_mws, size_t count)
{
    if (!r || (count > 0 && !global_mws)) {
        CSILK_LOG_E("Router: invalid arguments to csilk_router_compile (r=%p, global_mws=%p, "
                    "count=%zu)",
                    (void*)r,
                    (const void*)global_mws,
                    count);
        return -1;
    }
    if (count > (SIZE_MAX / sizeof(csilk_handler_t)) - 1) {
        CSILK_LOG_E("Router: global middleware count overflow (%zu)", count);
        return -1;
    }

    csilk_handler_t* new_mws = NULL;
    if (count > 0) {
        new_mws = malloc(sizeof(csilk_handler_t) * count);
        if (!new_mws) {
            CSILK_LOG_E("Router: failed to allocate global middleware array (count=%zu)", count);
            return -1;
        }
        memcpy(new_mws, global_mws, sizeof(csilk_handler_t) * count);
    }

    if (node_compile_handlers(r->root, new_mws, count) != 0) {
        free(new_mws);
        return -1;
    }

    free(r->global_middlewares);
    r->global_middlewares = new_mws;
    r->global_middleware_count = count;
    r->global_middleware_cap = count;
    return 0;
}

/**
 * @brief Free a router and its entire trie.
 * @param[in] r Router to free (no-op if NULL).
 */
void
csilk_router_free(csilk_router_t* r)
{
    if (!r) {
        return;
    }
    const csilk_openapi_ops_t* ops =
        (const csilk_openapi_ops_t*)csilk_plugin_get_capability(CSILK_CAP_OPENAPI_OPS);
    if (ops && ops->invalidate_cache) {
        ops->invalidate_cache(r);
    }
    node_free(r->root);
    free(r->global_middlewares);
    free(r);
}

/**
 * @brief Recursively collect all registered routes into a JSON array.
 * @param[in] node  Current trie node to walk.
 * @param[in] routes JSON array that each route object is appended to.
 * @note For every method-handler at the node, appends an object with method,
 *       path, input/output types, summary, and description; then recurses into
 *       children.
 */
static void
node_collect_routes(csilk_router_node_t* node, csilk_json_t* routes)
{
    if (!node) {
        return;
    }

    csilk_method_handler_t* mh = node->handlers;
    while (mh) {
        csilk_json_t* route = csilk_json_object();
        if (route) {
            csilk_json_add_string(route, "method", mh->method);
            csilk_json_add_string(route, "path", mh->path ? mh->path : "");
            csilk_json_add_string(route, "input_type", mh->input_type ? mh->input_type : "");
            csilk_json_add_string(route, "output_type", mh->output_type ? mh->output_type : "");
            csilk_json_add_string(route, "summary", mh->summary ? mh->summary : "");
            csilk_json_add_string(route, "description", mh->description ? mh->description : "");
            csilk_json_array_append(routes, route);
        }
        mh = mh->next;
    }

    csilk_router_node_t** children = node_children(node);
    for (int i = 0; i < node->children_count; i++) {
        node_collect_routes(children[i], routes);
    }
}

/**
 * @brief Collect all routes of a router as a JSON array.
 * @param[in] r Router to inspect (validated non-NULL with a root).
 * @return A newly allocated JSON array of route objects, or NULL on error.
 */
csilk_json_t*
csilk_router_collect_routes(csilk_router_t* r)
{
    if (!r || !r->root) {
        return NULL;
    }
    csilk_json_t* array = csilk_json_array();
    if (!array) {
        return NULL;
    }
    node_collect_routes(r->root, array);
    return array;
}

/**
 * @brief Register a route with a method, path, and full handler metadata.
 * @param[in] r              Router to register on (validated non-NULL).
 * @param[in] method         HTTP method string (validated non-NULL).
 * @param[in] path           Route path with ':' params and '*' wildcards (validated non-NULL).
 * @param[in] handlers       NULL-terminated handler array (validated non-NULL).
 * @param[in] handler_count  Number of handlers in the array.
 * @param[in] path_pattern   Pattern string recorded for the route (may be NULL).
 * @param[in] input_type     OpenAPI input type (may be NULL).
 * @param[in] output_type    OpenAPI output type (may be NULL).
 * @param[in] summary        OpenAPI summary (may be NULL).
 * @param[in] description    OpenAPI description (may be NULL).
 * @param[in] perm_required  Required permission string (may be NULL).
 * @param[in] perm_resource  Permission resource string (may be NULL).
 * @return 0 on success, -1 on invalid args or allocation failure, 0 (ignored)
 *         if an identical method+path is already registered.
 * @note Walks/creates trie nodes per path segment (static/param/wildcard),
 *       appends a method-handler entry, and stops at a wildcard segment.
 */
int
router_add_full(csilk_router_t*  r,
                const char*      method,
                const char*      path,
                csilk_handler_t* handlers,
                size_t           handler_count,
                const char*      path_pattern,
                const char*      input_type,
                const char*      output_type,
                const char*      summary,
                const char*      description,
                const char*      perm_required,
                const char*      perm_resource)
{
    if (!r || !r->root || !method || !path || !handlers) {
        return -1;
    }
    csilk_router_node_t* curr = r->root;
    const char*          p = path;
    const char*          seg;
    size_t               len;

    while ((seg = get_next_segment(&p, &len)) != NULL) {
        csilk_node_type_t type = CSILK_NODE_STATIC;
        const char*       seg_name_start = seg;
        size_t            seg_name_len = len;

        if (seg[0] == ':') {
            type = CSILK_NODE_PARAM;
            seg_name_start = seg + 1;
            seg_name_len = len - 1;
        } else if (seg[0] == '*') {
            type = CSILK_NODE_WILDCARD;
            seg_name_start = seg + 1;
            seg_name_len = len - 1;
        }

        char* seg_name = malloc(seg_name_len + 1);
        if (!seg_name) {
            CSILK_LOG_E("Router: failed to allocate memory for segment name '%.*s'",
                        (int)seg_name_len,
                        seg_name_start);
            return -1;
        }
        memcpy(seg_name, seg_name_start, seg_name_len);
        seg_name[seg_name_len] = '\0';

        int                  insert_pos = 0;
        int                  found_idx = node_find_child(curr, type, seg_name, &insert_pos);
        csilk_router_node_t* found = (found_idx >= 0) ? node_children(curr)[found_idx] : NULL;

        if (!found) {
            found = node_new(seg_name, type);
            if (found) {
                if (node_add_child(curr, found, insert_pos) != 0) {

                    node_free(found);
                    found = NULL;
                    CSILK_LOG_E("Router: failed to add child node for segment '%s'", seg_name);
                } else {
                    CSILK_LOG_D("Router: inserted new node '%s' (type: %d) at "
                                "index %d under node '%s'",
                                seg_name,
                                type,
                                insert_pos,
                                curr->segment[0] ? curr->segment : "/");
                }
            } else {
                CSILK_LOG_E("Router: failed to allocate new route node for segment "
                            "'%s' in path '%s'",
                            seg_name,
                            path);
            }
        } else {
            CSILK_LOG_T("Router: matched existing node '%s' (type: %d) under node '%s'",
                        seg_name,
                        type,
                        curr->segment[0] ? curr->segment : "/");
        }
        free(seg_name);

        if (!found) {
            return -1;
        }
        curr = found;
        if (type == CSILK_NODE_WILDCARD) {
            CSILK_LOG_T("Router: stopping segment processing at wildcard node '%s'", curr->segment);
            break;
        }
    }

    csilk_method_handler_t* mh = curr->handlers;
    while (mh) {
        if (strcmp(mh->method, method) == 0) {
            CSILK_LOG_W("Router: duplicate route registration ignored: %s %s", method, path);
            return 0;
        }
        mh = mh->next;
    }

    mh = malloc(sizeof(csilk_method_handler_t));
    if (mh) {
        mh->method = strdup(method);
        if (!mh->method) {
            CSILK_LOG_E("Router: failed to duplicate method string for route: %s %s", method, path);
            free(mh);
            return -1;
        }

        /* 1. Store uncompiled raw route/group handlers */
        mh->raw_handlers = malloc(sizeof(csilk_handler_t) * (handler_count + 1));
        if (!mh->raw_handlers) {
            CSILK_LOG_E(
                "Router: failed to allocate raw handler array for route: %s %s", method, path);
            free(mh->method);
            free(mh);
            return -1;
        }
        memcpy(mh->raw_handlers, handlers, sizeof(csilk_handler_t) * handler_count);
        mh->raw_handlers[handler_count] = NULL;
        mh->raw_handler_count = handler_count;

        /* 2. Compile immutable handler chain (prepending any cached global middlewares) */
        if (r->global_middleware_count > SIZE_MAX - handler_count ||
            r->global_middleware_count + handler_count > (SIZE_MAX / sizeof(csilk_handler_t)) - 1) {
            CSILK_LOG_E(
                "Router: compiled handler chain size overflow for route: %s %s", method, path);
            free(mh->raw_handlers);
            free(mh->method);
            free(mh);
            return -1;
        }
        size_t total_count = r->global_middleware_count + handler_count;
        mh->handlers = malloc(sizeof(csilk_handler_t) * (total_count + 1));
        if (!mh->handlers) {
            CSILK_LOG_E(
                "Router: failed to allocate compiled handler array for route: %s %s", method, path);
            free(mh->raw_handlers);
            free(mh->method);
            free(mh);
            return -1;
        }
        if (r->global_middleware_count > 0 && r->global_middlewares) {
            memcpy(mh->handlers,
                   r->global_middlewares,
                   sizeof(csilk_handler_t) * r->global_middleware_count);
        }
        if (handler_count > 0) {
            memcpy(mh->handlers + r->global_middleware_count,
                   handlers,
                   sizeof(csilk_handler_t) * handler_count);
        }
        mh->handlers[total_count] = NULL;
        mh->handler_count = total_count;

        const char* actual_path = path_pattern ? path_pattern : path;
        mh->path = actual_path ? strdup(actual_path) : NULL;

        if (actual_path && !mh->path) {
            CSILK_LOG_E("Router: failed to duplicate path pattern for route: %s %s", method, path);
            free(mh->method);
            free(mh->raw_handlers);
            free(mh->handlers);
            free(mh);
            return -1;
        }
        mh->input_type = input_type;
        mh->output_type = output_type;
        mh->summary = summary;
        mh->description = description;
        mh->perm_required = perm_required;
        mh->perm_resource = perm_resource;
        mh->next = curr->handlers;
        curr->handlers = mh;
        r->route_count++;
        const csilk_openapi_ops_t* ops =
            (const csilk_openapi_ops_t*)csilk_plugin_get_capability(CSILK_CAP_OPENAPI_OPS);
        if (ops && ops->invalidate_cache) {
            ops->invalidate_cache(r);
        }
        CSILK_LOG_D("Router: route successfully registered: %s %s", method, path);
        return 0;
    } else {
        CSILK_LOG_E("Router: failed to allocate method handler for route: %s %s", method, path);
        return -1;
    }
}

/**
 * @brief Register a route with metadata but no permission requirement.
 * @param[in] r              Router to register on.
 * @param[in] method         HTTP method string.
 * @param[in] path           Route path.
 * @param[in] handlers       NULL-terminated handler array.
 * @param[in] handler_count  Number of handlers.
 * @param[in] path_pattern   Pattern string recorded for the route (may be NULL).
 * @param[in] input_type     OpenAPI input type (may be NULL).
 * @param[in] output_type    OpenAPI output type (may be NULL).
 * @param[in] summary        OpenAPI summary (may be NULL).
 * @param[in] description    OpenAPI description (may be NULL).
 * @return 0 on success, -1 on failure.
 * @note Thin wrapper over router_add_full with perm fields set to NULL.
 */
int
csilk_router_add_extended(csilk_router_t*  r,
                          const char*      method,
                          const char*      path,
                          csilk_handler_t* handlers,
                          size_t           handler_count,
                          const char*      path_pattern,
                          const char*      input_type,
                          const char*      output_type,
                          const char*      summary,
                          const char*      description)
{
    return router_add_full(r,
                           method,
                           path,
                           handlers,
                           handler_count,
                           path_pattern,
                           input_type,
                           output_type,
                           summary,
                           description,
                           NULL,
                           NULL);
}

/**
 * @brief Register a simple route (method + path + handlers).
 * @param[in] r              Router to register on.
 * @param[in] method         HTTP method string.
 * @param[in] path           Route path (also used as the pattern).
 * @param[in] handlers       NULL-terminated handler array.
 * @param[in] handler_count  Number of handlers.
 * @return 0 on success, -1 on failure.
 * @note Thin wrapper over csilk_router_add_extended with no metadata.
 */
int
csilk_router_add(csilk_router_t*  r,
                 const char*      method,
                 const char*      path,
                 csilk_handler_t* handlers,
                 size_t           handler_count)
{
    return csilk_router_add_extended(
        r, method, path, handlers, handler_count, path, NULL, NULL, NULL, NULL);
}

/**
 * @brief Register a route that requires a permission.
 * @param[in] r              Router to register on.
 * @param[in] method         HTTP method string.
 * @param[in] path           Route path (also used as the pattern).
 * @param[in] handlers       NULL-terminated handler array.
 * @param[in] handler_count  Number of handlers.
 * @param[in] perm_required  Required permission string.
 * @param[in] perm_resource  Permission resource string.
 * @return 0 on success, -1 on failure.
 * @note Thin wrapper over router_add_full carrying permission fields.
 */
int
csilk_router_add_perm(csilk_router_t*  r,
                      const char*      method,
                      const char*      path,
                      csilk_handler_t* handlers,
                      size_t           handler_count,
                      const char*      perm_required,
                      const char*      perm_resource)
{
    return router_add_full(r,
                           method,
                           path,
                           handlers,
                           handler_count,
                           path,
                           NULL,
                           NULL,
                           NULL,
                           NULL,
                           perm_required,
                           perm_resource);
}

/**
 * @brief Register a fully-described route that also requires a permission.
 * @param[in] r              Router to register on.
 * @param[in] method         HTTP method string.
 * @param[in] path           Route path.
 * @param[in] handlers       NULL-terminated handler array.
 * @param[in] handler_count  Number of handlers.
 * @param[in] path_pattern   Pattern string recorded for the route (may be NULL).
 * @param[in] input_type     OpenAPI input type (may be NULL).
 * @param[in] output_type    OpenAPI output type (may be NULL).
 * @param[in] summary        OpenAPI summary (may be NULL).
 * @param[in] description    OpenAPI description (may be NULL).
 * @param[in] perm_required  Required permission string.
 * @param[in] perm_resource  Permission resource string.
 * @return 0 on success, -1 on failure.
 * @note Full wrapper over router_add_full including permission fields.
 */
int
csilk_router_add_extended_perm(csilk_router_t*  r,
                               const char*      method,
                               const char*      path,
                               csilk_handler_t* handlers,
                               size_t           handler_count,
                               const char*      path_pattern,
                               const char*      input_type,
                               const char*      output_type,
                               const char*      summary,
                               const char*      description,
                               const char*      perm_required,
                               const char*      perm_resource)
{
    return router_add_full(r,
                           method,
                           path,
                           handlers,
                           handler_count,
                           path_pattern,
                           input_type,
                           output_type,
                           summary,
                           description,
                           perm_required,
                           perm_resource);
}

/**
 * @brief Match a method+path against the router trie, returning handlers.
 * @param[in] r      Router to query (validated non-NULL with a root).
 * @param[in] method HTTP method string (validated non-NULL).
 * @param[in] path   Request path (validated non-NULL).
 * @return The matched handler array, or NULL if no route matches.
 * @note Does not capture path parameters into a context.
 */
csilk_handler_t*
csilk_router_match(const csilk_router_t* r, const char* method, const char* path)
{
    if (!r || !r->root || !method || !path) {
        return NULL;
    }
    return match_node(r->root, method, path, NULL, NULL);
}

/**
 * @brief Match a request context's method+path against the router.
 * @param[in] r Router to query (validated non-NULL with a root).
 * @param[in] c Request context providing method/path; on match its handlers,
 *             handler_index, current_handler, and params are populated.
 * @return 1 if a route matched, 0 otherwise or on invalid arguments.
 * @note Resets c->params_count, performs trie matching (capturing path params
 *       into c), and stores the resolved handler chain and method handler.
 */
int
csilk_router_match_ctx(csilk_router_t* r, csilk_ctx_t* c)
{
    if (!r || !c || !r->root || !c->request.method || !c->request.path) {
        CSILK_LOG_W("Invalid match parameters: router=%p, ctx=%p", (void*)r, (void*)c);
        return 0;
    }
    c->params_count = 0;
    csilk_method_handler_t* mh = NULL;
    CSILK_LOG_T("Attempting to match route for request: %s %s", c->request.method, c->request.path);
    csilk_handler_t* handlers = match_node(r->root, c->request.method, c->request.path, c, &mh);
    if (handlers) {
        c->handlers = handlers;
        c->handler_count = mh ? mh->handler_count : 0;
        c->handler_index = -1;
        c->current_handler = mh;

        CSILK_LOG_D("Route successfully matched: %s %s (pattern: %s)",
                    c->request.method,
                    c->request.path,
                    (mh && mh->path) ? mh->path : "unknown");
        return 1;
    }
    CSILK_LOG_D("Route not matched: %s %s", c->request.method, c->request.path);
    return 0;
}
