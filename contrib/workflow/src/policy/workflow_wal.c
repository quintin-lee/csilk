/**
 * @file workflow_wal.c
 * @brief Workflow Write-Ahead Log policy layer over shared _csilk_wal primitive.
 *
 * Wire format:
 *   [magic:4 bytes][type:1 byte][timestamp:8 bytes][payload_len:4 bytes]
 *   [payload:payload_len bytes]
 *
 * @copyright MIT License
 */

#include "csilk/workflow/wal.h"
#include "csilk/core/sync.h"
#include "common/wal.h"
#include "../workflow_internal.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

static _csilk_wf_wal_async_t* g_wf_wal_async = NULL;
static csilk_once_t           g_wf_wal_once = CSILK_ONCE_INIT;

static void
wf_wal_cleanup(void)
{
    if (g_wf_wal_async) {
        _csilk_wf_wal_async_free(g_wf_wal_async);
        g_wf_wal_async = NULL;
    }
}

static void
wf_wal_init_once(void)
{
    g_wf_wal_async = _csilk_wf_wal_async_new(0);
    if (g_wf_wal_async) {
        atexit(wf_wal_cleanup);
    }
}

static _csilk_wf_wal_async_t*
wf_wal_writer(void)
{
    csilk_once(&g_wf_wal_once, wf_wal_init_once);
    return g_wf_wal_async;
}

CSILK_INTERNAL void
_wf_wal_flush(void)
{
    _csilk_wf_wal_async_flush(wf_wal_writer());
}

static int
_wf_wal_append(const char* wal_path, csilk_wf_event_type_t type, const void* payload, size_t len)
{
    if (!wal_path || len > UINT32_MAX) {
        return -1;
    }

    size_t                plen = (payload && len > 0) ? len : 0U;
    csilk_wf_wal_header_t header;
    header.magic = CSILK_WF_MAGIC;
    header.type = (uint8_t)type;
    header.timestamp = (uint64_t)time(NULL);
    header.payload_len = (uint32_t)plen;

    size_t   frame_len = sizeof(header) + plen;
    uint8_t* frame = malloc(frame_len);
    if (!frame) {
        return -1;
    }
    memcpy(frame, &header, sizeof(header));
    if (plen > 0) {
        memcpy(frame + sizeof(header), payload, plen);
    }

    int rc = _csilk_wf_wal_async_enqueue_path(wf_wal_writer(), wal_path, frame, frame_len);
    if (rc != 0) {
        free(frame);
    }
    return rc;
}

void
_wf_wal_log_event(csilk_wf_ctx_t*       ctx,
                  csilk_wf_event_type_t type,
                  const char*           node_id,
                  csilk_data_t*         data)
{
    if (!ctx || !ctx->wal_path) {
        return;
    }

    const char* nid = node_id ? node_id : "";
    const char* d_type = (data && data->type) ? data->type : "";
    const char* d_val = (data && data->value) ? (char*)data->value : "";

    size_t node_id_len = strlen(nid) + 1;
    size_t type_len = strlen(d_type) + 1;
    size_t val_len = strlen(d_val) + 1;

    size_t total_len = node_id_len + type_len + val_len;
    char*  payload = malloc(total_len);
    if (!payload) {
        return;
    }

    char* p = payload;
    memcpy(p, nid, node_id_len);
    p += node_id_len;
    memcpy(p, d_type, type_len);
    p += type_len;
    memcpy(p, d_val, val_len);

    _wf_wal_append(ctx->wal_path, type, payload, total_len);
    free(payload);
}
