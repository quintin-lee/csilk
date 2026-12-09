/**
 * @file server_rcu.c
 * @brief Router RCU (Read-Copy-Update) management — hot reload safe access.
 *
 * Implements the RCU router mechanism: thread-local slot acquisition,
 * epoch-based reader tracking, retired router reclamation, and the
 * csilk_server_set_router* family. Called exclusively by lifecycle and
 * http1_parse paths; declared via srv_internal.h.
 *
 * @copyright MIT License
 */

#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "csilk/core/platform.h"

#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "csilk/core/sync.h"
#include "csilk/core/server/hot_reload.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"

#define CSILK_RCU_GEN_BUCKETS 256
static csilk_reload_mgr_t* g_rcu_active_buckets[CSILK_RCU_GEN_BUCKETS] = {NULL};
static csilk_mutex_t       g_rcu_registry_mutex;
static csilk_once_t        g_rcu_registry_once = CSILK_ONCE_INIT;
static _Atomic(uint64_t)   g_rcu_server_gen_seq = 1;

typedef struct {
    csilk_rcu_slot_t*   slot;
    csilk_reload_mgr_t* mgr;
    uint64_t            server_gen;
} csilk_tls_rcu_entry_t;

enum { CSILK_TLS_RCU_INLINE_SLOTS = 8 };

typedef struct {
    csilk_tls_rcu_entry_t  inline_entries[CSILK_TLS_RCU_INLINE_SLOTS];
    csilk_tls_rcu_entry_t* entries;
    size_t                 count;
    size_t                 capacity;
    size_t                 last_idx;
} csilk_tls_rcu_cache_t;

static _Thread_local csilk_tls_rcu_cache_t g_tls_rcu = {0};
static csilk_key_t                         g_rcu_tls_key;
static csilk_once_t                        g_rcu_tls_once = CSILK_ONCE_INIT;
enum { CSILK_RCU_DEFAULT_TEARDOWN_TIMEOUT_MS = 5000 };
static _Atomic(uint32_t) g_rcu_teardown_timeout_ms = CSILK_RCU_DEFAULT_TEARDOWN_TIMEOUT_MS;

/** @brief Get the server's active radix-tree router atomically. */
csilk_router_t*
csilk_server_get_router(csilk_server_t* server)
{
    return server ? atomic_load_explicit(&server->router, memory_order_acquire) : NULL;
}

static void
rcu_init_registry_mutex(void)
{
    csilk_mutex_init(&g_rcu_registry_mutex);
}

static inline void
ensure_rcu_registry_init(void)
{
    csilk_once(&g_rcu_registry_once, rcu_init_registry_mutex);
}

static void
rcu_registry_insert_locked(csilk_reload_mgr_t* mgr, uint64_t gen)
{
    size_t              bucket = (size_t)(gen & (CSILK_RCU_GEN_BUCKETS - 1));
    csilk_reload_mgr_t* head = g_rcu_active_buckets[bucket];
    mgr->reg_prev = NULL;
    mgr->reg_next = head;
    if (head) {
        head->reg_prev = mgr;
    }
    g_rcu_active_buckets[bucket] = mgr;
}

static void
rcu_registry_remove_locked(csilk_reload_mgr_t* mgr, uint64_t gen)
{
    size_t bucket = (size_t)(gen & (CSILK_RCU_GEN_BUCKETS - 1));
    if (mgr->reg_prev) {
        mgr->reg_prev->reg_next = mgr->reg_next;
    } else if (g_rcu_active_buckets[bucket] == mgr) {
        g_rcu_active_buckets[bucket] = mgr->reg_next;
    }
    if (mgr->reg_next) {
        mgr->reg_next->reg_prev = mgr->reg_prev;
    }
    mgr->reg_prev = NULL;
    mgr->reg_next = NULL;
}

static bool
rcu_registry_contains_locked(csilk_reload_mgr_t* mgr, uint64_t gen)
{
    size_t              bucket = (size_t)(gen & (CSILK_RCU_GEN_BUCKETS - 1));
    csilk_reload_mgr_t* cur = g_rcu_active_buckets[bucket];
    while (cur) {
        if (cur == mgr && atomic_load_explicit(&cur->server_gen, memory_order_relaxed) == gen) {
            return true;
        }
        cur = cur->reg_next;
    }
    return false;
}

static inline csilk_tls_rcu_entry_t*
tls_rcu_entries(void)
{
    return g_tls_rcu.entries ? g_tls_rcu.entries : g_tls_rcu.inline_entries;
}

static inline size_t
tls_rcu_capacity(void)
{
    return g_tls_rcu.entries ? g_tls_rcu.capacity : CSILK_TLS_RCU_INLINE_SLOTS;
}

