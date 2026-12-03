/**
 * @file mcp_internal.h
 * @brief Internal data structures and JSON-RPC 2.0 frames for MCP.
 */

#ifndef CSILK_MCP_INTERNAL_H
#define CSILK_MCP_INTERNAL_H

#include "csilk/core/json/json.h"
#include <stddef.h>
#include <stdint.h>

#include "csilk/protocols/mcp.h"
#include "csilk/core/sync.h"

/* Standard MCP Error Codes */
#define CSILK_MCP_PARSE_ERROR -32700
#define CSILK_MCP_INVALID_REQUEST -32600
#define CSILK_MCP_METHOD_NOT_FOUND -32601
#define CSILK_MCP_INVALID_PARAMS -32602
#define CSILK_MCP_INTERNAL_ERROR -32603

/**
 * @brief Represents a parsed JSON-RPC 2.0 message frame.
 */
typedef struct {
    char          jsonrpc[8]; /* Must be "2.0" */
    csilk_json_t* id;         /* Number, String, or NULL (notification) */
    char*         method;     /* Method name string */
    csilk_json_t* params;     /* Parameters object or array */
    csilk_json_t* result;     /* Response payload */
    csilk_json_t* error;      /* { "code": int, "message": string, "data": optional } */
} csilk_mcp_msg_t;

typedef struct {
    char* uri;
    char* name;
    char* mime_type;
    char* static_text;
    char* (*read_fn)(const char* uri, void* user_data);
    void* user_data;
} csilk_mcp_resource_entry_t;

typedef struct {
    char* name;
    char* description;
    char* prompt_template;
} csilk_mcp_prompt_entry_t;

/**
 * @brief Internal MCP Server structure.
 */
struct csilk_mcp_server_s {
    char                         name[128];
    char                         version[32];
    csilk_wf_tool_entry_t**      tools;
    size_t                       tool_count;
    csilk_mcp_resource_entry_t** resources;
    size_t                       resource_count;
    csilk_mcp_prompt_entry_t**   prompts;
    size_t                       prompt_count;
    csilk_wf_t**                 workflows;
    size_t                       workflow_count;
    csilk_mutex_t                mutex;
    /* Transport authentication.  HTTP/SSE/WS handlers fail closed unless a
     * token is configured or anonymous access was explicitly enabled. */
    char auth_token[256];
    int  allow_anonymous;
    int (*authorizer)(csilk_ctx_t* c, void* user_data);
    void* authorizer_user_data;
};

/**
 * @brief Internal MCP Client structure.
 */
struct csilk_mcp_client_s {
    char          server_name[128];
    char          server_version[32];
    char*         command;
    char**        argv;
    int           is_stdio;
    int           is_ws;
    int           pipe_fd[2]; /* [0]: read (from child stdout), [1]: write (to child stdin) */
    int           child_pid;
    int           initialized;
    int64_t       next_id;
    char          sse_url[256];
    char          ws_url[256];
    char**        imported_names;
    size_t        imported_count;
    csilk_mutex_t mutex;
};

/* --- Internal Helper Declarations --- */

CSILK_INTERNAL csilk_mcp_msg_t*
                     _csilk_mcp_msg_parse(const char* buf, size_t len, csilk_arena_t* arena);
CSILK_INTERNAL char* _csilk_mcp_msg_serialize(const csilk_mcp_msg_t* msg, csilk_arena_t* arena);
CSILK_INTERNAL csilk_mcp_msg_t*
_csilk_mcp_msg_create_error(csilk_json_t* id, int code, const char* message);
CSILK_INTERNAL csilk_mcp_msg_t* _csilk_mcp_msg_create_response(csilk_json_t* id,
                                                               csilk_json_t* result);
CSILK_INTERNAL void             _csilk_mcp_msg_destroy(csilk_mcp_msg_t* msg, csilk_arena_t* arena);

#endif /* CSILK_MCP_INTERNAL_H */
