/**
 * @file wf_tools.c
 * @brief Workflow tool registration and dynamic tool-discovery hooks.
 *
 * @copyright MIT License
 */

#include <errno.h>

#include "../workflow_internal.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"

/* ABI-compatible mirror of csilk_wasm_runtime_ops_t published under CSILK_CAP_WASM_RUNTIME_OPS. */
typedef struct {
    void* (*load_file)(const char* filepath, const void* config);
    void (*free_plugin)(void* plugin);
    char* (*exec)(
        void* plugin, const char* func_name, const char* json_input, char* err_buf, size_t err_len);
} wf_wasm_runtime_ops_t;

typedef struct {
    csilk_wasm_plugin_t* plugin;
    char*                filepath;
    bool                 owns_plugin;
    char                 entry_func[64];
} csilk_wf_wasm_plugin_node_data_t;

static void
wf_wasm_node_data_free(void* ptr)
{
    csilk_wf_wasm_plugin_node_data_t* nd = (csilk_wf_wasm_plugin_node_data_t*)ptr;
    if (!nd) {
        return;
    }
    if (nd->owns_plugin && nd->plugin) {
        const wf_wasm_runtime_ops_t* ops =
            (const wf_wasm_runtime_ops_t*)csilk_plugin_get_capability(CSILK_CAP_WASM_RUNTIME_OPS);
        if (ops && ops->free_plugin) {
            ops->free_plugin(nd->plugin);
        }
    }
    free(nd->filepath);
    free(nd);
}

static csilk_data_t*
csilk_wasm_plugin_node_handler(csilk_wf_ctx_t* ctx, csilk_data_t* input, void* user_data)
{
    if (!ctx || !user_data) {
        return NULL;
    }
    const wf_wasm_runtime_ops_t* ops =
        (const wf_wasm_runtime_ops_t*)csilk_plugin_get_capability(CSILK_CAP_WASM_RUNTIME_OPS);
    if (!ops || !ops->exec) {
        return NULL;
    }
    csilk_wf_wasm_plugin_node_data_t* nd = (csilk_wf_wasm_plugin_node_data_t*)user_data;
    if (!nd->plugin && nd->filepath) {
        nd->plugin =
            ops->load_file ? (csilk_wasm_plugin_t*)ops->load_file(nd->filepath, NULL) : NULL;
        nd->owns_plugin = (nd->plugin != NULL);
    }
    if (!nd->plugin) {
        return NULL;
    }
    const char* json_input = (input && input->value) ? (const char*)input->value : "{}";
    char        err_buf[128] = {0};
    char* output = ops->exec(nd->plugin, nd->entry_func, json_input, err_buf, sizeof(err_buf));
    csilk_data_t* res_data = NULL;
    if (output) {
        res_data = csilk_wf_alloc(ctx, sizeof(csilk_data_t));
        if (res_data) {
            res_data->type = csilk_wf_strdup(ctx, "application/json");
            res_data->value = csilk_wf_strdup(ctx, output);
            res_data->free_fn = NULL;
            res_data->meta = NULL;
        }
        free(output);
    }
    return res_data;
}

/**
 * @brief Register a WASM module as a workflow node.
 */
int
csilk_wf_add_wasm_node(csilk_wf_t* wf, const char* node_id, const char* wasm_filepath)
{
    const wf_wasm_runtime_ops_t* ops =
        (const wf_wasm_runtime_ops_t*)csilk_plugin_get_capability(CSILK_CAP_WASM_RUNTIME_OPS);
    if (!ops) {
        errno = ENOTSUP;
        return -1;
    }
    if (!wf || !node_id || !wasm_filepath) {
        return -1;
    }

    csilk_wf_wasm_plugin_node_data_t* nd = calloc(1, sizeof(csilk_wf_wasm_plugin_node_data_t));
    if (!nd) {
        return -1;
    }
    nd->filepath = strdup(wasm_filepath);
    if (!nd->filepath) {
        free(nd);
        return -1;
    }
    snprintf(nd->entry_func, sizeof(nd->entry_func), "run");

    csilk_wf_node_t* node = csilk_wf_add(wf, node_id, csilk_wasm_plugin_node_handler, nd);
    if (!node) {
        wf_wasm_node_data_free(nd);
        return -1;
    }
    csilk_wf_node_set_free(node, wf_wasm_node_data_free);
    return 0;
}