static void
tls_rcu_cache_prune_dead(void)
{
    if (g_tls_rcu.count == 0) {
        return;
    }
    ensure_rcu_registry_init();
    csilk_mutex_lock(&g_rcu_registry_mutex);
    csilk_tls_rcu_entry_t* entries = tls_rcu_entries();
    size_t                 i = 0;
    while (i < g_tls_rcu.count) {
        csilk_tls_rcu_entry_t* e = &entries[i];
        if (e->server_gen == 0 || e->mgr == NULL || e->slot == NULL ||
            !rcu_registry_contains_locked(e->mgr, e->server_gen)) {
            entries[i] = entries[--g_tls_rcu.count];
            continue;
        }
        i++;
    }
    csilk_mutex_unlock(&g_rcu_registry_mutex);

    if (g_tls_rcu.count == 0 && g_tls_rcu.entries != NULL) {
        free(g_tls_rcu.entries);
        g_tls_rcu.entries = NULL;
        g_tls_rcu.capacity = 0;
        g_tls_rcu.last_idx = 0;
    } else if (g_tls_rcu.last_idx >= g_tls_rcu.count) {
        g_tls_rcu.last_idx = 0;
    }
}

static void
tls_rcu_cache_put(csilk_reload_mgr_t* mgr, uint64_t gen, csilk_rcu_slot_t* slot)
{
    if (!mgr || gen == 0 || !slot) {
        return;
    }
    csilk_tls_rcu_entry_t* entries = tls_rcu_entries();
    for (size_t i = 0; i < g_tls_rcu.count; i++) {
        if (entries[i].mgr == mgr) {
            entries[i].slot = slot;
            entries[i].server_gen = gen;
            g_tls_rcu.last_idx = i;
            return;
        }
    }

    if (g_tls_rcu.count >= tls_rcu_capacity()) {
        tls_rcu_cache_prune_dead();
        entries = tls_rcu_entries();
        for (size_t i = 0; i < g_tls_rcu.count; i++) {
            if (entries[i].mgr == mgr) {
                entries[i].slot = slot;
                entries[i].server_gen = gen;
                g_tls_rcu.last_idx = i;
                return;
            }
        }
    }

    if (g_tls_rcu.count >= tls_rcu_capacity()) {
        size_t                 cap = tls_rcu_capacity();
        size_t                 new_cap = cap * 2;
        csilk_tls_rcu_entry_t* new_entries = NULL;
        if (g_tls_rcu.entries == NULL) {
            new_entries = malloc(sizeof(csilk_tls_rcu_entry_t) * new_cap);
            if (!new_entries) {
                return;
            }
            memcpy(new_entries,
                   g_tls_rcu.inline_entries,
                   sizeof(csilk_tls_rcu_entry_t) * g_tls_rcu.count);
        } else {
            new_entries = realloc(g_tls_rcu.entries, sizeof(csilk_tls_rcu_entry_t) * new_cap);
            if (!new_entries) {
                return;
            }
        }
        g_tls_rcu.entries = new_entries;
        g_tls_rcu.capacity = new_cap;
        entries = new_entries;
    }

    size_t idx = g_tls_rcu.count++;
    entries[idx].slot = slot;
    entries[idx].mgr = mgr;
    entries[idx].server_gen = gen;
    g_tls_rcu.last_idx = idx;
}

static void
tls_rcu_cache_remove(csilk_reload_mgr_t* mgr)
{
    if (!mgr || g_tls_rcu.count == 0) {
        return;
    }
    csilk_tls_rcu_entry_t* entries = tls_rcu_entries();
    size_t                 i = 0;
    while (i < g_tls_rcu.count) {
        if (entries[i].mgr == mgr) {
            entries[i] = entries[--g_tls_rcu.count];
            continue;
        }
        i++;
    }
    if (g_tls_rcu.count == 0 && g_tls_rcu.entries != NULL) {
        free(g_tls_rcu.entries);
        g_tls_rcu.entries = NULL;
        g_tls_rcu.capacity = 0;
        g_tls_rcu.last_idx = 0;
    } else if (g_tls_rcu.last_idx >= g_tls_rcu.count) {
        g_tls_rcu.last_idx = 0;
    }
}

static void
rcu_thread_exit_destructor(void* val)
{
    (void)val;

    /* Hold registry mutex across lookup and slot cleanup so _csilk_reload_mgr_free()
     * cannot unregister and free `server` while we touch `slot` (prevents TOCTOU UAF). */
    if (g_tls_rcu.count > 0) {
        ensure_rcu_registry_init();
        csilk_mutex_lock(&g_rcu_registry_mutex);
        csilk_tls_rcu_entry_t* entries = tls_rcu_entries();
        for (size_t i = 0; i < g_tls_rcu.count; i++) {
            uint64_t            gen = entries[i].server_gen;
            csilk_reload_mgr_t* mgr = entries[i].mgr;
            csilk_rcu_slot_t*   slot = entries[i].slot;
            if (gen != 0 && mgr != NULL && slot != NULL && rcu_registry_contains_locked(mgr, gen)) {
                atomic_store_explicit(&slot->active_epoch, 0, memory_order_release);
                atomic_store_explicit(&slot->nesting_depth, 0, memory_order_relaxed);
                atomic_store_explicit(&slot->owner_tid, 0, memory_order_release);
            }
        }
        csilk_mutex_unlock(&g_rcu_registry_mutex);
    }
    free(g_tls_rcu.entries);
    memset(&g_tls_rcu, 0, sizeof(g_tls_rcu));
}

