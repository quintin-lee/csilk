/**
 * @file ext_registry.c
 * @brief Unified internal name -> value/vtable extension registry.
 * @copyright MIT License
 */

#include "core/internal/ext_registry.h"

#include <stdlib.h>
#include <string.h>

#include "csilk/core/sync.h"

typedef struct {
    const void*       scope;
    char*             ns;
    char*             name;
    const void*       value;
    void*             user_data;
    csilk_ext_dtor_fn dtor;
} ext_entry_t;

struct csilk_ext_registry_s {
    csilk_mutex_t mutex;
    ext_entry_t*  items;
    size_t        count;
    size_t        capacity;
};

typedef struct {
    char*       name;
    const void* value;
    void*       user_data;
} ext_snap_item_t;

static csilk_ext_registry_t* g_ext_registry = NULL;
static csilk_once_t          g_ext_registry_once = CSILK_ONCE_INIT;

static void
ext_registry_global_cleanup(void)
{
    if (g_ext_registry) {
        _csilk_ext_registry_free(g_ext_registry);
        g_ext_registry = NULL;
    }
}

static void
ext_registry_global_init(void)
{
    g_ext_registry = _csilk_ext_registry_new();
    if (g_ext_registry) {
        atexit(ext_registry_global_cleanup);
    }
}

static void
ext_free_entry_strings(ext_entry_t* e)
{
    free(e->ns);
    free(e->name);
}