int
csilk_wf_add_wasm_plugin_node(csilk_wf_t*          wf,
                              const char*          node_id,
                              csilk_wasm_plugin_t* plugin,
                              const char*          entry_func)
{
    const wf_wasm_runtime_ops_t* ops =
        (const wf_wasm_runtime_ops_t*)csilk_plugin_get_capability(CSILK_CAP_WASM_RUNTIME_OPS);
    if (!ops) {
        errno = ENOTSUP;
        return -1;
    }
    if (!wf || !node_id || !plugin || !entry_func) {
        return -1;
    }
    csilk_wf_wasm_plugin_node_data_t* nd = calloc(1, sizeof(csilk_wf_wasm_plugin_node_data_t));
    if (!nd) {
        return -1;
    }
    nd->plugin = plugin;
    snprintf(nd->entry_func, sizeof(nd->entry_func), "%s", entry_func);

    csilk_wf_node_t* node = csilk_wf_add(wf, node_id, csilk_wasm_plugin_node_handler, nd);
    if (!node) {
        free(nd);
        return -1;
    }
    csilk_wf_node_set_free(node, wf_wasm_node_data_free);
    return 0;
}

/**
 * @brief Registers a static tool (function) callable by AI workflow nodes.
 *
 * Appends a tool entry to the workflow's tool table, copying the name,
 * description, and parameter JSON schema. The tool's function is invoked by
 * the AI node handler when the model emits a matching tool call.
 *
 * @param wf             The workflow instance.
 * @param name           Unique tool name (must not be NULL).
 * @param description     Human-readable tool description (may be NULL).
 * @param parameters_json JSON schema describing the tool's parameters (may be NULL).
 * @param fn             Tool implementation callback (must not be NULL).
 * @param user_data      Opaque pointer passed to fn when invoked.
 * @note Guarded by wf->monitor_mutex. No-op if wf, name, or fn is NULL.
 */
void
csilk_wf_register_tool(csilk_wf_t*      wf,
                       const char*      name,
                       const char*      description,
                       const char*      parameters_json,
                       csilk_wf_tool_fn fn,
                       void*            user_data)
{
    if (!wf || !name || !fn) {
        return;
    }
    csilk_mutex_lock(&wf->monitor_mutex);
    if (wf->tool_count >= wf->tool_capacity) {
        size_t                 new_cap = wf->tool_capacity == 0 ? 4 : wf->tool_capacity * 2;
        csilk_wf_tool_entry_t* new_tools =
            realloc(wf->tools, sizeof(csilk_wf_tool_entry_t) * new_cap);
        if (new_tools) {
            wf->tools = new_tools;
            wf->tool_capacity = new_cap;
        }
    }
    if (wf->tool_count < wf->tool_capacity) {
        csilk_wf_tool_entry_t* entry = &wf->tools[wf->tool_count++];
        entry->name = strdup(name);
        entry->description = description ? strdup(description) : NULL;
        entry->parameters_json = parameters_json ? strdup(parameters_json) : NULL;
        entry->fn = fn;
        entry->user_data = user_data;
    }
    csilk_mutex_unlock(&wf->monitor_mutex);
}

/**
 * @brief Installs a dynamic tool-discovery callback on the workflow.
 *
 * The discovery function is called at AI node execution time to resolve
 * additional tools (beyond the statically registered ones) based on context.
 *
 * @param wf        The workflow instance.
 * @param discovery Discovery callback (may be NULL to clear).
 * @param user_data Opaque pointer forwarded to the discovery callback.
 * @note Guarded by wf->monitor_mutex. No-op if wf is NULL.
 */
void
csilk_wf_set_tool_discovery(csilk_wf_t* wf, csilk_wf_tool_discovery_fn discovery, void* user_data)
{
    if (!wf) {
        return;
    }
    csilk_mutex_lock(&wf->monitor_mutex);
    wf->tool_discovery = discovery;
    wf->tool_discovery_user_data = user_data;
    csilk_mutex_unlock(&wf->monitor_mutex);
}
