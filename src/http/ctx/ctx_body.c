/**
 * @file ctx_body.c
 * @brief HTTP body size-class pool and request/response body ownership helpers.
 *
 * Extracted from context.c to keep the request-context lifecycle TU below the
 * structural line budget. Owns the TLS body buffer pool, the unified body
 * ownership release paths, and the body accessors.
 *
 * @copyright MIT License
 */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"

static _Thread_local csilk_body_pool_t tls_body_pool;
static csilk_key_t                     g_body_pool_key;

static inline int
csilk_body_tier_index(size_t size)
{
    if (size <= CSILK_BODY_POOL_64KB) {
        return 0;
    }
    if (size <= CSILK_BODY_POOL_128KB) {
        return 1;
    }
    if (size <= CSILK_BODY_POOL_256KB) {
        return 2;
    }
    if (size <= CSILK_BODY_POOL_512KB) {
        return 3;
    }
    if (size <= CSILK_BODY_POOL_1MB) {
        return 4;
    }
    return -1;
}

static const size_t k_body_tier_sizes[CSILK_BODY_POOL_TIER_COUNT] = {CSILK_BODY_POOL_64KB,
                                                                     CSILK_BODY_POOL_128KB,
                                                                     CSILK_BODY_POOL_256KB,
                                                                     CSILK_BODY_POOL_512KB,
                                                                     CSILK_BODY_POOL_1MB};

/** @brief Release all cached body buffers in the current thread. */
void
csilk_body_pool_cleanup(void)
{
    for (int tier = 0; tier < CSILK_BODY_POOL_TIER_COUNT; tier++) {
        while (tls_body_pool.tiers[tier].count > 0) {
            void* p = tls_body_pool.tiers[tier].buffers[--tls_body_pool.tiers[tier].count];
            free(p);
        }
    }
}

static void
body_pool_tls_destructor(void* val)
{
    (void)val;
    csilk_body_pool_cleanup();
}

static void
body_pool_init_key(void)
{
    csilk_key_create(&g_body_pool_key, body_pool_tls_destructor);
}

static inline void
body_pool_ensure_cleanup(void)
{
    static csilk_once_t once = CSILK_ONCE_INIT;
    csilk_once(&once, body_pool_init_key);
    if (csilk_key_get(g_body_pool_key) == NULL) {
        csilk_key_set(g_body_pool_key, (void*)1);
    }
}

/** @brief Allocate a buffer from the worker/TLS-local HTTP body size-class pool. */
void*
csilk_body_alloc(size_t size, size_t* out_capacity)
{
    int tier = csilk_body_tier_index(size);
    if (tier < 0) {
        CSILK_POOL_STAT_GET(CSILK_POOL_STAT_BODY_BUFFER, false);
        CSILK_POOL_STAT_ALLOC(CSILK_POOL_STAT_BODY_BUFFER);
        void* ptr = malloc(size);
        if (out_capacity) {
            *out_capacity = size;
        }
        return ptr;
    }

    size_t tier_size = k_body_tier_sizes[tier];
    if (out_capacity) {
        *out_capacity = tier_size;
    }

    if (tls_body_pool.tiers[tier].count > 0) {
        CSILK_POOL_STAT_GET(CSILK_POOL_STAT_BODY_BUFFER, true);
        return tls_body_pool.tiers[tier].buffers[--tls_body_pool.tiers[tier].count];
    }

    body_pool_ensure_cleanup();

    CSILK_POOL_STAT_GET(CSILK_POOL_STAT_BODY_BUFFER, false);
    CSILK_POOL_STAT_ALLOC(CSILK_POOL_STAT_BODY_BUFFER);
    return malloc(tier_size);
}

/** @brief Return a body buffer to the worker/TLS-local size-class pool or free it. */
void
csilk_body_free(void* ptr, size_t capacity)
{
    if (!ptr) {
        return;
    }

    int tier = csilk_body_tier_index(capacity);
    if (tier >= 0 && capacity == k_body_tier_sizes[tier]) {
        if (tls_body_pool.tiers[tier].count < CSILK_BODY_POOL_MAX_PER_TIER) {
            tls_body_pool.tiers[tier].buffers[tls_body_pool.tiers[tier].count++] = ptr;
            CSILK_POOL_STAT_RETAINED(CSILK_POOL_STAT_BODY_BUFFER, tls_body_pool.tiers[tier].count);
            return;
        }
    }

    CSILK_POOL_STAT_FREE(CSILK_POOL_STAT_BODY_BUFFER);
    free(ptr);
}

