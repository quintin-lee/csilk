/**
 * @file mcp.h
 * @brief Model Context Protocol (MCP) Server and Client interfaces.
 *
 * Provides native support for Model Context Protocol (2024-11-05 specification),
 * allowing csilk workflows and tools to be exported to external LLMs/IDEs as
 * an MCP Server (via Stdio or SSE/HTTP), and consuming external MCP Servers as
 * an MCP Client.
 */

#ifndef CSILK_MCP_H
#define CSILK_MCP_H

#include "csilk/workflow/workflow.h"
#include "csilk/csilk.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct csilk_mcp_server_s csilk_mcp_server_t;
typedef struct csilk_mcp_client_s csilk_mcp_client_t;

/* --- MCP Server API --- */

/**
 * @brief Creates a new MCP Server instance.
 * @param name Server identification name.
 * @param version Server version string.
 * @return Pointer to newly allocated server, or NULL on failure.
 */
csilk_mcp_server_t* csilk_mcp_server_new(const char* name, const char* version);

/**
 * @brief Frees an MCP Server instance and its associated resources.
 * @param server The server instance to free.
 */
void csilk_mcp_server_free(csilk_mcp_server_t* server);

/**
 * @brief Registers a workflow tool to be exposed via MCP tools/list and tools/call.
 * @param server The server instance.
 * @param tool The workflow tool to register.
 * @return 0 on success, non-zero on failure.
 */
int csilk_mcp_server_register_tool(csilk_mcp_server_t* server, csilk_wf_tool_entry_t* tool);

/**
 * @brief Register a readable resource with the MCP server (exposed via
 *        `resources/list` and `resources/read`).
 *
 * @param server      MCP server handle.
 * @param uri         Unique resource URI (e.g. "file:///docs/readme.txt" or "csilk://schema").
 * @param name        Human-readable name.
 * @param mime_type   Optional MIME type (defaults to "text/plain").
 * @param static_text Optional static text returned on read (NULL when @p read_fn is used).
 * @param read_fn     Optional dynamic read callback (NULL when @p static_text is provided).
 * @param user_data   User context forwarded to @p read_fn.
 * @return 0 on success, -1 on invalid arguments / allocation failure.
 */
int csilk_mcp_server_register_resource(csilk_mcp_server_t* server,
                                       const char*         uri,
                                       const char*         name,
                                       const char*         mime_type,
                                       const char*         static_text,
                                       char* (*read_fn)(const char* uri, void* user_data),
                                       void* user_data);

/**
 * @brief Register a prompt template with the MCP server (exposed via
 *        `prompts/list` and `prompts/get`).
 *
 * @param server          MCP server handle.
 * @param name            Prompt name (e.g. "code_review").
 * @param description     Prompt description.
 * @param prompt_template Template string (supports `{{param}}` place-holders).
 * @return 0 on success, -1 on invalid arguments / allocation failure.
 */
int csilk_mcp_server_register_prompt(csilk_mcp_server_t* server,
                                     const char*         name,
                                     const char*         description,
                                     const char*         prompt_template);

/**
 * @brief Registers an AI workflow to be exposed via MCP tools/list and prompts.
 * @param server The server instance.
 * @param wf The workflow to register.
 * @return 0 on success, non-zero on failure.
 */
int csilk_mcp_server_register_workflow(csilk_mcp_server_t* server, csilk_wf_t* wf);

/**
 * @brief Registers a WASM module as an MCP server tool.
 *
 * Fails closed with errno=ENOTSUP: this package carries no WASM runtime, so
 * no executable handler exists for the module.
 *
 * @param server         MCP server handle.
 * @param wasm_filepath  Path to the .wasm file backing the tool.
 * @param tool_name      Tool name.
 * @param description    Tool description.
 * @return -1 with errno=ENOTSUP.
 */
int csilk_mcp_server_register_wasm_tool(csilk_mcp_server_t* server,
                                        const char*         wasm_filepath,
                                        const char*         tool_name,
                                        const char*         description);

/**
 * @brief Starts the MCP Server using non-blocking Stdio transport (stdin/stdout).
 * @param server The server instance.
 * @return 0 on success, non-zero on failure.
 */
