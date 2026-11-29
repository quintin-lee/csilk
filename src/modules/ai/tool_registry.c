/**
 * @file tool_registry.c
 * @brief Unified AI tool registry backed by csilk_ext_registry_t with JSON Schema
 *        parameter validation and dispatch.
 *
 * @copyright MIT License
 */

#include "csilk/drivers/ai/tool_registry.h"
#include "core/internal/ext_registry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CSILK_EXT_NS_AI_TOOL "ai.tool"

typedef struct {
    char*                 description;
    csilk_json_t*         schema_obj;
    csilk_ai_tool_exec_fn fn;
    void*                 user_data;
} tool_item_t;

struct csilk_ai_tool_registry_s {
    csilk_ext_registry_t* ext;
};

typedef struct {
    csilk_ai_tool_t* tools;
    size_t           idx;
    size_t           cap;
} tool_export_ctx_t;

typedef struct {
    csilk_ai_tool_exec_fn fn;
    void*                 user_data;
    csilk_json_t*         schema_copy;
} tool_dispatch_snap_t;

static void
tool_item_dtor(const void* value, void* user_data)
{
    (void)user_data;
    tool_item_t* item = (tool_item_t*)value;
    if (!item) {
        return;
    }
    free(item->description);
    if (item->schema_obj) {
        csilk_json_free(item->schema_obj);
    }
    free(item);
}

static void
tool_export_visit(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)user_data;
    tool_export_ctx_t* ect = (tool_export_ctx_t*)ctx;
    const tool_item_t* item = (const tool_item_t*)value;
    if (!ect || !item || ect->idx >= ect->cap) {
        return;
    }
    csilk_ai_tool_t* dst = &ect->tools[ect->idx++];
    dst->type = "function";
    dst->function.name = strdup(name);
    dst->function.description = item->description ? strdup(item->description) : NULL;
    dst->function.parameters_json =
        item->schema_obj ? csilk_json_copy(item->schema_obj) : csilk_json_object();
}

static int
tool_dispatch_read(const void* value, void* user_data, void* ctx)
{
    (void)user_data;
    const tool_item_t*    item = (const tool_item_t*)value;
    tool_dispatch_snap_t* snap = (tool_dispatch_snap_t*)ctx;
    if (!item || !item->fn) {
        return -1;
    }
    snap->fn = item->fn;
    snap->user_data = item->user_data;
    snap->schema_copy = item->schema_obj ? csilk_json_copy(item->schema_obj) : NULL;
    return 0;
}

csilk_ai_tool_registry_t*
csilk_ai_tool_registry_new(void)
{
    csilk_ai_tool_registry_t* reg = calloc(1, sizeof(csilk_ai_tool_registry_t));
    if (!reg) {
        return NULL;
    }
    reg->ext = _csilk_ext_registry_new();
    if (!reg->ext) {
        free(reg);
        return NULL;
    }
    return reg;
}

void
csilk_ai_tool_registry_free(csilk_ai_tool_registry_t* reg)
{
    if (!reg) {
        return;
    }
    _csilk_ext_registry_free(reg->ext);
    free(reg);
}

int
csilk_ai_tool_registry_register(csilk_ai_tool_registry_t* reg,
                                const char*               name,
                                const char*               description,
                                const char*               parameters_schema_json,
                                csilk_ai_tool_exec_fn     fn,
                                void*                     user_data)
{
    if (!reg || !name || !name[0] || !fn) {
        return -1;
    }

    tool_item_t* item = calloc(1, sizeof(tool_item_t));
    if (!item) {
        return -1;
    }
    item->description = description ? strdup(description) : NULL;
    if (description && !item->description) {
        free(item);
        return -1;
    }
    item->schema_obj = parameters_schema_json ? csilk_json_parse(parameters_schema_json) : NULL;
    item->fn = fn;
    item->user_data = user_data;

    if (_csilk_ext_registry_register(
            reg->ext, reg, CSILK_EXT_NS_AI_TOOL, name, item, NULL, tool_item_dtor, false) != 0) {
        tool_item_dtor(item, NULL);
        return -1;
    }
    return 0;
}

int
csilk_ai_tool_registry_unregister(csilk_ai_tool_registry_t* reg, const char* name)
{
    if (!reg || !name || !name[0]) {
        return -1;
    }
    return _csilk_ext_registry_unregister(reg->ext, reg, CSILK_EXT_NS_AI_TOOL, name);
}

csilk_ai_tool_t*
csilk_ai_tool_registry_export_tools(csilk_ai_tool_registry_t* reg, size_t* out_count)
{
    if (!reg || !out_count) {
        return NULL;
    }

    size_t count = _csilk_ext_registry_count(reg->ext, reg, CSILK_EXT_NS_AI_TOOL);
    if (count == 0) {
        *out_count = 0;
        return NULL;
    }

    csilk_ai_tool_t* tools = calloc(count, sizeof(csilk_ai_tool_t));
    if (!tools) {
        *out_count = 0;
        return NULL;
    }

    tool_export_ctx_t ect = {.tools = tools, .idx = 0, .cap = count};
    _csilk_ext_registry_foreach(reg->ext, reg, CSILK_EXT_NS_AI_TOOL, tool_export_visit, &ect);
    *out_count = ect.idx;
    return tools;
}

void
csilk_ai_tools_free(csilk_ai_tool_t* tools, size_t count)
{
    if (!tools) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        free((void*)tools[i].function.name);
        free((void*)tools[i].function.description);
        if (tools[i].function.parameters_json) {
            csilk_json_free((csilk_json_t*)tools[i].function.parameters_json);
        }
    }
    free(tools);
}

char*
csilk_ai_tool_dispatch(csilk_ai_tool_registry_t* reg, const char* name, const char* args_json)
{
    if (!reg || !name) {
        return NULL;
    }

    tool_dispatch_snap_t snap = {0};
    if (!name[0] ||
        _csilk_ext_registry_read(
            reg->ext, reg, CSILK_EXT_NS_AI_TOOL, name, tool_dispatch_read, &snap) != 0) {
        return strdup("{\"error\":\"tool not found\"}");
    }

    /* JSON Schema validation if schema is present */
    if (snap.schema_copy) {
        csilk_json_t* args = csilk_json_parse(args_json ? args_json : "{}");
        if (!args) {
            csilk_json_free(snap.schema_copy);
            return strdup("{\"error\":\"invalid JSON arguments\"}");
        }

        csilk_json_t* required = csilk_json_get(snap.schema_copy, "required");
        if (required && csilk_json_is_array(required)) {
            size_t n_req = csilk_json_array_size(required);
            for (size_t r = 0; r < n_req; r++) {
                csilk_json_t* req_field = csilk_json_array_get(required, r);
                const char*   fname = csilk_json_string_value(req_field);
                if (fname && !csilk_json_get(args, fname)) {
                    char err_msg[256];
                    snprintf(err_msg,
                             sizeof(err_msg),
                             "{\"error\":\"missing required parameter: %s\"}",
                             fname);
                    csilk_json_free(args);
                    csilk_json_free(snap.schema_copy);
                    return strdup(err_msg);
                }
            }
        }
        csilk_json_free(args);
        csilk_json_free(snap.schema_copy);
    }

    return snap.fn(args_json ? args_json : "{}", snap.user_data);
}

size_t
csilk_ai_tool_registry_get_count(csilk_ai_tool_registry_t* reg)
{
    if (!reg) {
        return 0;
    }
    return _csilk_ext_registry_count(reg->ext, reg, CSILK_EXT_NS_AI_TOOL);
}