static void
rcu_init_tls_key(void)
{
    csilk_key_create(&g_rcu_tls_key, rcu_thread_exit_destructor);
}

static inline void
ensure_rcu_tls_registered(void)
{
    csilk_once(&g_rcu_tls_once, rcu_init_tls_key);
    if (!csilk_key_get(g_rcu_tls_key)) {
        csilk_key_set(g_rcu_tls_key, (void*)1);
    }
}

CSILK_INTERNAL void
_csilk_reload_mgr_init(csilk_server_t* server)
{
    if (!server) {
        return;
    }
    csilk_reload_mgr_t* mgr = &server->reload_mgr;
    atomic_init(&mgr->global_epoch, 1);
    atomic_init(&mgr->reclaim_lock, 0);
    atomic_init(&mgr->retired_count, 0);
    atomic_init(&mgr->retired_head, NULL);
    atomic_init(&mgr->overflow_head, NULL);

    uint64_t gen = atomic_fetch_add_explicit(&g_rcu_server_gen_seq, 1, memory_order_relaxed);
    if (gen == 0) {
        gen = atomic_fetch_add_explicit(&g_rcu_server_gen_seq, 1, memory_order_relaxed);
    }
    atomic_init(&mgr->server_gen, gen);
    mgr->reg_prev = NULL;
    mgr->reg_next = NULL;

    for (size_t i = 0; i < CSILK_RELOAD_MAX_READERS; i++) {
        atomic_init(&mgr->reader_slots[i].active_epoch, 0);
        atomic_init(&mgr->reader_slots[i].owner_tid, 0);
        atomic_init(&mgr->reader_slots[i].nesting_depth, 0);
        atomic_init(&mgr->reader_slots[i].next_overflow, NULL);
        mgr->reader_slots[i].owner_mgr = mgr;
        mgr->reader_slots[i].server_gen = gen;
        mgr->reader_slots[i].is_dynamic = false;
    }

    ensure_rcu_registry_init();
    csilk_mutex_lock(&g_rcu_registry_mutex);
    rcu_registry_insert_locked(mgr, gen);
    mgr->server_gen_active = true;
    csilk_mutex_unlock(&g_rcu_registry_mutex);
}