/** @brief Reallocate / grow a body buffer using the size-class pool. */
void*
csilk_body_realloc(
    void* old_ptr, size_t old_len, size_t old_capacity, size_t new_size, size_t* out_capacity)
{
    if (!old_ptr) {
        return csilk_body_alloc(new_size, out_capacity);
    }

    /* If existing buffer already satisfies the requested new_size, reuse as-is */
    if (old_capacity >= new_size) {
        if (out_capacity) {
            *out_capacity = old_capacity;
        }
        return old_ptr;
    }

    size_t new_cap = 0;
    void*  new_ptr = csilk_body_alloc(new_size, &new_cap);
    if (!new_ptr) {
        return NULL;
    }

    if (old_len > 0) {
        size_t copy_len = old_len < new_cap ? old_len : new_cap;
        memcpy(new_ptr, old_ptr, copy_len);
        if (copy_len < new_cap) {
            ((char*)new_ptr)[copy_len] = '\0';
        }
    } else if (new_cap > 0) {
        ((char*)new_ptr)[0] = '\0';
    }

    csilk_body_free(old_ptr, old_capacity);

    if (out_capacity) {
        *out_capacity = new_cap;
    }
    return new_ptr;
}

/**
 * @brief Release response body memory according to its unified ownership state.
 *
 * Safe and idempotent (can be called repeatedly without double-free).
 * Resets body pointer to NULL, length to 0, capacity to 0, and ownership to CSILK_OWN_NONE.
 */
void
csilk_response_body_release(csilk_ctx_t* c)
{
    if (!c) {
        return;
    }

    switch (c->response.body_ownership) {
    case CSILK_OWN_POOL:
        if (c->response.body && c->response.body_capacity > 0) {
            csilk_body_free((void*)c->response.body, c->response.body_capacity);
        } else if (c->response.body) {
            free((void*)c->response.body);
        }
        break;
    case CSILK_OWN_HEAP:
    case CSILK_OWN_TRANSFER:
        if (c->response.body) {
            free((void*)c->response.body);
        }
        break;
    case CSILK_OWN_NONE:
    case CSILK_OWN_BORROWED:
    case CSILK_OWN_ARENA:
    default:
        /* No manual deallocation: borrowed view or arena-reclaimed memory */
        break;
    }

    c->response.body = NULL;
    c->response.body_len = 0;
    c->response.body_capacity = 0;
    c->response.body_ownership = CSILK_OWN_NONE;
}

/**
 * @brief Release request body memory according to its unified ownership state.
 *
 * Safe and idempotent. Resets body pointer to NULL, length to 0, capacity to 0, and ownership to CSILK_OWN_NONE.
 */
void
csilk_request_body_release(csilk_ctx_t* c)
{
    if (!c) {
        return;
    }

    switch (c->request.body_ownership) {
    case CSILK_OWN_POOL:
        if (c->request.body && c->request.body_capacity > 0) {
            csilk_body_free(c->request.body, c->request.body_capacity);
        } else if (c->request.body) {
            free(c->request.body);
        }
        break;
    case CSILK_OWN_HEAP:
    case CSILK_OWN_TRANSFER:
        if (c->request.body) {
            free(c->request.body);
        }
        break;
    case CSILK_OWN_NONE:
    case CSILK_OWN_BORROWED:
    case CSILK_OWN_ARENA:
    default:
        break;
    }

    c->request.body = NULL;
    c->request.body_len = 0;
    c->request.body_capacity = 0;
    c->request.body_ownership = CSILK_OWN_NONE;
}

