/**
 * @file wf_resume.c
 * @brief Workflow resumption: replaying the Write-Ahead Log via shared
 *        _csilk_wf_wal_scan_path() to restore execution state and re-trigger
 *        unfinished or paused nodes.
 *
 * @copyright MIT License
 */

#include "../workflow_internal.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "common/wal.h"

#include <stdlib.h>
#include <string.h>

#define CSILK_WF_MAX_WAL_PAYLOAD (16U * 1024U * 1024U)

typedef struct {
    csilk_wf_t*     wf;
    csilk_wf_ctx_t* ctx;
    size_t          ncnt;
    int*            node_started;
    int*            node_finished;
    int             wf_ended;
    char*           paused_node_id;
} wf_wal_replay_state_t;

static int
wf_wal_replay_record(int fd, uint64_t offset, uint64_t* next_offset, void* user_ctx)
{
    wf_wal_replay_state_t* st = (wf_wal_replay_state_t*)user_ctx;
    csilk_wf_wal_header_t  header;
    int                    rrc = _csilk_wf_wal_read_all(fd, &header, sizeof(header));
    if (rrc == 1) {
        return 1;
    }
    if (rrc != 0 || header.magic != CSILK_WF_MAGIC ||
        header.payload_len > CSILK_WF_MAX_WAL_PAYLOAD) {
        return -1;
    }

    char* payload = NULL;
    if (header.payload_len > 0) {
        payload = calloc((size_t)header.payload_len + 1U, 1U);
        if (!payload) {
            return -2;
        }
        if (_csilk_wf_wal_read_all(fd, payload, header.payload_len) != 0) {
            free(payload);
            return -1;
        }
    }

    switch (header.type) {
    case WF_EV_NODE_START:
        if (payload && st->node_started) {
            for (size_t i = 0; i < st->ncnt; i++) {
                if (strcmp(st->wf->nodes[i]->id, payload) == 0) {
                    st->node_started[i] = 1;
                    break;
                }
            }
        }
        break;
    case WF_EV_NODE_FINISH:
        if (payload) {
            char*  node_id = payload;
            size_t nid_len = strlen(node_id);
            if (nid_len + 1 < header.payload_len) {
                char*  data_type = node_id + nid_len + 1;
                size_t dtype_len = strlen(data_type);
                if (nid_len + 1 + dtype_len + 1 < header.payload_len) {
                    char* data_val = data_type + dtype_len + 1;
                    for (size_t i = 0; i < st->wf->node_count; i++) {
                        if (strcmp(st->wf->nodes[i]->id, node_id) == 0) {
                            if (st->node_finished && i < st->ncnt) {
                                st->node_finished[i] = 1;
                            }
                            st->ctx->node_outputs[i] = csilk_wf_data_new(
                                st->ctx, data_type, csilk_wf_strdup(st->ctx, data_val));
                            csilk_wf_node_t* n = st->wf->nodes[i];
                            for (size_t j = 0; j < n->edge_count; j++) {
                                st->ctx->node_input_counts[n->edges[j].target->index]++;
                            }
                            break;
                        }
                    }
                }
            }
        }
        break;
    case WF_EV_PAUSE:
        if (payload) {
            if (st->node_started != NULL) {
                for (size_t i = 0; i < st->wf->node_count; i++) {
                    if (strcmp(st->wf->nodes[i]->id, payload) == 0) {
                        st->ctx->is_paused = 1;
                        break;
                    }
                }
            } else {
                free(st->paused_node_id);
                st->paused_node_id = strdup(payload);
            }
        }
        break;
    case WF_EV_END:
        st->wf_ended = 1;
        break;
    default:
        break;
    }

    free(payload);
    *next_offset = offset + sizeof(header) + (uint64_t)header.payload_len;
    return 0;
}

static csilk_wf_ctx_t*
wf_resume_alloc_ctx(csilk_wf_t* wf,
                    const char* exec_id,
                    const char* wal_path,
                    void (*callback)(csilk_data_t* result))
{
    size_t          ncnt = wf->node_count;
    csilk_wf_ctx_t* ctx = calloc(1, sizeof(csilk_wf_ctx_t));
    if (!ctx) {
        return NULL;
    }
    atomic_init(&ctx->nodes_active, 0);
    ctx->wf = wf;
    ctx->callback = callback;
    ctx->node_input_counts = calloc(ncnt, sizeof(int));
    ctx->node_approved = calloc(ncnt, sizeof(int));
    ctx->node_outputs = calloc(ncnt, sizeof(csilk_data_t*));
    ctx->arena = csilk_arena_new(0);
    ctx->wal_path = strdup(wal_path);
    if (!ctx->node_input_counts || !ctx->node_approved || !ctx->node_outputs || !ctx->arena ||
        !ctx->wal_path) {
        free(ctx->node_input_counts);
        free(ctx->node_approved);
        free(ctx->node_outputs);
        if (ctx->arena) {
            csilk_arena_free(ctx->arena);
        }
        free(ctx->wal_path);
        free(ctx);
        return NULL;
    }
    csilk_mutex_init(&ctx->mutex);
    csilk_mutex_init(&ctx->arena_mutex);
    csilk_mutex_init(&ctx->trace_mutex);
    snprintf(ctx->exec_id, sizeof(ctx->exec_id), "%s", exec_id);
    return ctx;
}