static csilk_rcu_slot_t*
acquire_rcu_slot_slow(csilk_reload_mgr_t* mgr)
{
    ensure_rcu_tls_registered();

    uintptr_t my_tid = (uintptr_t)csilk_thread_self();
    if (my_tid == 0) {
        my_tid = 1;
    }

    static_assert((CSILK_RELOAD_MAX_READERS & (CSILK_RELOAD_MAX_READERS - 1)) == 0,
                  "CSILK_RELOAD_MAX_READERS must be a power of 2");
    /* Mix tid bits (OS thread handles are often page-aligned) and step by
     * coprime stride 3 (192 B apart) to avoid L1/L2 false sharing and spatial
     * adjacent-line prefetcher contention across worker cores. */
    uint64_t mixed = (uint64_t)my_tid;
    mixed = ((mixed >> 4) ^ (mixed >> 12)) * 2654435761ULL;
    size_t start = (size_t)mixed & (CSILK_RELOAD_MAX_READERS - 1);

    uint64_t mgr_gen = atomic_load_explicit(&mgr->server_gen, memory_order_acquire);
    if (mgr_gen == 0) {
        return NULL;
    }

    /* 1. Fast path: check if this thread already owns a static slot */
    for (size_t i = 0; i < CSILK_RELOAD_MAX_READERS; i++) {
        size_t idx = (start + i * 3) & (CSILK_RELOAD_MAX_READERS - 1);
        if (atomic_load_explicit(&mgr->reader_slots[idx].owner_tid, memory_order_relaxed) ==
            my_tid) {
            csilk_rcu_slot_t* s = &mgr->reader_slots[idx];
            s->owner_mgr = mgr;
            s->server_gen = mgr_gen;
            s->is_dynamic = false;
            tls_rcu_cache_put(mgr, mgr_gen, s);
            return s;
        }
    }

    /* 2. Slow path: claim an unused static slot */
    for (size_t i = 0; i < CSILK_RELOAD_MAX_READERS; i++) {
        size_t    idx = (start + i * 3) & (CSILK_RELOAD_MAX_READERS - 1);
        uintptr_t expected = 0;
        if (atomic_compare_exchange_strong_explicit(&mgr->reader_slots[idx].owner_tid,
                                                    &expected,
                                                    my_tid,
                                                    memory_order_acq_rel,
                                                    memory_order_relaxed)) {
            csilk_rcu_slot_t* s = &mgr->reader_slots[idx];
            atomic_store_explicit(&s->active_epoch, 0, memory_order_relaxed);
            atomic_store_explicit(&s->nesting_depth, 0, memory_order_relaxed);
            s->owner_mgr = mgr;
            s->server_gen = mgr_gen;
            s->is_dynamic = false;
            tls_rcu_cache_put(mgr, mgr_gen, s);
            return s;
        }
    }

    /* 3. Static slots saturated (>256 concurrent readers): check dynamic overflow slots */
    csilk_rcu_slot_t* cur_ov = atomic_load_explicit(&mgr->overflow_head, memory_order_acquire);
    while (cur_ov) {
        if (atomic_load_explicit(&cur_ov->owner_tid, memory_order_relaxed) == my_tid) {
            cur_ov->owner_mgr = mgr;
            cur_ov->server_gen = mgr_gen;
            tls_rcu_cache_put(mgr, mgr_gen, cur_ov);
            return cur_ov;
        }
        uintptr_t exp = 0;
        if (atomic_compare_exchange_strong_explicit(
                &cur_ov->owner_tid, &exp, my_tid, memory_order_acq_rel, memory_order_relaxed)) {
            atomic_store_explicit(&cur_ov->active_epoch, 0, memory_order_relaxed);
            atomic_store_explicit(&cur_ov->nesting_depth, 0, memory_order_relaxed);
            cur_ov->owner_mgr = mgr;
            cur_ov->server_gen = mgr_gen;
            tls_rcu_cache_put(mgr, mgr_gen, cur_ov);
            return cur_ov;
        }
        cur_ov = atomic_load_explicit(&cur_ov->next_overflow, memory_order_acquire);
    }

    /* 4. Allocate a dedicated new dynamic overflow slot */
    csilk_rcu_slot_t* new_slot = calloc(1, sizeof(csilk_rcu_slot_t));
    if (!new_slot) {
        return NULL;
    }
    atomic_init(&new_slot->active_epoch, 0);
    atomic_init(&new_slot->owner_tid, my_tid);
    atomic_init(&new_slot->nesting_depth, 0);
    atomic_init(&new_slot->next_overflow, NULL);
    new_slot->owner_mgr = mgr;
    new_slot->server_gen = mgr_gen;
    new_slot->is_dynamic = true;

    csilk_rcu_slot_t* old_head = atomic_load_explicit(&mgr->overflow_head, memory_order_relaxed);
    do {
        atomic_store_explicit(&new_slot->next_overflow, old_head, memory_order_relaxed);
    } while (!atomic_compare_exchange_weak_explicit(
        &mgr->overflow_head, &old_head, new_slot, memory_order_release, memory_order_relaxed));

    tls_rcu_cache_put(mgr, mgr_gen, new_slot);
    return new_slot;
}

static inline csilk_rcu_slot_t*
acquire_rcu_slot(csilk_reload_mgr_t* mgr)
{
    uint64_t mgr_gen = atomic_load_explicit(&mgr->server_gen, memory_order_acquire);
    if (__builtin_expect(mgr_gen == 0, 0)) {
        return NULL;
    }
    if (__builtin_expect(g_tls_rcu.count > 0, 1)) {
        csilk_tls_rcu_entry_t* entries = tls_rcu_entries();
        csilk_tls_rcu_entry_t* mru = &entries[g_tls_rcu.last_idx];
        if (__builtin_expect(mru->mgr == mgr && mru->server_gen == mgr_gen && mru->slot != NULL,
                             1)) {
            return mru->slot;
        }
        for (size_t i = 0; i < g_tls_rcu.count; i++) {
            if (entries[i].mgr == mgr && entries[i].server_gen == mgr_gen &&
                entries[i].slot != NULL) {
                g_tls_rcu.last_idx = i;
                return entries[i].slot;
            }
        }
    }
    return acquire_rcu_slot_slow(mgr);
}