int csilk_mcp_server_start_stdio(csilk_mcp_server_t* server);

/**
 * @brief Binds the MCP Server to a csilk web application using HTTP SSE transport.
 * @param server The server instance.
 * @param app The csilk application instance.
 * @param route_prefix Route prefix for SSE endpoints (e.g. "/mcp").
 * @return 0 on success, non-zero on failure.
 */
int
csilk_mcp_server_bind_app(csilk_mcp_server_t* server, csilk_app_t* app, const char* route_prefix);

/**
 * @brief Binds the MCP Server to a csilk web application using WebSocket transport.
 * @param server The server instance.
 * @param app The csilk application instance.
 * @param ws_path Route path for WebSocket endpoint (e.g. "/mcp/ws", or NULL for default "<route_prefix>/ws").
 * @return 0 on success, non-zero on failure.
 */
int csilk_mcp_server_bind_ws(csilk_mcp_server_t* server, csilk_app_t* app, const char* ws_path);

/**
 * @brief Require a bearer token on the HTTP/SSE/WebSocket MCP endpoints.
 *
 * When set, requests to the routes registered by csilk_mcp_server_bind_app()
 * or csilk_mcp_server_bind_ws() must carry `Authorization: Bearer <token>`;
 * requests without a matching token are rejected with 401.  HTTP transports
 * fail closed by default: without a token (and without
 * csilk_mcp_server_set_allow_anonymous()), every request is rejected.
 *
 * The token is copied.  Call before the server starts handling requests.
 *
 * @param server MCP server handle.
 * @param token  Bearer token, or NULL/"" to remove an existing token.
 * @return 0 on success, -1 on invalid arguments (NULL server or oversized token).
 */
int csilk_mcp_server_set_auth_token(csilk_mcp_server_t* server, const char* token);

/**
 * @brief Install a custom request authorizer for the HTTP MCP transports.
 *
 * The callback runs before handler dispatch and overrides token/anonymous
 * checks when it returns 0 (authorized); any other return rejects with 401.
 *
 * @param server     MCP server handle.
 * @param authorizer Callback receiving the request context, or NULL to clear.
 * @param user_data  Opaque pointer forwarded to @p authorizer.
 * @return 0 on success, -1 on invalid arguments.
 */
int csilk_mcp_server_set_authorizer(csilk_mcp_server_t* server,
                                    int (*authorizer)(csilk_ctx_t* c, void* user_data),
                                    void* user_data);

/**
 * @brief Explicitly allow unauthenticated access to the HTTP MCP transports.
 *
 * Only use for loopback-only or otherwise isolated deployments.  Has no
 * effect while an auth token or authorizer is configured.
 *
 * @param server MCP server handle.
 * @param allow  Non-zero to allow anonymous requests, 0 to fail closed.
 * @return 0 on success, -1 on invalid arguments.
 */
int csilk_mcp_server_set_allow_anonymous(csilk_mcp_server_t* server, int allow);

/* --- MCP Client API --- */

/**
 * @brief Connects to an external MCP Server via Stdio pipe.
 * @param command Executable command path.
 * @param argv Command-line arguments array (NULL-terminated).
 * @return Pointer to connected MCP client, or NULL on failure.
 */
csilk_mcp_client_t* csilk_mcp_client_connect_stdio(const char* command, char* const argv[]);

/**
 * @brief Connects to an external MCP Server via HTTP SSE endpoint.
 * @param sse_url SSE endpoint URL.
 * @return Pointer to connected MCP client, or NULL on failure.
 */
csilk_mcp_client_t* csilk_mcp_client_connect_sse(const char* sse_url);

/**
 * @brief Connects to an external MCP Server via WebSocket endpoint.
 * @param ws_url WebSocket endpoint URL.
 * @return Pointer to connected MCP client, or NULL on failure.
 */
csilk_mcp_client_t* csilk_mcp_client_connect_ws(const char* ws_url);

/**
 * @brief Frees an MCP Client instance and closes its connection.
 * @param client The client instance to free.
 */
void csilk_mcp_client_free(csilk_mcp_client_t* client);

/**
 * @brief Fetches tools from the remote MCP server and imports them into a workflow.
 * @param client The connected MCP client.
 * @param wf The target workflow to attach imported tools to.
 * @return Number of tools successfully imported, or negative error code on failure.
 */
