/**
 * @file workflow_internal.h
 * @brief Internal data structures and private APIs for the workflow engine.
 */

#ifndef CSILK_WORKFLOW_INTERNAL_CORE_H
#define CSILK_WORKFLOW_INTERNAL_CORE_H

#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdatomic.h>

#include "csilk/workflow/workflow.h"
#include "csilk/core/ctx/context.h"
#include "csilk/core/log.h"
#include "csilk/core/server/server.h"
#include "csilk/core/sync.h"
#include "csilk/core/sys_io.h"
#include "csilk/protocols/websocket.h"
#include "csilk/workflow/wal.h"
#include "csilk/core/json/json.h"

#ifndef CSILK_UUID_BUF_SIZE_DEFINED
#define CSILK_UUID_BUF_SIZE_DEFINED
enum { CSILK_UUID_BUF_SIZE = 37 };
#endif

/** @brief Trace record for a single node execution. */
typedef struct csilk_wf_trace_node_s {
    char*    node_id;
    uint64_t start_time;  /**< Microseconds (csilk_io_hrtime) */
    uint64_t end_time;    /**< Microseconds */
    char*    input_dump;  /**< String representation of input */
    char*    output_dump; /**< String representation of output */
    char*    model;       /**< AI model used (if applicable) */
    int      prompt_tokens;
    int      completion_tokens;
    char*    error;       /**< Error message if failed */
} csilk_wf_trace_node_t;

/** @brief Complete execution trace of a workflow. */
typedef struct csilk_wf_trace_s {
    char*                   exec_id; /**< Unique execution ID */
    uint64_t                start_time;
    uint64_t                end_time;
    csilk_wf_trace_node_t** nodes;
    size_t                  node_count;
} csilk_wf_trace_t;

/** @brief AI metadata attached to workflow node outputs. */
typedef struct {
    char* model;
    int   prompt_tokens;
    int   completion_tokens;
} csilk_ai_meta_t;

typedef struct csilk_wf_edge_s {
    char*            condition;
    csilk_wf_node_t* target;
} csilk_wf_edge_t;

struct csilk_wf_node_s {
    char*                  id;
    int                    index;
    csilk_wf_handler_t     handler;
    void*                  user_data;
    csilk_wf_edge_t*       edges;
    size_t                 edge_count;
    size_t                 edge_capacity;
    int                    incoming_count;
    int                    is_entry;
    csilk_wf_node_t*       error_target;
    csilk_wf_router_t      router_fn;
    csilk_wf_join_policy_t join_policy;
    int                    timeout_ms;
    int                    is_interactive;
    char*                  output_schema;
    int                    max_retries;
    int                    retry_delay_ms;
    int                    is_remote;
    void (*user_data_free)(void*);
};

struct csilk_wf_s {
    char*                      name;
    csilk_wf_node_t**          nodes;
    size_t                     node_count;
    size_t                     node_capacity;
    csilk_io_loop_t*           loop;
    char*                      wal_dir;
    csilk_wf_tool_entry_t*     tools;
    size_t                     tool_count;
    size_t                     tool_capacity;
    csilk_wf_tool_discovery_fn tool_discovery;
    void*                      tool_discovery_user_data;
    csilk_ctx_t**              monitors;
    size_t                     monitor_count;
    size_t                     monitor_capacity;
    csilk_mutex_t              monitor_mutex;
    int                        max_tokens;
    int                        ttl_sec;
    csilk_mq_t*                mq;
    csilk_wf_ctx_t**           active_contexts;
    size_t                     active_context_count;
    size_t                     active_context_capacity;
    csilk_mutex_t              ctx_mutex;
    csilk_wf_grid_t*           grid;
    /* Callback set by csilk_wf_enable_distributed() to unregister on free without
     * coupling wf_graph.c directly to wf_distributed.c. */
    void (*dist_unregister_fn)(csilk_wf_t* wf);
    /* Number of after_worker_cb completion blocks in flight on the loop
     * thread. csilk_wf_free() waits for this to reach 0 before destroying
     * the workflow, otherwise a completion triggered by a user callback
     * (e.g. Python waking up and calling free) races the loop thread's
     * unregister/cleanup tail and destroys ctx_mutex under it. */
    _Atomic int pending_completions;
};