csilk_router_t*
csilk_server_router_acquire(csilk_server_t* server, csilk_rcu_token_t* token)
{
    if (!server) {
        if (token) {
            token->active = 0;
            token->slot = NULL;
            token->epoch = 0;
        }
        return NULL;
    }

    csilk_reload_mgr_t* mgr = &server->reload_mgr;
    csilk_rcu_slot_t*   slot = acquire_rcu_slot(mgr);
    if (!slot) {
        if (token) {
            token->active = 0;
            token->slot = NULL;
            token->epoch = 0;
        }
        return atomic_load_explicit(&server->router, memory_order_acquire);
    }

    uint32_t depth = atomic_load_explicit(&slot->nesting_depth, memory_order_relaxed);
    atomic_store_explicit(&slot->nesting_depth, depth + 1, memory_order_relaxed);
    uint64_t epoch = 0;
    if (depth == 0) {
        epoch = atomic_load_explicit(&mgr->global_epoch, memory_order_acquire);
        atomic_store_explicit(&slot->active_epoch, epoch, memory_order_release);
        atomic_thread_fence(memory_order_seq_cst);
    } else {
        epoch = atomic_load_explicit(&slot->active_epoch, memory_order_relaxed);
    }

    if (token) {
#ifndef NDEBUG
        if (token->active) {
            CSILK_LOG_E(
                "RCU: csilk_server_router_acquire() called on a token already marked "
                "active — possible missing csilk_server_router_release() before re-acquire");
        }
#endif
        token->slot = slot;
        token->epoch = epoch;
        token->active = 1;
    }

    return atomic_load_explicit(&server->router, memory_order_acquire);
}

void
csilk_server_router_release(csilk_server_t* server, csilk_rcu_token_t* token)
{
    if (!token || !token->slot) {
        return;
    }
    if (!token->active) {
#ifndef NDEBUG
        CSILK_LOG_E("RCU: csilk_server_router_release() called on a token that is not active "
                    "— possible release without a matching acquire()");
#endif
        /* Still clear the slot to avoid leaving it stuck. */
        token->slot = NULL;
        token->epoch = 0;
        return;
    }
    (void)server;
    csilk_rcu_slot_t* slot = (csilk_rcu_slot_t*)token->slot;
    token->active = 0;
    token->slot = NULL;
    token->epoch = 0;

    uint32_t depth = atomic_load_explicit(&slot->nesting_depth, memory_order_relaxed);
    if (depth > 0) {
        atomic_store_explicit(&slot->nesting_depth, depth - 1, memory_order_relaxed);
    }
    if (depth <= 1) {
        atomic_store_explicit(&slot->active_epoch, 0, memory_order_release);
    }
}

CSILK_INTERNAL void
_csilk_reload_try_reclaim(csilk_server_t* server)
{
    if (!server) {
        return;
    }
    csilk_reload_mgr_t* mgr = &server->reload_mgr;

    uint32_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(
            &mgr->reclaim_lock, &expected, 1, memory_order_acquire, memory_order_relaxed)) {
        return; /* Another thread is currently performing reclamation */
    }

    uint64_t current_epoch = atomic_load_explicit(&mgr->global_epoch, memory_order_acquire);
    uint64_t min_active_epoch = UINT64_MAX;
    bool     has_active_readers = false;

    /* Scan static reader slots */
    for (size_t i = 0; i < CSILK_RELOAD_MAX_READERS; i++) {
        uint64_t r_epoch =
            atomic_load_explicit(&mgr->reader_slots[i].active_epoch, memory_order_acquire);
        if (r_epoch != 0) {
            has_active_readers = true;
            if (r_epoch < min_active_epoch) {
                min_active_epoch = r_epoch;
            }
        }
    }

    /* Scan dynamic overflow slots */
    csilk_rcu_slot_t* ov = atomic_load_explicit(&mgr->overflow_head, memory_order_acquire);
    while (ov) {
        uint64_t r_epoch = atomic_load_explicit(&ov->active_epoch, memory_order_acquire);
        if (r_epoch != 0) {
            has_active_readers = true;
            if (r_epoch < min_active_epoch) {
                min_active_epoch = r_epoch;
            }
        }
        ov = atomic_load_explicit(&ov->next_overflow, memory_order_acquire);
    }

    if (!has_active_readers) {
        min_active_epoch = current_epoch + 2;
    }

    csilk_retired_router_t* list =
        atomic_exchange_explicit(&mgr->retired_head, NULL, memory_order_acq_rel);
    csilk_retired_router_t* retain_head = NULL;

    while (list) {
        csilk_retired_router_t* next =
            atomic_load_explicit(&list->retired_next, memory_order_relaxed);
        if (list->retired_epoch < min_active_epoch) {
            /* Safe to free: no active reader can reach this router or dynamic library */
            if (list->router) {
                csilk_router_free(list->router);
            }
            if (list->dl_handle) {
                csilk_dlclose(list->dl_handle);
            }
            if (list->tmp_path) {
                csilk_unlink(list->tmp_path);
                free(list->tmp_path);
            }
            free(list);
            /* Publishers increment retired_count without taking the reclaim
             * lock, so track reclamation by decrementing rather than storing
             * an absolute count (which would clobber concurrent increments). */
            atomic_fetch_sub_explicit(&mgr->retired_count, 1, memory_order_relaxed);
        } else {
            atomic_store_explicit(&list->retired_next, retain_head, memory_order_relaxed);
            retain_head = list;
        }
        list = next;
    }

    if (retain_head) {
        csilk_retired_router_t* tail = retain_head;
        while (atomic_load_explicit(&tail->retired_next, memory_order_relaxed) != NULL) {
            tail = atomic_load_explicit(&tail->retired_next, memory_order_relaxed);
        }
        csilk_retired_router_t* cur_retired =
            atomic_load_explicit(&mgr->retired_head, memory_order_relaxed);
        do {
            atomic_store_explicit(&tail->retired_next, cur_retired, memory_order_relaxed);
        } while (!atomic_compare_exchange_weak_explicit(&mgr->retired_head,
                                                        &cur_retired,
                                                        retain_head,
                                                        memory_order_release,
                                                        memory_order_relaxed));
    }

    atomic_store_explicit(&mgr->reclaim_lock, 0, memory_order_release);
}

