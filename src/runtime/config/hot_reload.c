/**
 * @file hot_reload.c
 * @brief Implementation of the Safe RCU / EBR Hot-Reload (Live Reload) mechanism.
 * @copyright MIT License
 */

#include "csilk/core/server/hot_reload.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "csilk/core/platform.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/server/server.h"
#include "csilk/core/sync.h"
#include <errno.h>

#define CSILK_CFG_RELOAD_EXT_KEY "csilk.config.reload_mgr"
#define CSILK_CFG_RELOAD_MAX_LISTENERS 16

typedef struct {
    csilk_config_reload_cb cb;
    void*                  user_data;
} cfg_reload_listener_t;

typedef struct {
    csilk_mutex_t         mutex;
    uint64_t              version;
    cfg_reload_listener_t listeners[CSILK_CFG_RELOAD_MAX_LISTENERS];
    size_t                listener_count;
} cfg_reload_mgr_t;

static csilk_once_t g_cfg_reload_spi_once = CSILK_ONCE_INIT;

static void*    _cfg_mgr_create(void* arg);
static void     _cfg_mgr_free(csilk_server_t* server);
static int      _cfg_apply(csilk_server_t* server, const csilk_config_t* cfg);
static int      _cfg_reload_memory(csilk_server_t* server, const char* yaml, size_t len);
static int      _cfg_reload_file(csilk_server_t* server, const char* path);
static int      _cfg_reg_listener(csilk_server_t* server, csilk_config_reload_cb cb, void* udata);
static int      _cfg_unreg_listener(csilk_server_t* server, csilk_config_reload_cb cb, void* udata);
static uint64_t _cfg_version(csilk_server_t* server);
static void     _cfg_spi_register_once_cb(void);
static void     _cfg_ensure_spi_registered(void);

static const csilk_config_reload_ops_t g_cfg_reload_ops = {
    .apply_config = _cfg_apply,
    .reload_from_memory = _cfg_reload_memory,
    .reload_from_file = _cfg_reload_file,
    .register_listener = _cfg_reg_listener,
    .unregister_listener = _cfg_unreg_listener,
    .version = _cfg_version,
};

typedef csilk_router_t* (*csilk_app_init_t)(void);

/** @brief Internal context for the hot-reload subsystem.
 *
 * Tracks the shared library handle, the watched file path, and the I/O
 * handles for filesystem events and debounce timer. Created by
 * csilk_dev_hot_reload_start() and lives for the server lifetime. */
typedef struct {
    csilk_server_t*     server;         /**< Owning server (router is swapped on reload). */
    char*               lib_path;       /**< strdup'd path to the shared library to watch. */
    char*               init_sym;       /**< strdup'd name of the factory symbol. */
    void*               dl_handle;      /**< Current loaded library handle (NULL on start). */
    char*               tmp_path;       /**< Current loaded temp file path (NULL on start). */
    csilk_io_fs_event_t fs_event;       /**< I/O filesystem watcher (libuv or io_uring). */
    csilk_io_timer_t    debounce_timer; /**< Debounce timer (100 ms). */
    int                 is_watching;    /**< 1 if filesystem watcher is active. */
    atomic_int          stopping;       /**< 1 once stop has been requested. */
    atomic_int          pending_closes; /**< Pending async handle closes before freeing ctx. */
    csilk_mutex_t       reload_mutex;   /**< Mutex ensuring serialized reload executions. */
} hot_reload_ctx_t;

static void
hot_reload_ctx_destroy(hot_reload_ctx_t* ctx)
{
    if (!ctx) {
        return;
    }
    csilk_mutex_destroy(&ctx->reload_mutex);
    free(ctx->lib_path);
    free(ctx->init_sym);
    free(ctx);
}

static void
on_hot_reload_handle_close(csilk_io_handle_t* handle)
{
    if (!handle) {
        return;
    }
    hot_reload_ctx_t* ctx = (hot_reload_ctx_t*)handle->data;
    handle->data = NULL;
    if (ctx && atomic_fetch_sub_explicit(&ctx->pending_closes, 1, memory_order_acq_rel) == 1) {
        hot_reload_ctx_destroy(ctx);
    }
}

#ifdef _WIN32
/**
 * @brief Copy a file from src to dst.
 */