void
csilk_wf_resume(csilk_wf_t* wf, const char* exec_id, void (*callback)(csilk_data_t* result))
{
    if (!wf || !exec_id || !wf->wal_dir || !_wf_is_safe_exec_id(exec_id)) {
        return;
    }

    _wf_wal_flush();
    _wf_cleanup_stale_ctx(wf, exec_id);

    char wal_path[512];
    int  wlen = snprintf(wal_path, sizeof(wal_path), "%s/%s.wal", wf->wal_dir, exec_id);
    if (wlen <= 0 || (size_t)wlen >= sizeof(wal_path) || wf->node_count == 0) {
        return;
    }

    size_t ncnt = wf->node_count;
    int*   node_started = calloc(ncnt, sizeof(int));
    int*   node_finished = calloc(ncnt, sizeof(int));
    if (!node_started || !node_finished) {
        free(node_started);
        free(node_finished);
        return;
    }

    csilk_wf_ctx_t* ctx = wf_resume_alloc_ctx(wf, exec_id, wal_path, callback);
    if (!ctx) {
        free(node_started);
        free(node_finished);
        return;
    }

    wf_wal_replay_state_t st = {
        .wf = wf,
        .ctx = ctx,
        .ncnt = ncnt,
        .node_started = node_started,
        .node_finished = node_finished,
        .wf_ended = 0,
        .paused_node_id = NULL,
    };

    if (_csilk_wf_wal_scan_path(wal_path, wf_wal_replay_record, &st) != 0) {
        _wf_cleanup_ctx(ctx);
        free(node_started);
        free(node_finished);
        return;
    }

    if (st.wf_ended) {
        if (callback) {
            callback(NULL);
        }
        _wf_cleanup_ctx(ctx);
    } else if (ctx->is_paused) {
        _wf_cleanup_ctx(ctx);
    } else {
        size_t n_limit = wf->node_count;
        if (n_limit > ncnt) {
            n_limit = ncnt;
        }
        for (size_t i = 0; i < n_limit; i++) {
            csilk_wf_node_t* n = wf->nodes[i];
            int              trigger = 0;
            csilk_data_t*    trigger_input = ctx->initial_input;
            if (node_started[i] && !node_finished[i]) {
                trigger = 1;
            } else if (!node_started[i]) {
                int threshold = n->incoming_count == 0 ? 1 : n->incoming_count;
                if (ctx->node_input_counts[n->index] >= threshold) {
                    trigger = 1;
                }
            }
            if (trigger) {
                for (size_t j = 0; j < n_limit; j++) {
                    csilk_wf_node_t* p = wf->nodes[j];
                    for (size_t k = 0; k < p->edge_count; k++) {
                        if (p->edges[k].target == n && node_finished[j]) {
                            trigger_input = ctx->node_outputs[j];
                            break;
                        }
                    }
                }
                _wf_execute_node(ctx, n, trigger_input);
            }
        }
    }
    free(node_started);
    free(node_finished);
}

void
csilk_wf_signal_continue(csilk_wf_t*   wf,
                         const char*   exec_id,
                         csilk_data_t* input,
                         void (*callback)(csilk_data_t* result))
{
    if (!wf || !exec_id || !wf->wal_dir || !_wf_is_safe_exec_id(exec_id)) {
        return;
    }

    _wf_wal_flush();
    _wf_cleanup_stale_ctx(wf, exec_id);

    char wal_path[512];
    int  wlen = snprintf(wal_path, sizeof(wal_path), "%s/%s.wal", wf->wal_dir, exec_id);
    if (wlen <= 0 || (size_t)wlen >= sizeof(wal_path) || wf->node_count == 0) {
        return;
    }

    csilk_wf_ctx_t* ctx = wf_resume_alloc_ctx(wf, exec_id, wal_path, callback);
    if (!ctx) {
        return;
    }

    wf_wal_replay_state_t st = {
        .wf = wf,
        .ctx = ctx,
        .ncnt = wf->node_count,
        .node_started = NULL,
        .node_finished = NULL,
        .wf_ended = 0,
        .paused_node_id = NULL,
    };

    if (_csilk_wf_wal_scan_path(wal_path, wf_wal_replay_record, &st) != 0) {
        free(st.paused_node_id);
        _wf_cleanup_ctx(ctx);
        return;
    }

    if (st.paused_node_id) {
        csilk_wf_node_t* n = csilk_wf_get_node(wf, st.paused_node_id);
        if (n) {
            ctx->node_approved[n->index] = 1;
            _wf_execute_node(ctx, n, input);
        }
        free(st.paused_node_id);
    } else {
        _wf_cleanup_ctx(ctx);
    }
}