/* Shared core: advance epoch, enqueue a retired record, trigger reclaim.
 * Caller must hold server->config_mutex. */
static void
_csilk_publish_retired(csilk_server_t* server,
                       csilk_router_t* old_router,
                       void*           dl_handle,
                       const char*     tmp_path)
{
    csilk_reload_mgr_t* mgr = &server->reload_mgr;

    /* Monotonically advance global reload epoch */
    uint64_t retired_epoch = atomic_fetch_add_explicit(&mgr->global_epoch, 1, memory_order_acq_rel);

    if (old_router || dl_handle || tmp_path) {
        csilk_retired_router_t* rec = calloc(1, sizeof(csilk_retired_router_t));
        if (rec) {
            rec->router = old_router;
            rec->dl_handle = dl_handle;
            rec->tmp_path = tmp_path ? strdup(tmp_path) : NULL;
            rec->retired_epoch = retired_epoch;
            atomic_init(&rec->retired_next, NULL);

            csilk_retired_router_t* old_head =
                atomic_load_explicit(&mgr->retired_head, memory_order_relaxed);
            do {
                atomic_store_explicit(&rec->retired_next, old_head, memory_order_relaxed);
            } while (!atomic_compare_exchange_weak_explicit(
                &mgr->retired_head, &old_head, rec, memory_order_release, memory_order_relaxed));

            atomic_fetch_add_explicit(&mgr->retired_count, 1, memory_order_relaxed);
        }
    }

    /* Opportunistic non-blocking reclamation */
    _csilk_reload_try_reclaim(server);
}

void
csilk_server_set_router_full(csilk_server_t* server,
                             csilk_router_t* router,
                             void*           dl_handle,
                             const char*     tmp_path)
{
    if (!server || !router) {
        return;
    }

    csilk_mutex_lock(&server->config_mutex);

    if (server->middleware_count > 0 &&
        csilk_router_compile(router, server->middlewares, (size_t)server->middleware_count) != 0) {
        CSILK_LOG_E("RCU: failed to compile new router with %d global middlewares; keeping active "
                    "router",
                    server->middleware_count);
        _csilk_publish_retired(server, router, dl_handle, tmp_path);
        csilk_mutex_unlock(&server->config_mutex);
        return;
    }

    /* Atomically swap new router into place */
    csilk_router_t* old_router =
        atomic_exchange_explicit(&server->router, router, memory_order_acq_rel);

    _csilk_publish_retired(server, old_router, dl_handle, tmp_path);

    csilk_mutex_unlock(&server->config_mutex);
}

void
csilk_server_set_router_ex(csilk_server_t* server, csilk_router_t* router, void* dl_handle)
{
    csilk_server_set_router_full(server, router, dl_handle, NULL);
}

void
csilk_server_set_router(csilk_server_t* server, csilk_router_t* router)
{
    csilk_server_set_router_full(server, router, NULL, NULL);
}

int
csilk_hot_update(csilk_server_t* server, const csilk_hot_update_bundle_t* bundle)
{
    if (!server || !bundle) {
        return -1;
    }

    if (!bundle->router && !bundle->wasm_handle && !bundle->config) {
        return -1;
    }

    csilk_mutex_lock(&server->config_mutex);

    if (bundle->router && server->middleware_count > 0 &&
        csilk_router_compile(
            bundle->router, server->middlewares, (size_t)server->middleware_count) != 0) {
        csilk_mutex_unlock(&server->config_mutex);
        CSILK_LOG_E("RCU: failed to compile hot-update router with %d global middlewares",
                    server->middleware_count);
        return -1;
    }

    csilk_router_t* old_router = NULL;
    if (bundle->router) {
        old_router =
            atomic_exchange_explicit(&server->router, bundle->router, memory_order_acq_rel);
    }

    if (bundle->config) {
        server->config = *bundle->config;
        if (server->config.idle_timeout_ms > 0) {
            atomic_store_explicit(&server->runtime_config.idle_timeout_ms,
                                  server->config.idle_timeout_ms,
                                  memory_order_relaxed);
        }
        if (server->config.read_timeout_ms > 0) {
            atomic_store_explicit(&server->runtime_config.read_timeout_ms,
                                  server->config.read_timeout_ms,
                                  memory_order_relaxed);
        }
        if (server->config.write_timeout_ms > 0) {
            atomic_store_explicit(&server->runtime_config.write_timeout_ms,
                                  server->config.write_timeout_ms,
                                  memory_order_relaxed);
        }
        if (server->config.request_timeout_ms > 0) {
            atomic_store_explicit(&server->runtime_config.request_timeout_ms,
                                  server->config.request_timeout_ms,
                                  memory_order_relaxed);
        }
        if (server->config.max_connections > 0) {
            atomic_store_explicit(
                &server->max_connections, server->config.max_connections, memory_order_relaxed);
        }
    }

    _csilk_publish_retired(server, old_router, bundle->wasm_handle, bundle->tmp_wasm_path);

    csilk_mutex_unlock(&server->config_mutex);
    return 0;
}