static int
copy_file(const char* src, const char* dst)
{
    FILE* in = fopen(src, "rb");
    if (!in) {
        return -1;
    }
    FILE* out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }
    char buf[8192];
    int  err = 0;
    while (!feof(in) && !ferror(in)) {
        size_t n = fread(buf, 1, sizeof(buf), in);
        if (n > 0) {
            if (fwrite(buf, 1, n, out) != n) {
                err = 1;
                break;
            }
        }
    }
    if (ferror(in)) {
        err = 1;
    }
    fclose(in);
    fclose(out);

    if (err) {
        return -1;
    }

    return 0;
}
#else
/**
 * @brief Copy @p src directly into an already-open temp file descriptor and
 *        restrict permissions to owner-only (0700).
 */
static int
copy_file_to_fd(const char* src, int dst_fd)
{
    FILE* in = fopen(src, "rb");
    if (!in) {
        csilk_close_fd(dst_fd);
        return -1;
    }
    FILE* out = fdopen(dst_fd, "wb");
    if (!out) {
        fclose(in);
        csilk_close_fd(dst_fd);
        return -1;
    }
    char buf[8192];
    int  err = 0;
    while (!feof(in) && !ferror(in)) {
        size_t n = fread(buf, 1, sizeof(buf), in);
        if (n > 0) {
            if (fwrite(buf, 1, n, out) != n) {
                err = 1;
                break;
            }
        }
    }
    if (ferror(in)) {
        err = 1;
    }
    if (!err && fflush(out) != 0) {
        err = 1;
    }
    if (!err && fchmod(fileno(out), 0700) != 0) {
        err = 1;
    }
    fclose(in);
    if (fclose(out) != 0) {
        err = 1;
    }
    return err ? -1 : 0;
}
#endif

/**
 * @brief Create a uniquely named copy of the shared library to bypass dlopen caching.
 */
static int
create_temp_lib_copy(const char* src_path, char* out_path, size_t max_len)
{
#ifndef _WIN32
    snprintf(out_path, max_len, "/tmp/csilk_reload_%lu_XXXXXX", (unsigned long)getpid());
    int fd = mkstemp(out_path);
    if (fd < 0) {
        return -1;
    }
    if (copy_file_to_fd(src_path, fd) != 0) {
        csilk_unlink(out_path);
        return -1;
    }
    return 0;
#else
    char temp_dir[MAX_PATH];
    GetTempPathA(sizeof(temp_dir), temp_dir);
    snprintf(out_path,
             max_len,
             "%scsilk_reload_%lu_%d.dll",
             temp_dir,
             (unsigned long)time(NULL),
             rand());
    if (copy_file(src_path, out_path) != 0) {
        csilk_unlink(out_path);
        return -1;
    }
    return 0;
#endif
}

/**
 * @brief Load a new shared library instance and atomically swap the server's router.
 *
 * Uses RCU / EBR for safe concurrent hot reload:
 * 1. Creates a distinct temp copy of the target .so to bypass dynamic linker caching.
 * 2. dlopen()s the new library with RTLD_NOW | RTLD_LOCAL.
 * 3. Finds and executes the factory symbol to instantiate new_router.
 * 4. Calls csilk_server_set_router_full() to publish new_router atomically.
 * 5. The old router, old dl_handle, and old temp file are queued into the EBR
 *    retired list and will be reclaimed ONLY after all in-flight requests that
 *    observed the previous generation have finished.
 *
 * @return 0 on success, -1 on failure.
 */
static int
load_and_swap_router(hot_reload_ctx_t* ctx)
{
    if (!ctx) {
        return -1;
    }
    csilk_mutex_lock(&ctx->reload_mutex);

    char tmp_path[512];
    if (create_temp_lib_copy(ctx->lib_path, tmp_path, sizeof(tmp_path)) != 0) {
        CSILK_LOG_E("[Hot-Reload] Failed to create temp copy of %s", ctx->lib_path);
        csilk_mutex_unlock(&ctx->reload_mutex);
        return -1;
    }

    void*            new_handle = csilk_dlopen(tmp_path);
    csilk_app_init_t init_fn = NULL;

    if (!new_handle) {
        const char* err = csilk_dlerror();
        CSILK_LOG_E(
            "[Hot-Reload] Failed to load library: %s (%s)", tmp_path, err ? err : "unknown");
        csilk_unlink(tmp_path);
        csilk_mutex_unlock(&ctx->reload_mutex);
        return -1;
    }

    init_fn = (csilk_app_init_t)(uintptr_t)csilk_dlsym(new_handle, ctx->init_sym);
    if (!init_fn) {
        const char* dlsym_error = csilk_dlerror();
        CSILK_LOG_E("[Hot-Reload] Failed to find symbol '%s': %s",
                    ctx->init_sym,
                    dlsym_error ? dlsym_error : "NULL symbol");
        csilk_dlclose(new_handle);
        csilk_unlink(tmp_path);
        csilk_mutex_unlock(&ctx->reload_mutex);
        return -1;
    }

    csilk_router_t* new_router = init_fn();
    if (!new_router) {
        CSILK_LOG_E("[Hot-Reload] Initialization function returned NULL router");
        csilk_dlclose(new_handle);
        csilk_unlink(tmp_path);
        csilk_mutex_unlock(&ctx->reload_mutex);
        return -1;
    }

    char* new_tmp_dup = strdup(tmp_path);
    if (!new_tmp_dup) {
        CSILK_LOG_E("[Hot-Reload] OOM allocating temp path copy");
        csilk_router_free(new_router);
        csilk_dlclose(new_handle);
        csilk_unlink(tmp_path);
        csilk_mutex_unlock(&ctx->reload_mutex);
        return -1;
    }

    void* old_handle = ctx->dl_handle;
    char* old_tmp = ctx->tmp_path;

    ctx->dl_handle = new_handle;
    ctx->tmp_path = new_tmp_dup;

    /* Atomically swap router and schedule old resources for EBR grace-period reclamation */
    csilk_server_set_router_full(ctx->server, new_router, old_handle, old_tmp);
    free(old_tmp);

    CSILK_LOG_I("[Hot-Reload] Successfully published new router from %s (temp: %s)",
                ctx->lib_path,
                tmp_path);
    csilk_mutex_unlock(&ctx->reload_mutex);
    return 0;
}