typedef struct csilk_wf_mem_node_s {
    char*                       key;
    char*                       value;
    struct csilk_wf_mem_node_s* next;
} csilk_wf_mem_node_t;

struct csilk_wf_ctx_s {
    csilk_wf_t*   wf;
    csilk_data_t* initial_input;
    void (*callback)(csilk_data_t*);
    void (*trace_callback)(csilk_data_t*, csilk_wf_trace_t*);
    int*                 node_input_counts;
    int                  total_executions;
    _Atomic int          nodes_active;
    csilk_mutex_t        mutex;
    csilk_arena_t*       arena;
    csilk_mutex_t        arena_mutex;
    csilk_data_t**       node_outputs;
    char                 exec_id[CSILK_UUID_BUF_SIZE];
    char*                wal_path;
    csilk_wf_trace_t*    trace;
    csilk_mutex_t        trace_mutex;
    int                  total_tokens;
    int                  is_terminated;
    int                  is_paused;
    int*                 node_approved;
    csilk_io_timer_t     ttl_timer;
    int                  is_ttl_expired;
    csilk_wf_mem_node_t* memory_head;
};

typedef struct node_work_s {
    csilk_io_work_t        req;
    csilk_wf_ctx_t*        ctx;
    csilk_wf_node_t*       node;
    csilk_data_t*          input;
    csilk_data_t*          output;
    csilk_ai_meta_t*       ai_meta;
    csilk_io_timer_t       node_timer;
    int                    is_timed_out;
    int                    retry_count;
    int                    timer_initialized;
    int                    timer_closing;
    csilk_wf_trace_node_t* trace_node;
} node_work_t;

/* --- Internal APIs --- */
// clang-format off
CSILK_INTERNAL void
_wf_broadcast(csilk_wf_t* wf, const char* event, const char* node_id, const char* payload);
CSILK_INTERNAL void
_wf_execute_node(csilk_wf_ctx_t* ctx, csilk_wf_node_t* node, csilk_data_t* input);
CSILK_INTERNAL void            _wf_cleanup_ctx(csilk_wf_ctx_t* ctx);
CSILK_INTERNAL csilk_wf_ctx_t* _wf_find_active_ctx(csilk_wf_t* wf, const char* exec_id);
CSILK_INTERNAL const char* _wf_run_ext_internal(csilk_wf_t*   wf,
                                                 csilk_data_t* input,
                                                 void (*callback)(csilk_data_t*),
                                                 void (*trace_cb)(csilk_data_t*, csilk_wf_trace_t*));
CSILK_INTERNAL void        _wf_cleanup_stale_ctx(csilk_wf_t* wf, const char* exec_id);
CSILK_INTERNAL int         _wf_is_safe_exec_id(const char* exec_id);
CSILK_INTERNAL void        _wf_distributed_unregister(csilk_wf_t* wf);
struct csilk_wf_manager_s;
CSILK_INTERNAL void        _wf_cluster_unbind_mgr(struct csilk_wf_manager_s* mgr);
CSILK_INTERNAL void        _wf_register_debug_route(void);
CSILK_INTERNAL void        _wf_wal_flush(void);
enum { CSILK_WF_PTR_REG_CAP = 32 };

typedef struct {
    void*  items[CSILK_WF_PTR_REG_CAP];
    size_t count;
} wf_ptr_registry_t;

CSILK_INTERNAL void   _wf_ptr_registry_add(wf_ptr_registry_t* reg, void* item);
CSILK_INTERNAL void   _wf_ptr_registry_remove(wf_ptr_registry_t* reg, const void* item);
CSILK_INTERNAL size_t _wf_ptr_registry_snapshot(wf_ptr_registry_t* reg,
                                                void**             out_items,
                                                size_t             cap,
                                                void (*on_take)(void* item));

CSILK_INTERNAL csilk_wf_t* _csilk_wf_parse_json_doc(const char* json_str,
                                                    const char* default_name,
                                                    char*       err_buf,
                                                    size_t      err_len);
// clang-format on

#endif