void
csilk_server_wait_grace_period(csilk_server_t* server)
{
    if (!server) {
        return;
    }
    csilk_reload_mgr_t* mgr = &server->reload_mgr;
    uint64_t target_epoch = atomic_load_explicit(&mgr->global_epoch, memory_order_acquire);

    while (1) {
        bool all_done = true;
        for (size_t i = 0; i < CSILK_RELOAD_MAX_READERS; i++) {
            uint64_t r_epoch =
                atomic_load_explicit(&mgr->reader_slots[i].active_epoch, memory_order_acquire);
            if (r_epoch != 0 && r_epoch <= target_epoch) {
                all_done = false;
                break;
            }
        }
        if (all_done) {
            csilk_rcu_slot_t* ov = atomic_load_explicit(&mgr->overflow_head, memory_order_acquire);
            while (ov) {
                uint64_t r_epoch = atomic_load_explicit(&ov->active_epoch, memory_order_acquire);
                if (r_epoch != 0 && r_epoch <= target_epoch) {
                    all_done = false;
                    break;
                }
                ov = atomic_load_explicit(&ov->next_overflow, memory_order_acquire);
            }
        }
        if (all_done) {
            break;
        }
        csilk_thread_yield();
        csilk_sleep_ms(1); /* 1 ms */
    }

    _csilk_reload_try_reclaim(server);
    /* All reader slots are idle past target_epoch: arrays retired by hook
     * CoW updates can now be freed without an inline grace wait. */
    _csilk_hooks_reclaim_retired(server);
}

CSILK_INTERNAL void
_csilk_rcu_set_teardown_timeout_ms(uint32_t timeout_ms)
{
    atomic_store_explicit(&g_rcu_teardown_timeout_ms,
                          timeout_ms > 0 ? timeout_ms : CSILK_RCU_DEFAULT_TEARDOWN_TIMEOUT_MS,
                          memory_order_relaxed);
}

static bool
rcu_wait_slot_idle(csilk_rcu_slot_t* slot)
{
    for (int i = 0; i < 1000; i++) {
        if (atomic_load_explicit(&slot->active_epoch, memory_order_acquire) == 0) {
            return true;
        }
        csilk_thread_yield();
    }
    uint32_t timeout_ms = atomic_load_explicit(&g_rcu_teardown_timeout_ms, memory_order_relaxed);
    for (uint32_t i = 0; i < timeout_ms; i++) {
        if (atomic_load_explicit(&slot->active_epoch, memory_order_acquire) == 0) {
            return true;
        }
        csilk_sleep_ms(1); /* 1 ms; bounded wait under heavy load / TSAN */
    }
    uint64_t stuck_epoch = atomic_load_explicit(&slot->active_epoch, memory_order_acquire);
    if (stuck_epoch == 0) {
        return true;
    }
    CSILK_LOG_E("RCU: teardown timed out waiting for active reader (epoch=%llu) — "
                "possible missing csilk_server_router_release()",
                (unsigned long long)stuck_epoch);
    return false;
}

/*
 * Teardown RCU/EBR reclamation for server->reload_mgr.
 *
 * Precondition: no caller (worker or external thread) may hold an active
 * csilk_rcu_token_t across csilk_server_free(), because static reader_slots[]
 * are embedded directly inside server->reload_mgr and are freed with `server`.
 * Normal shutdown joins all worker threads beforehand (clearing their slots via
 * rcu_thread_exit_destructor).
 *
 * Leak-over-UAF trade-off: if any reader slot remains active after the bounded
 * wait (e.g. a leaked token or stalled external reader), any stuck dynamic
 * overflow slots and retired entries with retired_epoch >= min_stuck_epoch
 * (router, dl_handle, tmp_path, and the record itself) are linked back onto
 * mgr->overflow_head / mgr->retired_head and skipped. When called from
 * csilk_server_free(), there is NO second reclamation pass before free(server)
 * — those pinned entries are intentionally leaked permanently rather than
 * risking UAF or dlclose()-ing code still referenced by a stuck reader.
 * Linking them back keeps the retained state intact when unit tests invoke
 * _csilk_reload_mgr_free() directly before freeing the server.
 */