/** @brief Debounce timer callback — triggers the actual reload after a quiet period. */
static void
on_debounce_timer(csilk_io_timer_t* handle)
{
    hot_reload_ctx_t* ctx = handle ? (hot_reload_ctx_t*)handle->data : NULL;
    if (!ctx || atomic_load_explicit(&ctx->stopping, memory_order_acquire)) {
        return;
    }
    CSILK_LOG_I("[Hot-Reload] File change detected. Reloading %s...", ctx->lib_path);
    load_and_swap_router(ctx);
}

/** @brief Watch the file change event from the filesystem watcher. */
static void
on_file_change(csilk_io_fs_event_t* handle, const char* filename, int events, int status)
{
    hot_reload_ctx_t* ctx = handle ? (hot_reload_ctx_t*)handle->data : NULL;
    (void)filename;
    (void)events;
    (void)status;
    if (!ctx || atomic_load_explicit(&ctx->stopping, memory_order_acquire)) {
        return;
    }

    /* Debounce: restart a 100ms timer to wait for compilation/file writing to settle */
    csilk_io_timer_start(&ctx->debounce_timer, on_debounce_timer, 100, 0);
}

int
csilk_dev_hot_reload_start(csilk_server_t* server, const char* lib_path, const char* init_sym)
{
    if (!server || !lib_path || !init_sym) {
        return -1;
    }

    /* Stop any existing watcher */
    if (server->hot_reload_ctx) {
        csilk_dev_hot_reload_stop(server);
    }

    hot_reload_ctx_t* ctx = calloc(1, sizeof(hot_reload_ctx_t));
    if (!ctx) {
        return -1;
    }

    ctx->server = server;
    ctx->lib_path = strdup(lib_path);
    ctx->init_sym = strdup(init_sym);
    if (!ctx->lib_path || !ctx->init_sym) {
        free(ctx->lib_path);
        free(ctx->init_sym);
        free(ctx);
        return -1;
    }
    csilk_mutex_init(&ctx->reload_mutex);

    if (load_and_swap_router(ctx) != 0) {
        csilk_mutex_destroy(&ctx->reload_mutex);
        free(ctx->lib_path);
        free(ctx->init_sym);
        free(ctx);
        return -1;
    }

    server->hot_reload_ctx = ctx;

    csilk_io_loop_t* loop = server->loop;
    if (loop) {
        csilk_io_timer_init(loop, &ctx->debounce_timer);
        ctx->debounce_timer.data = ctx;
        csilk_io_fs_event_init(loop, &ctx->fs_event);
        ctx->fs_event.data = ctx;
        csilk_io_fs_event_start(&ctx->fs_event, on_file_change, ctx->lib_path, 0);
        ctx->is_watching = 1;
    }

    CSILK_LOG_I("[Hot-Reload] Watching %s for changes...", ctx->lib_path);
    return 0;
}

int
csilk_dev_hot_reload_trigger(csilk_server_t* server)
{
    if (!server || !server->hot_reload_ctx) {
        return -1;
    }
    hot_reload_ctx_t* ctx = (hot_reload_ctx_t*)server->hot_reload_ctx;
    return load_and_swap_router(ctx);
}