static int
ext_find_index_locked(const csilk_ext_registry_t* reg,
                      const void*                 scope,
                      const char*                 ns,
                      const char*                 name)
{
    for (size_t i = 0; i < reg->count; i++) {
        if (reg->items[i].scope == scope && strcmp(reg->items[i].ns, ns) == 0 &&
            strcmp(reg->items[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

csilk_ext_registry_t*
_csilk_ext_registry_new(void)
{
    csilk_ext_registry_t* reg = calloc(1, sizeof(csilk_ext_registry_t));
    if (!reg) {
        return NULL;
    }
    csilk_mutex_init(&reg->mutex);
    return reg;
}

void
_csilk_ext_registry_free(csilk_ext_registry_t* reg)
{
    if (!reg) {
        return;
    }

    csilk_mutex_lock(&reg->mutex);
    ext_entry_t* items = reg->items;
    size_t       count = reg->count;
    reg->items = NULL;
    reg->count = 0;
    reg->capacity = 0;
    csilk_mutex_unlock(&reg->mutex);

    for (size_t i = 0; i < count; i++) {
        if (items[i].dtor) {
            items[i].dtor(items[i].value, items[i].user_data);
        }
        ext_free_entry_strings(&items[i]);
    }
    free(items);
    csilk_mutex_destroy(&reg->mutex);
    free(reg);
}

csilk_ext_registry_t*
_csilk_ext_registry_global(void)
{
    csilk_once(&g_ext_registry_once, ext_registry_global_init);
    return g_ext_registry;
}

int
_csilk_ext_registry_register(csilk_ext_registry_t* reg,
                             const void*           scope,
                             const char*           ns,
                             const char*           name,
                             const void*           value,
                             void*                 user_data,
                             csilk_ext_dtor_fn     dtor,
                             bool                  overwrite)
{
    if (!reg || !ns || !ns[0] || !name || !name[0]) {
        return -1;
    }

    const void*       old_value = NULL;
    void*             old_user_data = NULL;
    csilk_ext_dtor_fn old_dtor = NULL;

    csilk_mutex_lock(&reg->mutex);
    int idx = ext_find_index_locked(reg, scope, ns, name);
    if (idx >= 0) {
        if (!overwrite) {
            csilk_mutex_unlock(&reg->mutex);
            return -1;
        }
        ext_entry_t* existing = &reg->items[idx];
        if (existing->dtor && (existing->value != value || existing->user_data != user_data)) {
            old_dtor = existing->dtor;
            old_value = existing->value;
            old_user_data = existing->user_data;
        }
        existing->value = value;
        existing->user_data = user_data;
        existing->dtor = dtor;
        csilk_mutex_unlock(&reg->mutex);

        if (old_dtor) {
            old_dtor(old_value, old_user_data);
        }
        return 0;
    }

    if (reg->count >= reg->capacity) {
        size_t       new_cap = reg->capacity == 0 ? 16U : reg->capacity * 2U;
        ext_entry_t* grown = realloc(reg->items, new_cap * sizeof(ext_entry_t));
        if (!grown) {
            csilk_mutex_unlock(&reg->mutex);
            return -1;
        }
        reg->items = grown;
        reg->capacity = new_cap;
    }

    char* ns_copy = strdup(ns);
    char* name_copy = strdup(name);
    if (!ns_copy || !name_copy) {
        free(ns_copy);
        free(name_copy);
        csilk_mutex_unlock(&reg->mutex);
        return -1;
    }

    reg->items[reg->count++] = (ext_entry_t){
        .scope = scope,
        .ns = ns_copy,
        .name = name_copy,
        .value = value,
        .user_data = user_data,
        .dtor = dtor,
    };
    csilk_mutex_unlock(&reg->mutex);
    return 0;
}

int
_csilk_ext_registry_get(csilk_ext_registry_t* reg,
                        const void*           scope,
                        const char*           ns,
                        const char*           name,
                        const void**          out_value,
                        void**                out_user_data)
{
    if (!reg || !ns || !ns[0] || !name || !name[0]) {
        return -1;
    }

    csilk_mutex_lock(&reg->mutex);
    int idx = ext_find_index_locked(reg, scope, ns, name);
    if (idx < 0) {
        csilk_mutex_unlock(&reg->mutex);
        return -1;
    }
    if (out_value) {
        *out_value = reg->items[idx].value;
    }
    if (out_user_data) {
        *out_user_data = reg->items[idx].user_data;
    }
    csilk_mutex_unlock(&reg->mutex);
    return 0;
}

int
_csilk_ext_registry_read(csilk_ext_registry_t* reg,
                         const void*           scope,
                         const char*           ns,
                         const char*           name,
                         csilk_ext_read_fn     reader,
                         void*                 ctx)
{
    if (!reg || !ns || !ns[0] || !name || !name[0] || !reader) {
        return -1;
    }

    csilk_mutex_lock(&reg->mutex);
    int idx = ext_find_index_locked(reg, scope, ns, name);
    if (idx < 0) {
        csilk_mutex_unlock(&reg->mutex);
        return -1;
    }
    int rc = reader(reg->items[idx].value, reg->items[idx].user_data, ctx);
    csilk_mutex_unlock(&reg->mutex);
    return rc;
}

int
_csilk_ext_registry_unregister(csilk_ext_registry_t* reg,
                               const void*           scope,
                               const char*           ns,
                               const char*           name)
{
    if (!reg || !ns || !ns[0] || !name || !name[0]) {
        return -1;
    }

    csilk_mutex_lock(&reg->mutex);
    int idx = ext_find_index_locked(reg, scope, ns, name);
    if (idx < 0) {
        csilk_mutex_unlock(&reg->mutex);
        return -1;
    }

    ext_entry_t removed = reg->items[idx];
    size_t      uidx = (size_t)idx;
    if (uidx + 1 < reg->count) {
        memmove(&reg->items[uidx],
                &reg->items[uidx + 1],
                (reg->count - uidx - 1U) * sizeof(ext_entry_t));
    }
    reg->count--;
    csilk_mutex_unlock(&reg->mutex);

    if (removed.dtor) {
        removed.dtor(removed.value, removed.user_data);
    }
    ext_free_entry_strings(&removed);
    return 0;
}

void
_csilk_ext_registry_clear_scope(csilk_ext_registry_t* reg, const void* scope)
{
    if (!reg) {
        return;
    }

    csilk_mutex_lock(&reg->mutex);
    size_t match_count = 0;
    for (size_t i = 0; i < reg->count; i++) {
        if (reg->items[i].scope == scope) {
            match_count++;
        }
    }
    if (match_count == 0) {
        csilk_mutex_unlock(&reg->mutex);
        return;
    }

    ext_entry_t* removed = malloc(match_count * sizeof(ext_entry_t));
    if (!removed) {
        /* Fallback: destroy in-place if OOM */
        size_t w = 0;
        for (size_t i = 0; i < reg->count; i++) {
            if (reg->items[i].scope == scope) {
                ext_free_entry_strings(&reg->items[i]);
            } else {
                if (w != i) {
                    reg->items[w] = reg->items[i];
                }
                w++;
            }
        }
        reg->count = w;
        csilk_mutex_unlock(&reg->mutex);
        return;
    }

    size_t r = 0;
    size_t w = 0;
    for (size_t i = 0; i < reg->count; i++) {
        if (reg->items[i].scope == scope) {
            removed[r++] = reg->items[i];
        } else {
            if (w != i) {
                reg->items[w] = reg->items[i];
            }
            w++;
        }
    }
    reg->count = w;
    csilk_mutex_unlock(&reg->mutex);

    for (size_t i = 0; i < r; i++) {
        if (removed[i].dtor) {
            removed[i].dtor(removed[i].value, removed[i].user_data);
        }
        ext_free_entry_strings(&removed[i]);
    }
    free(removed);
}

void
_csilk_ext_registry_foreach(csilk_ext_registry_t* reg,
                            const void*           scope,
                            const char*           ns,
                            csilk_ext_visit_fn    visitor,
                            void*                 ctx)
{
    if (!reg || !ns || !ns[0] || !visitor) {
        return;
    }

    csilk_mutex_lock(&reg->mutex);
    size_t match_count = 0;
    for (size_t i = 0; i < reg->count; i++) {
        if (reg->items[i].scope == scope && strcmp(reg->items[i].ns, ns) == 0) {
            match_count++;
        }
    }
    if (match_count == 0) {
        csilk_mutex_unlock(&reg->mutex);
        return;
    }

    ext_snap_item_t* snap = calloc(match_count, sizeof(ext_snap_item_t));
    if (!snap) {
        csilk_mutex_unlock(&reg->mutex);
        return;
    }

    size_t idx = 0;
    for (size_t i = 0; i < reg->count && idx < match_count; i++) {
        if (reg->items[i].scope == scope && strcmp(reg->items[i].ns, ns) == 0) {
            snap[idx].name = strdup(reg->items[i].name);
            snap[idx].value = reg->items[i].value;
            snap[idx].user_data = reg->items[i].user_data;
            idx++;
        }
    }
    csilk_mutex_unlock(&reg->mutex);

    for (size_t i = 0; i < idx; i++) {
        if (snap[i].name) {
            visitor(snap[i].name, snap[i].value, snap[i].user_data, ctx);
        }
        free(snap[i].name);
    }
    free(snap);
}

size_t
_csilk_ext_registry_count(csilk_ext_registry_t* reg, const void* scope, const char* ns)
{
    if (!reg || !ns || !ns[0]) {
        return 0;
    }
    csilk_mutex_lock(&reg->mutex);
    size_t count = 0;
    for (size_t i = 0; i < reg->count; i++) {
        if (reg->items[i].scope == scope && strcmp(reg->items[i].ns, ns) == 0) {
            count++;
        }
    }
    csilk_mutex_unlock(&reg->mutex);
    return count;
}