/** @brief Allocate a response body buffer from the size-class pool and assign it to the context. */
char*
csilk_ctx_set_response_body_pooled(csilk_ctx_t* c, size_t size)
{
    if (!c) {
        return NULL;
    }
    size_t cap = 0;
    char*  buf = (char*)csilk_body_alloc(size, &cap);
    if (!buf) {
        return NULL;
    }
    csilk_response_body_release(c);
    c->response.body = buf;
    c->response.body_len = size;
    c->response.body_capacity = cap;
    c->response.body_ownership = CSILK_OWN_POOL;
    return buf;
}

/** @brief Get the request body data and optionally its length.
 *
 * @param c       The request context.
 * @param out_len [out] If non-NULL, receives the body length in bytes.
 * @return Pointer to the raw request body, or NULL if no body or NULL context.
 * @note The returned pointer is heap-allocated and freed in
 * csilk_ctx_cleanup(). */
const char*
csilk_ctx_get_body(csilk_ctx_t* c, size_t* out_len)
{
    if (out_len) {
        *out_len = c ? c->request.body_len : 0;
    }
    return c ? c->request.body : NULL;
}

csilk_view_t
csilk_ctx_get_body_view(csilk_ctx_t* c)
{
    if (!c || !c->request.body || c->request.body_len == 0) {
        return csilk_view(NULL, 0);
    }
    return csilk_view(c->request.body, c->request.body_len);
}

const char*
csilk_ctx_get_body_str(csilk_ctx_t* c)
{
    if (!c || !c->request.body || c->request.body_len == 0) {
        return "";
    }
    if (c->arena) {
        return csilk_arena_strndup(c->arena, c->request.body, c->request.body_len);
    }
    return c->request.body;
}

/** @brief Get the length of the request body.
 *
 * @param c The request context.
 * @return Body length in bytes, or 0 if the context is NULL or body is empty.
 */
size_t
csilk_ctx_get_body_len(csilk_ctx_t* c)
{
    return c ? c->request.body_len : 0;
}

/** @brief Get the response body data and optionally its length.
 *
 * @param c       The request context.
 * @param out_len [out] If non-NULL, receives the response body length.
 * @return Pointer to the response body, or NULL if no body or NULL context.
 * @note The body may be managed (arena or heap) depending on how it was set.
 *       The caller must not free the returned pointer. */
const char*
csilk_ctx_get_response_body(csilk_ctx_t* c, size_t* out_len)
{
    if (!c) {
        if (out_len) {
            *out_len = 0;
        }
        return NULL;
    }
    if (out_len) {
        *out_len = c->response.body_len;
    }
    return c->response.body;
}

/** @brief Set the response body directly with explicit ownership semantics.
 *
 * Replaces any existing response body. If the old body was heap-managed or transferred,
 * it is freed before replacement.
 *
 * @param c         The request context.
 * @param body      Pointer to the body data (may be NULL).
 * @param len       Body length in bytes.
 * @param ownership Ownership model (CSILK_OWN_BORROWED, CSILK_OWN_ARENA, CSILK_OWN_HEAP, CSILK_OWN_TRANSFER, CSILK_OWN_SHARED).
 */
void
csilk_ctx_set_response_body_ex(csilk_ctx_t*      c,
                               const char*       body,
                               size_t            len,
                               csilk_ownership_t ownership)
{
    if (!c) {
        return;
    }
    csilk_response_body_release(c);
    c->response.body = body;
    c->response.body_len = len;
    c->response.body_capacity = 0;
    c->response.body_ownership = body ? ownership : CSILK_OWN_NONE;
}

/** @brief Legacy helper to set response body.
 *
 * @param c       The request context.
 * @param body    Pointer to the body data.
 * @param len     Body length in bytes.
 * @param managed If non-zero, treated as CSILK_OWN_HEAP, else CSILK_OWN_BORROWED.
 */
void
csilk_ctx_set_response_body(csilk_ctx_t* c, const char* body, size_t len, int managed)
{
    csilk_ctx_set_response_body_ex(c, body, len, managed ? CSILK_OWN_HEAP : CSILK_OWN_BORROWED);
}

/** @brief Query current response body ownership.
 *
 * @param c The request context.
 * @return Ownership model for the current response body.
 */
csilk_ownership_t
csilk_ctx_get_response_body_ownership(csilk_ctx_t* c)
{
    return c ? c->response.body_ownership : CSILK_OWN_NONE;
}