void
csilk_dev_hot_reload_stop(csilk_server_t* server)
{
    if (!server || !server->hot_reload_ctx) {
        return;
    }
    hot_reload_ctx_t* ctx = (hot_reload_ctx_t*)server->hot_reload_ctx;
    server->hot_reload_ctx = NULL;
    atomic_store_explicit(&ctx->stopping, 1, memory_order_release);

    int defer_free = 0;
    if (ctx->is_watching) {
        csilk_io_timer_stop(&ctx->debounce_timer);
        csilk_io_fs_event_stop(&ctx->fs_event);
        atomic_store_explicit(&ctx->pending_closes, 2, memory_order_release);
        ctx->is_watching = 0;
        defer_free = 1;
    }

    /* Grab the active router produced by hot reload so it is reclaimed by EBR */
    csilk_router_t* active_router =
        atomic_exchange_explicit(&server->router, NULL, memory_order_acq_rel);

    /* Schedule the active handle, active router, and temp file for EBR cleanup */
    if (active_router || ctx->dl_handle || ctx->tmp_path) {
        csilk_retired_router_t* rec = calloc(1, sizeof(csilk_retired_router_t));
        if (rec) {
            rec->router = active_router;
            rec->dl_handle = ctx->dl_handle;
            rec->tmp_path = ctx->tmp_path;
            rec->retired_epoch =
                atomic_load_explicit(&server->reload_mgr.global_epoch, memory_order_acquire);
            atomic_init(&rec->retired_next, NULL);

            csilk_retired_router_t* old_head =
                atomic_load_explicit(&server->reload_mgr.retired_head, memory_order_relaxed);
            do {
                atomic_store_explicit(&rec->retired_next, old_head, memory_order_relaxed);
            } while (!atomic_compare_exchange_weak_explicit(&server->reload_mgr.retired_head,
                                                            &old_head,
                                                            rec,
                                                            memory_order_release,
                                                            memory_order_relaxed));

            atomic_fetch_add_explicit(&server->reload_mgr.retired_count, 1, memory_order_relaxed);
        }
    }

    if (defer_free) {
        /* Free ctx only after both handles complete closing on the event loop. */
        csilk_io_close((csilk_io_handle_t*)&ctx->debounce_timer, on_hot_reload_handle_close);
        csilk_io_close((csilk_io_handle_t*)&ctx->fs_event, on_hot_reload_handle_close);
    } else {
        hot_reload_ctx_destroy(ctx);
    }
}

/* -------------------------------------------------------------------------- */
/* Unified Runtime Config Hot-Reload SPI (CSILK_CAP_CONFIG_RELOAD_OPS)        */
/* -------------------------------------------------------------------------- */

static void*
_cfg_mgr_create(void* arg)
{
    (void)arg;
    cfg_reload_mgr_t* mgr = calloc(1, sizeof(*mgr));
    if (!mgr) {
        return NULL;
    }
    if (csilk_mutex_init(&mgr->mutex) != 0) {
        free(mgr);
        return NULL;
    }
    return mgr;
}

static void
_cfg_mgr_free(csilk_server_t* server)
{
    if (!server) {
        return;
    }
    cfg_reload_mgr_t* mgr =
        (cfg_reload_mgr_t*)csilk_server_get_ext(server, CSILK_CFG_RELOAD_EXT_KEY);
    if (!mgr) {
        return;
    }
    csilk_mutex_destroy(&mgr->mutex);
    free(mgr);
}

static cfg_reload_mgr_t*
_cfg_mgr_ensure(csilk_server_t* server)
{
    if (!server) {
        return NULL;
    }
    return (cfg_reload_mgr_t*)csilk_server_ensure_ext(
        server, CSILK_CFG_RELOAD_EXT_KEY, _cfg_mgr_create, NULL, _cfg_mgr_free);
}

static int
_cfg_apply(csilk_server_t* server, const csilk_config_t* cfg)
{
    if (!server || !cfg) {
        return -EINVAL;
    }
    const char* err_msg = NULL;
    if (csilk_config_validate(cfg, &err_msg) != 0) {
        CSILK_LOG_W("[Config-Reload] Rejected invalid config: %s",
                    err_msg ? err_msg : "validation failed");
        return -EINVAL;
    }

    cfg_reload_mgr_t* mgr = _cfg_mgr_ensure(server);
    if (!mgr) {
        return -ENOMEM;
    }

    csilk_server_set_config(server, &cfg->server);
    _csilk_log_set_level(cfg->logger.level);

    cfg_reload_listener_t snapshot[CSILK_CFG_RELOAD_MAX_LISTENERS];
    size_t                scount = 0;
    csilk_mutex_lock(&mgr->mutex);
    mgr->version++;
    scount = mgr->listener_count;
    if (scount > 0) {
        memcpy(snapshot, mgr->listeners, scount * sizeof(snapshot[0]));
    }
    csilk_mutex_unlock(&mgr->mutex);

    for (size_t i = 0; i < scount; i++) {
        if (snapshot[i].cb) {
            snapshot[i].cb(server, cfg, snapshot[i].user_data);
        }
    }
    return 0;
}