int csilk_mcp_client_import_tools(csilk_mcp_client_t* client, csilk_wf_t* wf);

/**
 * @brief Call a tool on the connected MCP server (`tools/call`).
 *
 * @param client    Connected MCP client (stdio subprocess or HTTP endpoint).
 * @param tool_name Tool name registered on the remote server.
 * @param args_json JSON arguments object string (NULL treated as "{}").
 * @return Heap-allocated text/JSON result from the server (caller frees), or
 *         NULL / error JSON on failure.
 */
char* csilk_mcp_client_call_tool(csilk_mcp_client_t* client,
                                 const char*         tool_name,
                                 const char*         args_json);

/**
 * @brief Discover tools from the connected MCP server (`tools/list`) and
 *        register live proxy callbacks into an AI tool registry.
 *
 * Performs `initialize` (when not yet initialized) and `tools/list`, parses
 * each tool's `name`, `description`, and `inputSchema`, and registers a
 * dispatcher in @p reg that delegates `csilk_ai_tool_dispatch()` calls to
 * `csilk_mcp_client_call_tool()`.
 *
 * @param client Connected MCP client (must stay alive while @p reg dispatches
 *               the imported tools).
 * @param reg    Target AI tool registry.
 * @return Number of tools successfully registered (>= 0), or -1 on error.
 */
int csilk_mcp_client_import_to_registry(csilk_mcp_client_t* client, csilk_ai_tool_registry_t* reg);

/**
 * @brief Fetch prompts and resources from remote MCP server and inject them as system messages
 *        into an AI conversation context for distributed agent execution.
 * @param client Connected MCP client.
 * @param ctx AI context to inject into.
 * @return Number of context items injected (>= 0), or negative on failure.
 */
int csilk_mcp_client_inject_context(csilk_mcp_client_t* client, csilk_ai_context_t* ctx);

/* --- MCP Stdio Client Pool API --- */

/**
 * @brief Acquire an MCP stdio client associated with a specific key.
 *
 * If an idle client with matching key exists in the pool, it is reused.
 * Otherwise, a new client is spawned and pooled.
 *
 * @param key Unique key for client pooling (e.g. server command or "user:server").
 * @param command Executable command path.
 * @param argv Command-line arguments array (NULL-terminated).
 * @return Acquired MCP client pointer, or NULL on failure.
 */
csilk_mcp_client_t*
csilk_mcp_stdio_pool_acquire_keyed(const char* key, const char* command, char* const argv[]);

/**
 * @brief Acquire an MCP stdio client for a command from the pool.
 *
 * Equivalent to csilk_mcp_stdio_pool_acquire_keyed(command, command, argv).
 *
 * @param command Executable command path.
 * @param argv Command-line arguments array (NULL-terminated).
 * @return Acquired MCP client pointer, or NULL on failure.
 */
csilk_mcp_client_t* csilk_mcp_stdio_pool_acquire(const char* command, char* const argv[]);

/**
 * @brief Release an MCP stdio client back to the pool for reuse.
 *
 * If the client was pooled, marks it idle and keeps the process alive.
 * If the client was short-lived (not pooled), frees it immediately.
 *
 * @param client Client to release.
 */
void csilk_mcp_stdio_pool_release(csilk_mcp_client_t* client);

/**
 * @brief Evict idle clients whose inactivity exceeds ttl_seconds.
 *
 * @param ttl_seconds Inactivity threshold in seconds (<= 0 uses default 60s or env).
 * @return Number of evicted clients.
 */
int csilk_mcp_stdio_pool_evict_idle(int ttl_seconds);

/**
 * @brief Shut down all active and idle clients in the pool.
 *
 * @return Number of destroyed clients.
 */
int csilk_mcp_stdio_pool_shutdown(void);

/**
 * @brief Get total number of pooled clients.
 */
size_t csilk_mcp_stdio_pool_get_count(void);

/**
 * @brief Get number of idle pooled clients.
 */
size_t csilk_mcp_stdio_pool_get_idle_count(void);

#ifdef __cplusplus
}
#endif

#endif /* CSILK_MCP_H */
