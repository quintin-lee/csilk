/**
 * @file config_reload.c
 * @brief Unified runtime configuration hot-reload SPI (CSILK_CAP_CONFIG_RELOAD_OPS).
 * @copyright MIT License
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/config/config.h"
#include "csilk/core/log.h"
#include "csilk/core/platform.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/server/server.h"
#include "csilk/core/sync.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"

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

static void*             _cfg_mgr_create(void* arg);
static void              _cfg_mgr_free(csilk_server_t* server);
static cfg_reload_mgr_t* _cfg_mgr_ensure(csilk_server_t* server);
static int               _cfg_apply(csilk_server_t* server, const csilk_config_t* cfg);
static int               _cfg_reload_memory(csilk_server_t* server, const char* yaml, size_t len);
static int               _cfg_reload_file(csilk_server_t* server, const char* path);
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