static int
_cfg_reload_memory(csilk_server_t* server, const char* yaml, size_t len)
{
    if (!server || !yaml || len == 0) {
        return -EINVAL;
    }
    csilk_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (csilk_load_config_memory((const uint8_t*)yaml, len, &cfg) != 0) {
        csilk_config_free(&cfg);
        return -EINVAL;
    }
    int rc = _cfg_apply(server, &cfg);
    csilk_config_free(&cfg);
    return rc;
}

static int
_cfg_reload_file(csilk_server_t* server, const char* path)
{
    if (!server || !path || path[0] == '\0') {
        return -EINVAL;
    }
    csilk_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (csilk_load_config(path, &cfg) != 0) {
        csilk_config_free(&cfg);
        return -ENOENT;
    }
    int rc = _cfg_apply(server, &cfg);
    csilk_config_free(&cfg);
    return rc;
}

static int
_cfg_reg_listener(csilk_server_t* server, csilk_config_reload_cb cb, void* udata)
{
    if (!server || !cb) {
        return -EINVAL;
    }
    cfg_reload_mgr_t* mgr = _cfg_mgr_ensure(server);
    if (!mgr) {
        return -ENOMEM;
    }
    csilk_mutex_lock(&mgr->mutex);
    for (size_t i = 0; i < mgr->listener_count; i++) {
        if (mgr->listeners[i].cb == cb && mgr->listeners[i].user_data == udata) {
            csilk_mutex_unlock(&mgr->mutex);
            return 0;
        }
    }
    if (mgr->listener_count >= CSILK_CFG_RELOAD_MAX_LISTENERS) {
        csilk_mutex_unlock(&mgr->mutex);
        return -ENOSPC;
    }
    mgr->listeners[mgr->listener_count].cb = cb;
    mgr->listeners[mgr->listener_count].user_data = udata;
    mgr->listener_count++;
    csilk_mutex_unlock(&mgr->mutex);
    return 0;
}

static int
_cfg_unreg_listener(csilk_server_t* server, csilk_config_reload_cb cb, void* udata)
{
    if (!server || !cb) {
        return -EINVAL;
    }
    cfg_reload_mgr_t* mgr =
        (cfg_reload_mgr_t*)csilk_server_get_ext(server, CSILK_CFG_RELOAD_EXT_KEY);
    if (!mgr) {
        return -ENOENT;
    }
    int removed = 0;
    csilk_mutex_lock(&mgr->mutex);
    for (size_t i = 0; i < mgr->listener_count; i++) {
        if (mgr->listeners[i].cb == cb && mgr->listeners[i].user_data == udata) {
            if (i + 1 < mgr->listener_count) {
                memmove(&mgr->listeners[i],
                        &mgr->listeners[i + 1],
                        (mgr->listener_count - i - 1) * sizeof(mgr->listeners[0]));
            }
            mgr->listener_count--;
            removed = 1;
            break;
        }
    }
    csilk_mutex_unlock(&mgr->mutex);
    return removed ? 0 : -ENOENT;
}

static uint64_t
_cfg_version(csilk_server_t* server)
{
    if (!server) {
        return 0;
    }
    cfg_reload_mgr_t* mgr =
        (cfg_reload_mgr_t*)csilk_server_get_ext(server, CSILK_CFG_RELOAD_EXT_KEY);
    if (!mgr) {
        return 0;
    }
    csilk_mutex_lock(&mgr->mutex);
    uint64_t v = mgr->version;
    csilk_mutex_unlock(&mgr->mutex);
    return v;
}

static void
_cfg_spi_register_once_cb(void)
{
    (void)csilk_plugin_register_capability(CSILK_CAP_CONFIG_RELOAD_OPS, &g_cfg_reload_ops);
}

static void
_cfg_ensure_spi_registered(void)
{
    csilk_once(&g_cfg_reload_spi_once, _cfg_spi_register_once_cb);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor(150))) static void
_csilk_config_reload_spi_ctor(void)
{
    _cfg_ensure_spi_registered();
}
#endif

CSILK_INTERNAL void
_csilk_config_reload_spi_register(void)
{
    _cfg_ensure_spi_registered();
}