CSILK_INTERNAL void
_csilk_reload_mgr_free(csilk_server_t* server)
{
    if (!server) {
        return;
    }
    csilk_reload_mgr_t* mgr = &server->reload_mgr;
    uint64_t            gen = atomic_load_explicit(&mgr->server_gen, memory_order_acquire);
    if (gen != 0) {
        ensure_rcu_registry_init();
        csilk_mutex_lock(&g_rcu_registry_mutex);
        if (mgr->server_gen_active) {
            rcu_registry_remove_locked(mgr, gen);
            mgr->server_gen_active = false;
        }
        /* Invalidate server_gen before draining/freeing slots so new readers
         * cannot attach to this teardown-in-progress manager. */
        atomic_store_explicit(&mgr->server_gen, 0, memory_order_release);
        csilk_mutex_unlock(&g_rcu_registry_mutex);
    }

    /* Invalidate calling thread's cached TLS entry if it refers to this server */
    tls_rcu_cache_remove(mgr);

    bool     any_stuck = false;
    uint64_t min_stuck_epoch = UINT64_MAX;

    /* Wait for all static readers to exit (bounded to avoid hang on leaked token) */
    for (size_t i = 0; i < CSILK_RELOAD_MAX_READERS; i++) {
        if (rcu_wait_slot_idle(&mgr->reader_slots[i])) {
            atomic_store_explicit(&mgr->reader_slots[i].owner_tid, 0, memory_order_relaxed);
        } else {
            any_stuck = true;
            uint64_t ep =
                atomic_load_explicit(&mgr->reader_slots[i].active_epoch, memory_order_acquire);
            if (ep != 0 && ep < min_stuck_epoch) {
                min_stuck_epoch = ep;
            }
        }
    }

    /* Wait for all overflow dynamic readers to exit. Any stuck dynamic slot is
     * linked back onto mgr->overflow_head and intentionally leaked permanently
     * on server teardown (no second pass) rather than freed under an active token. */
    csilk_rcu_slot_t* ov =
        atomic_exchange_explicit(&mgr->overflow_head, NULL, memory_order_acq_rel);
    csilk_rcu_slot_t* stuck_ov_head = NULL;
    while (ov) {
        csilk_rcu_slot_t* next = atomic_load_explicit(&ov->next_overflow, memory_order_acquire);
        if (rcu_wait_slot_idle(ov)) {
            atomic_store_explicit(&ov->owner_tid, 0, memory_order_relaxed);
            free(ov);
        } else {
            any_stuck = true;
            uint64_t ep = atomic_load_explicit(&ov->active_epoch, memory_order_acquire);
            if (ep != 0 && ep < min_stuck_epoch) {
                min_stuck_epoch = ep;
            }
            atomic_store_explicit(&ov->next_overflow, stuck_ov_head, memory_order_relaxed);
            stuck_ov_head = ov;
        }
        ov = next;
    }
    if (stuck_ov_head) {
        atomic_store_explicit(&mgr->overflow_head, stuck_ov_head, memory_order_release);
    }

    if (any_stuck) {
        CSILK_LOG_E("RCU: active reader(s) still stuck at teardown (min_epoch=%llu); skipping "
                    "reclamation of potentially referenced retired routers/handles to prevent UAF",
                    (unsigned long long)min_stuck_epoch);
    }

    /* Reclaim retired entries only when safe; skip entries >= min_stuck_epoch on
     * timeout. Re-attached entries on retain_head receive NO second reclaim pass
     * during csilk_server_free() — they are intentionally leaked permanently
     * (router, dl_handle, tmp_path, and node) rather than risking UAF. */
    csilk_retired_router_t* list =
        atomic_exchange_explicit(&mgr->retired_head, NULL, memory_order_acq_rel);
    csilk_retired_router_t* retain_head = NULL;
    while (list) {
        csilk_retired_router_t* next =
            atomic_load_explicit(&list->retired_next, memory_order_relaxed);
        if (!any_stuck || list->retired_epoch < min_stuck_epoch) {
            if (list->router) {
                csilk_router_free(list->router);
            }
            if (list->dl_handle) {
                csilk_dlclose(list->dl_handle);
            }
            if (list->tmp_path) {
                csilk_unlink(list->tmp_path);
                free(list->tmp_path);
            }
            free(list);
            atomic_fetch_sub_explicit(&mgr->retired_count, 1, memory_order_relaxed);
        } else {
            /* Intentionally retained (permanently leaked at server free) to
             * avoid freeing a router/dl_handle still pinned by a stuck reader. */
            atomic_store_explicit(&list->retired_next, retain_head, memory_order_relaxed);
            retain_head = list;
        }
        list = next;
    }
    atomic_store_explicit(&mgr->retired_head, retain_head, memory_order_release);
}
