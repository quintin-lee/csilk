#pragma once
/**
 * @file workflow.h
 * @brief AI Workflow engine for the csilk framework.
 * @deprecated Scheduled for external plugin extraction in SOVERSION 4 (v2.0).
 *
 * Provides a graph-based orchestration engine for AI pipelines and agents.
 * Supports sequential execution, parallel fan-out (via multi-input join
 * policies), conditional routing, agentic loops with feedback edges, and
 * built-in AI node handlers with LLM tool calling.
 *
 * ## Graph Model
 * The workflow is a directed acyclic (or cyclic) graph of nodes.  Each node
 * is a handler function (or a built-in AI node) that receives data from its
 * predecessors and emits data to its successors.  Edges can be:
 *   - Sequential (csilk_wf_bind): default routing, always fires.
 *   - Conditional (csilk_wf_on): fires only when output matches a string.
 *   - Loop-back (csilk_wf_on_loop): cycles but does NOT increment the target's
 *     incoming-edge counter (avoiding deadlock in AND-join logic).
 *   - Error fallback (csilk_wf_on_error): fires on handler failure.
 *   - Dynamic (csilk_wf_route): programmatic router callback decides the next
 *     node at runtime.
 *
 * ## Execution
 * csilk_wf_run starts execution asynchronously.  Entry nodes (nodes with 0
 * incoming edges or explicitly marked) fire immediately.  Results propagate
 * through the graph via the event loop.  WAL persistence enables crash
 * recovery via csilk_wf_resume.
 *
 * ## Thread Safety
 * Workflow definitions are read-only during execution (all mutation must
 * happen before csilk_wf_run).  The runtime is single-threaded on the
 * libuv event loop (libuv or io_uring).
 *
 * @copyright MIT License
 */

#include "csilk/core/types.h"
#include "csilk/workflow/grid.h"
#include "csilk/drivers/ai.h"
#include "csilk/drivers/ai/tool_registry.h"
#include "csilk/drivers/vector.h"

#ifndef CSILK_WASM_PLUGIN_T_DEFINED
#define CSILK_WASM_PLUGIN_T_DEFINED
typedef struct csilk_wasm_plugin_s csilk_wasm_plugin_t;
#endif

/**
 * @brief Generic HTTP handler serving the workflow visualization dashboard.
 *
 * Also registered in the runtime obs_registry under "workflow_ui" (GET /workflow/ui)
 * so applications can mount it via csilk_app_mount_route() or directly with
 * csilk_app_get().
 *
 * @param c Request context.
 */
void csilk_wf_ui_handler(csilk_ctx_t* c);

/** @brief Opaque handle for a workflow instance. */
typedef struct csilk_wf_s csilk_wf_t;

/** @brief Opaque handle for a workflow execution context. */
typedef struct csilk_wf_ctx_s csilk_wf_ctx_t;

/**
 * @brief Join policies for nodes with multiple incoming dependencies.
 */
typedef enum {
    CSILK_WF_JOIN_AND, /**< Default: Trigger only when ALL inputs arrive. */
    CSILK_WF_JOIN_OR   /**< Trigger when ANY input arrives. */
} csilk_wf_join_policy_t;

/**
 * @brief Generic data container for passing messages between workflow nodes.
 *
 * Every node receives a csilk_data_t as input and returns one as output.
 * The @p type string allows downstream nodes to switch behaviour based on
 * content type.  The optional @p free_fn callback lets the workflow engine
 * clean up heap-allocated values when the data is no longer needed.
 * The @p meta field is a catch-all for extra information (e.g., AI token
 * counts, timing metrics) and is NOT freed by the engine.
 */
typedef struct {
    char* type;             /**< MIME-like type identifier (e.g., "text/plain",
                             "application/json"). */
    void* value;            /**< Opaque data pointer.  Ownership semantics
                             depend on @p free_fn. */
    void (*free_fn)(void*); /**< Optional: called by the engine to free @p value
                             when the data is consumed.  NULL means the
                             engine does NOT take ownership. */
    void* meta;             /**< Optional metadata pointer (not freed by the
                             engine).  Common use: AI token usage stats. */
} csilk_data_t;

/** @brief Opaque type for a trace record of a single node execution. */
typedef struct csilk_wf_trace_node_s csilk_wf_trace_node_t;

/** @brief Opaque type for a complete execution trace of a workflow. */
typedef struct csilk_wf_trace_s csilk_wf_trace_t;

/**
 * @brief Dynamic router function signature.
 * @param input Data from the node that just finished.
 * @return ID of the next node to trigger, or NULL for default routing.
 */
typedef const char* (*csilk_wf_router_t)(csilk_data_t* input);

/**
 * @brief Configuration for built-in AI nodes.
 */
typedef struct {
    const char* model;                /**< AI model identifier. */
    const char* system_msg;           /**< Optional system prompt. */
    const char* prompt;               /**< User prompt (supports {{node.value}} templates). */
    double      temperature;
    int         max_tokens;
    int         stream;               /**< Enable token streaming to monitors. */
    int         max_history_messages; /**< Max messages to keep in history (0 =
                               unlimited). */
    /* Optional AI driver name (e.g. "openai", "ollama"). When NULL the built-in
     * "openai" driver is used.  Tests can inject a registered mock driver here to
     * exercise the AI node handler without a live API. */
    const char* driver;
} csilk_ai_config_t;

/**
 * @brief Configuration for built-in Vector Search nodes.
 */
typedef struct {
    csilk_ai_t*        ai;              /**< AI handle for generating embeddings. */
    const char*        embedding_model; /**< Model name for embeddings. */
    csilk_vector_db_t* db;              /**< Vector DB handle. */
    const char*        collection;      /**< Collection/Index name. */
    int                limit;           /**< Max results to return. */
    const char*        input_template;  /**< Optional template for embedding input. */
} csilk_vector_search_config_t;

/**
 * @brief Configuration for built-in ReAct Agent nodes.
 */
typedef struct {
    const char* model;          /**< AI model identifier. */
    const char* system_prompt;  /**< System prompt for ReAct reasoning. */
    const char* prompt;         /**< User prompt template. */
    int         max_iterations; /**< Max ReAct loop iterations (default 10). */
    double      temperature;
    int         max_tokens;
} csilk_agent_react_config_t;

/**
 * @brief Evaluator function signature for Reflexion nodes.
 * @param output Output text generated by the agent.
 * @param feedback_out Allocated pointer to store feedback string if evaluation fails.
 * @param user_data User data pointer.
 * @return 1 if output passes evaluation, 0 if it fails and needs reflection.
 */
typedef int (*csilk_reflexion_eval_fn)(const char* output, char** feedback_out, void* user_data);

/**
 * @brief Configuration for built-in Reflexion Agent nodes.
 */
typedef struct {
    const char*             model;           /**< AI model identifier. */
    const char*             prompt;          /**< Initial task prompt. */
    int                     max_reflections; /**< Max reflection iterations (default 3). */
    csilk_reflexion_eval_fn eval_fn;         /**< Custom output evaluation callback. */
    void*                   eval_user_data;  /**< Data for evaluation callback. */
} csilk_agent_reflexion_config_t;

/**
 * @brief Function signature for a workflow node handler.
 * @param ctx   Execution context (can be used for arena allocation).
 * @param input Input data from previous node(s).
 * @param user_data Opaque pointer passed during node creation.
 */
typedef csilk_data_t* (*csilk_wf_handler_t)(csilk_wf_ctx_t* ctx,
                                            csilk_data_t*   input,
                                            void*           user_data);

/** @brief Opaque handle for a single node in a workflow. */
typedef struct csilk_wf_node_s csilk_wf_node_t;

/* --- Memory Helpers (Arena-backed) --- */

/**
 * @brief Allocate a new data container managed by the workflow arena.
 * @param ctx  Execution context.
 * @param type Data type identifier (copied).
 * @param value Pointer to the data.
 * @return New data container.
 */
csilk_data_t* csilk_wf_data_new(csilk_wf_ctx_t* ctx, const char* type, void* value);

/**
 * @brief Duplicate a string using the workflow arena.
 * @param ctx Execution context.
 * @param s   Source string.
 * @return Copied string.
 */
char* csilk_wf_strdup(csilk_wf_ctx_t* ctx, const char* s);

/**
 * @brief Allocate memory from the workflow arena.
 * @param ctx  Execution context.
 * @param size Number of bytes.
 * @return Pointer to allocated memory.
 */
void* csilk_wf_alloc(csilk_wf_ctx_t* ctx, size_t size);

/**
 * @brief Set a short-term memory key-value pair in the workflow context.
 * @param ctx   Execution context.
 * @param key   Memory key string.
 * @param value Memory value string.
 */
void csilk_wf_ctx_set_memory(csilk_wf_ctx_t* ctx, const char* key, const char* value);

/**
 * @brief Get a short-term memory value by key from the workflow context.
 * @param ctx Execution context.
 * @param key Memory key string.
 * @return Value string allocated in context arena, or NULL if not found.
 */
const char* csilk_wf_ctx_get_memory(csilk_wf_ctx_t* ctx, const char* key);

/* --- Lifecycle --- */

/**
 * @brief Create a new AI workflow instance.
 * @param name Descriptive name for the workflow.
 * @return New workflow handle, or NULL on failure.
 * @deprecated Scheduled for external plugin extraction in SOVERSION 4 (v2.0).
 */
CSILK_DEPRECATED("csilk_workflow is scheduled for external plugin extraction in SOVERSION 4 (v2.0)")
csilk_wf_t* csilk_wf_new(const char* name);

/**
 * @brief Deallocate a workflow and all its nodes.
 * @param wf Workflow handle.
 */
void csilk_wf_free(csilk_wf_t* wf);

/**
 * @brief Add a node to the workflow.
 * @param wf        Workflow handle.
 * @param id        Unique ID for the node.
 * @param handler   Function to execute.
 * @param user_data Opaque pointer passed to the handler.
 * @return Handle to the created node, or NULL on failure.
 */
csilk_wf_node_t*
csilk_wf_add(csilk_wf_t* wf, const char* id, csilk_wf_handler_t handler, void* user_data);

/**
 * @brief Add a built-in AI node with template support.
 * @param wf     Workflow handle.
 * @param id     Unique ID.
 * @param config AI configuration (copied internally).
 * @return Node handle.
 */
csilk_wf_node_t* csilk_wf_add_ai(csilk_wf_t* wf, const char* id, const csilk_ai_config_t* config);

/**
 * @brief Add a built-in Vector Search node.
 *
 * This node takes text as input, generates an embedding using the provided
 * AI engine, and queries the Vector DB for similar documents.
 *
 * @param wf     Workflow handle.
 * @param id     Unique ID.
 * @param config Vector search configuration (copied internally).
 * @return Node handle.
 */
csilk_wf_node_t* csilk_wf_add_vector_search(csilk_wf_t*                         wf,
                                            const char*                         id,
                                            const csilk_vector_search_config_t* config);

/**
 * @brief Add a built-in ReAct Agent reasoning loop node.
 * @param wf     Workflow handle.
 * @param id     Unique node ID.
 * @param config ReAct Agent configuration (copied internally).
 * @return Node handle.
 */
csilk_wf_node_t*
csilk_wf_add_agent_react(csilk_wf_t* wf, const char* id, const csilk_agent_react_config_t* config);

/**
 * @brief Execute an autonomous multi-turn ReAct tool-calling loop using an AI driver.
 *
 * Drives the conversation: calls the AI model, parses tool_calls, invokes matching
 * tools from the registry, feeds tool results back as role="tool" messages, and
 * repeats until the model outputs final content or max_iterations is reached.
 *
 * @param ai AI driver instance.
 * @param model Model name (e.g. "gpt-4o" or "mock").
 * @param system_prompt Optional system instructions.
 * @param user_prompt Initial user prompt.
 * @param reg Tool registry containing available tools (may be NULL).
 * @param max_iterations Maximum turns (default 10).
 * @param on_chunk Optional streaming callback for tokens.
 * @param user_data Stream callback user context.
 * @param[out] out_final_text Allocated final response text (caller frees).
 * @return 0 on success, negative error code on failure.
 */
int csilk_ai_react_execute_loop(csilk_ai_t*               ai,
                                const char*               model,
                                const char*               system_prompt,
                                const char*               user_prompt,
                                csilk_ai_tool_registry_t* reg,
                                int                       max_iterations,
                                csilk_ai_stream_cb        on_chunk,
                                void*                     user_data,
                                char**                    out_final_text);

/**
 * @brief Add a built-in Reflexion (Self-Correction) Agent node.
 * @param wf     Workflow handle.
 * @param id     Unique node ID.
 * @param config Reflexion Agent configuration (copied internally).
 * @return Node handle.
 */
csilk_wf_node_t* csilk_wf_add_agent_reflexion(csilk_wf_t*                           wf,
                                              const char*                           id,
                                              const csilk_agent_reflexion_config_t* config);

/**
 * @brief Registers a WASM plugin step to a Workflow DAG.
 * @param wf Workflow handle.
 * @param node_id Unique node ID.
 * @param wasm_filepath Path to the .wasm file.
 * @return 0 on success, negative value on failure.
 */
int csilk_wf_add_wasm_node(csilk_wf_t* wf, const char* node_id, const char* wasm_filepath);

/**
 * @brief Register a preloaded WebAssembly plugin instance as a workflow DAG node.
 *
 * @param wf Workflow handle.
 * @param node_id Unique node ID.
 * @param plugin Preloaded WASM plugin instance (lifecycle owned by caller).
 * @param entry_func Name of exported function to execute.
 * @return 0 on success, negative value on failure.
 */
int csilk_wf_add_wasm_plugin_node(csilk_wf_t*          wf,
                                  const char*          node_id,
                                  csilk_wasm_plugin_t* plugin,
                                  const char*          entry_func);

/* --- Agent Long-Term Memory Store --- */

/** @brief Opaque handle for Agent Long-Term Memory Store. */
typedef struct csilk_agent_memory_s csilk_agent_memory_t;

/**
 * @brief Create a long-term memory store backed by AI Embeddings & Vector DB.
 * @param ai AI model handle for embedding generation.
 * @param embedding_model Model name (e.g., "text-embedding-ada-002").
 * @param db Vector DB handle.
 * @param collection Collection name.
 * @return Memory store handle.
 */
csilk_agent_memory_t* csilk_agent_memory_new(csilk_ai_t*        ai,
                                             const char*        embedding_model,
                                             csilk_vector_db_t* db,
                                             const char*        collection);

/**
 * @brief Store a semantic memory entry into long-term memory.
 * @param mem Memory store handle.
 * @param id Memory ID string (UUID or custom).
 * @param text Content text to embed and store.
 * @param metadata_json Optional JSON metadata string.
 * @return 0 on success, -1 on failure.
 */
int csilk_agent_memory_store(csilk_agent_memory_t* mem,
                             const char*           id,
                             const char*           text,
                             const char*           metadata_json);

/**
 * @brief Recall similar semantic memories given a text query.
 * @param mem Memory store handle.
 * @param query Query text string.
 * @param limit Max results to recall.
 * @param res [out] Vector search response.
 * @return 0 on success, -1 on failure.
 */
int csilk_agent_memory_recall(csilk_agent_memory_t*           mem,
                              const char*                     query,
                              int                             limit,
                              csilk_vector_search_response_t* res);

/**
 * @brief Free the Agent memory store handle.
 */
void csilk_agent_memory_free(csilk_agent_memory_t* mem);

/* --- Multi-Agent Task Dispatcher --- */

/**
 * @brief Publish an Agent sub-task to an MQ topic for parallel Multi-Agent execution.
 * @param wf Workflow definition handle.
 * @param topic MQ topic (e.g., "agent.task.code").
 * @param task_json JSON task payload string.
 * @return 0 on success, -1 on failure.
 */
int csilk_agent_publish_task(csilk_wf_t* wf, const char* topic, const char* task_json);

/**
 * @brief Add a Worker Agent node that listens on an MQ topic for sub-tasks.
 * @param wf Workflow handle.
 * @param id Unique node ID.
 * @param topic MQ topic to listen on.
 * @param handler Node handler callback when a sub-task is received.
 * @param user_data User context.
 * @return Node handle.
 */
csilk_wf_node_t* csilk_wf_add_agent_worker(
    csilk_wf_t* wf, const char* id, const char* topic, csilk_wf_handler_t handler, void* user_data);

/* --- Human-in-the-Loop (HITL) Agent Nodes --- */

/**
 * @brief Human Approval decision for HITL Agent nodes.
 */
typedef enum {
    CSILK_HITL_APPROVED,
    CSILK_HITL_REJECTED,
    CSILK_HITL_REQUIRES_HUMAN
} csilk_hitl_decision_t;

/**
 * @brief Evaluator function for Agent Human-In-The-Loop nodes.
 * @param output Output text generated by the agent.
 * @param user_data User context pointer.
 * @return CSILK_HITL_APPROVED if safe to auto-proceed, or CSILK_HITL_REQUIRES_HUMAN if human pause is needed.
 */
typedef csilk_hitl_decision_t (*csilk_agent_hitl_eval_fn)(const char* output, void* user_data);

/**
 * @brief Configuration for built-in Agent HITL (Human-in-the-Loop) nodes.
 */
typedef struct {
    const char*              model;          /**< AI model identifier. */
    const char*              prompt;         /**< Prompt template. */
    csilk_agent_hitl_eval_fn eval_fn;        /**< Risk / Approval evaluation callback. */
    void*                    eval_user_data; /**< User context for eval_fn. */
} csilk_agent_hitl_config_t;

/**
 * @brief Add a built-in Agent HITL (Human-in-the-Loop) node to the workflow.
 * @param wf     Workflow handle.
 * @param id     Unique node ID.
 * @param config HITL configuration (copied internally).
 * @return Node handle.
 */
csilk_wf_node_t*
csilk_wf_add_agent_hitl(csilk_wf_t* wf, const char* id, const csilk_agent_hitl_config_t* config);

/* --- Tool Calling --- */

/**
 * @brief Function signature for a workflow tool.
 * @param args_json JSON string of arguments provided by the LLM.
 * @param user_data Opaque pointer passed during registration.
 * @return JSON string or text result (caller will free).
 */
typedef char* (*csilk_wf_tool_fn)(const char* args_json, void* user_data);

/**
 * @brief A single tool entry — corresponds to one OpenAI-compatible
 *        "function" tool.  Used both for static registration and dynamic
 *        discovery.
 *
 * For dynamically-discovered tools, the name and description strings must
 * be heap-allocated; the workflow engine takes ownership and will free them
 * after the AI node completes.
 */
typedef struct {
    char*            name;            /**< Tool name exposed to the LLM. */
    char*            description;     /**< Human-readable description (for tool schema). */
    char*            parameters_json; /**< JSON Schema string for the tool's parameters. */
    csilk_wf_tool_fn fn;              /**< C callback invoked for tool execution. */
    void*            user_data;       /**< Opaque context forwarded to @p fn. */
} csilk_wf_tool_entry_t;

/**
 * @brief Register a tool that AI nodes can call.
 * @param wf Workflow handle.
 * @param name Function name exposed to the LLM.
 * @param description Description of what the tool does.
 * @param parameters_json JSON Schema string for the arguments.
 * @param fn C function to execute.
 * @param user_data Context for the function.
 */
void csilk_wf_register_tool(csilk_wf_t*      wf,
                            const char*      name,
                            const char*      description,
                            const char*      parameters_json,
                            csilk_wf_tool_fn fn,
                            void*            user_data);

/**
 * @brief Dynamic tool discovery callback (MCP-like protocol).
 *
 * Invoked each time an AI node builds its tool list. The workflow's
 * statically-registered tools are provided as read-only context; the
 * callback can augment them with dynamically-discovered tools (e.g.,
 * from remote MCP servers, plugins, or service registries).
 *
 * Implementation notes:
 * - The @p discovered_out array and its name/description strings must be
 *   heap-allocated. They are freed by the workflow engine after the AI
 *   node completes.
 * - On name collision, statically-registered tools take precedence.
 * - The callback may return 0 tools (set @p discovered_count_out to 0
 *   and @p discovered_out to NULL).
 * - Runs on the thread pool — blocking I/O (HTTP calls, DB queries) is
 *   acceptable here.
 *
 * @param wf             Workflow handle.
 * @param static_tools   Statically-registered tools (read-only).
 * @param static_count   Number of static tools.
 * @param[out] discovered_out      Heap-allocated array of discovered tools.
 * @param[out] discovered_count_out Number of discovered tools.
 * @param user_data      Opaque pointer from csilk_wf_set_tool_discovery.
 * @return 0 on success, -1 on failure (static tools still work). */
typedef int (*csilk_wf_tool_discovery_fn)(csilk_wf_t*                  wf,
                                          const csilk_wf_tool_entry_t* static_tools,
                                          size_t                       static_count,
                                          csilk_wf_tool_entry_t**      discovered_out,
                                          size_t*                      discovered_count_out,
                                          void*                        user_data);

/**
 * @brief Set a dynamic tool discovery callback.
 *
 * When set, every AI node in the workflow will call @p discovery before
 * sending the tool list to the LLM.  This enables MCP-server integration,
 * dynamic plugin loading, and other late-binding tool scenarios.
 *
 * @param wf        Workflow handle.
 * @param discovery Discovery callback (NULL to disable).
 * @param user_data Opaque pointer passed to the callback on each invocation.
 */
void
csilk_wf_set_tool_discovery(csilk_wf_t* wf, csilk_wf_tool_discovery_fn discovery, void* user_data);

/**
 * @brief Get a node by ID.
 * @param wf Workflow handle.
 * @param id Node ID.
 * @return Node handle or NULL if not found.
 */
csilk_wf_node_t* csilk_wf_get_node(csilk_wf_t* wf, const char* id);

/**
 * @brief Mark a node as an entry point for the workflow.
 * @param node     Node handle.
 * @param is_entry Non-zero to mark as entry, 0 to unmark.
 * @note By default, nodes with 0 incoming edges are entries. Use this
 *       to explicitly start a node that is also part of a loop.
 */
void csilk_wf_node_set_entry(csilk_wf_node_t* node, int is_entry);

/* --- Connections --- */

/**
 * @brief Bind two nodes sequentially (default routing).
 * @param from Source node.
 * @param to   Destination node.
 */
void csilk_wf_bind(csilk_wf_node_t* from, csilk_wf_node_t* to);

/**
 * @brief Add a conditional route between nodes.
 * @param from      Source node.
 * @param condition Result string that triggers this route (e.g., "fail").
 * @param to        Destination node.
 */
void csilk_wf_on(csilk_wf_node_t* from, const char* condition, csilk_wf_node_t* to);

/**
 * @brief Add a loop-back / feedback route between nodes.
 * @param from      Source node.
 * @param condition Result string that triggers this route.
 * @param to        Destination node (typically an earlier node).
 * @note Unlike csilk_wf_on, this does NOT increment the 'to' node's
 *       incoming dependency count, preventing deadlocks in join logic.
 */
void csilk_wf_on_loop(csilk_wf_node_t* from, const char* condition, csilk_wf_node_t* to);

/**
 * @brief Add an error fallback route.
 * @param from   Source node.
 * @param target Destination node triggered if the source handler fails.
 */
void csilk_wf_on_error(csilk_wf_node_t* from, csilk_wf_node_t* target);

/**
 * @brief Set a dynamic router for a node.
 * @param node   Node handle.
 * @param router Function that determines the next node based on output.
 */
void csilk_wf_route(csilk_wf_node_t* node, csilk_wf_router_t router);

/**
 * @brief Set the join policy for a node.
 * @param node   Node handle.
 * @param policy AND (default) or OR.
 */
void csilk_wf_node_set_join(csilk_wf_node_t* node, csilk_wf_join_policy_t policy);

/**
 * @brief Mark a node as interactive (requires human signal to proceed).
 * @param node           Node handle.
 * @param is_interactive Non-zero to enable interactive mode.
 */
void csilk_wf_node_set_interactive(csilk_wf_node_t* node, int is_interactive);

/**
 * @brief Set an expected JSON Schema for a node's output.
 * @param node   Node handle.
 * @param schema JSON Schema string (NULL to disable).
 */
void csilk_wf_node_set_schema(csilk_wf_node_t* node, const char* schema);

/**
 * @brief Signal a paused workflow to continue.
 * @param wf       Workflow definition.
 * @param exec_id  Execution ID of the paused workflow.
 * @param input    Optional replacement input (e.g., human-edited prompt).
 * @param callback Callback for when the resumed workflow finishes.
 */
void csilk_wf_signal_continue(csilk_wf_t*   wf,
                              const char*   exec_id,
                              csilk_data_t* input,
                              void (*callback)(csilk_data_t* result));

/**
 * @brief Set custom user_data free callback for a node.
 * @param node    Node handle.
 * @param free_fn Custom destructor function for user_data.
 */
void csilk_wf_node_set_free(csilk_wf_node_t* node, void (*free_fn)(void*));

/**
 * @brief Set a timeout for a specific node.
 * @param node       Node handle.
 * @param timeout_ms Timeout in milliseconds (0 for no timeout).
 */
void csilk_wf_node_set_timeout(csilk_wf_node_t* node, int timeout_ms);

/**
 * @brief Set a global TTL for the workflow execution.
 * @param wf      Workflow handle.
 * @param ttl_sec TTL in seconds (0 for no limit).
 */
void csilk_wf_set_ttl(csilk_wf_t* wf, int ttl_sec);

/**
 * @brief Set automatic retry policy for a specific node.
 * @param node           Node handle.
 * @param max_retries    Maximum number of retry attempts.
 * @param retry_delay_ms Delay before each retry.
 */
void csilk_wf_node_set_retry(csilk_wf_node_t* node, int max_retries, int retry_delay_ms);

/**
 * @brief Mark a node for remote execution via MQ.
 * @param node      Node handle.
 * @param is_remote Non-zero to offload to remote worker.
 */
void csilk_wf_node_set_remote(csilk_wf_node_t* node, int is_remote);

/**
 * @brief Enable distributed execution by bridging workflow with an MQ.
 * @param wf Workflow handle.
 * @param mq MQ handle for task distribution.
 */
void csilk_wf_enable_distributed(csilk_wf_t* wf, csilk_mq_t* mq);

/* --- Execution --- */

/**
 * @brief Enable WAL persistence for a workflow definition.
 * @param wf Workflow handle.
 * @param wal_dir Directory to store execution logs.
 */
void csilk_wf_set_persistence(csilk_wf_t* wf, const char* wal_dir);

/**
 * @brief Run the workflow asynchronously.
 * @param wf       Workflow handle.
 * @param input    Initial input data.
 * @param callback Callback invoked when the workflow completes or exits.
 * @return Unique Execution ID (string). Caller must not free.
 */
const char*
csilk_wf_run(csilk_wf_t* wf, csilk_data_t* input, void (*callback)(csilk_data_t* result));

/**
 * @brief Resume an interrupted workflow execution from a WAL file.
 * @param wf Workflow definition.
 * @param exec_id The execution ID to resume.
 * @param callback Callback for when the resumed workflow finishes.
 */
void csilk_wf_resume(csilk_wf_t* wf, const char* exec_id, void (*callback)(csilk_data_t* result));

/**
 * @brief Run workflow and generate a trace.
 * @param wf Workflow handle.
 * @param input Initial input.
 * @param callback Callback receiving final result and the full trace.
 */
void csilk_wf_run_traced(csilk_wf_t*   wf,
                         csilk_data_t* input,
                         void (*callback)(csilk_data_t* result, csilk_wf_trace_t* trace));

/**
 * @brief Convert a trace object to a JSON string.
 * @return JSON string (caller must free).
 */
char* csilk_wf_trace_to_json(const csilk_wf_trace_t* trace);

/**
 * @brief Free a trace object.
 */
void csilk_wf_trace_free(csilk_wf_trace_t* trace);

/* --- Declarative API --- */

/**
 * @brief Register a global handler for use in declarative workflows.
 * @param name    Unique name (matches 'handler' key in YAML/JSON).
 * @param handler Function pointer.
 */
void csilk_wf_register_handler(const char* name, csilk_wf_handler_t handler);

/**
 * @brief Load a workflow definition from a YAML file.
 * @param path Path to the .yaml or .yml file.
 * @return Workflow handle, or NULL on failure.
 */
csilk_wf_t* csilk_wf_load_yaml(const char* path);

/**
 * @brief Create a workflow from a JSON string.
 */
csilk_wf_t* csilk_wf_from_json(const char* json);

/* --- Visualization --- */

/**
 * @brief Export the workflow graph as a Mermaid string.
 * @param wf Workflow handle.
 * @return Heap-allocated Mermaid code (caller must free).
 */
char* csilk_wf_to_mermaid(csilk_wf_t* wf);

/* --- Monitoring --- */

/**
 * @brief Register a WebSocket connection to receive live workflow updates.
 * @param wf Workflow handle.
 * @param c  Request context (must be upgraded to WebSocket).
 */
void csilk_wf_register_monitor(csilk_wf_t* wf, csilk_ctx_t* c);

/**
 * @brief Unregister a WebSocket connection from workflow updates.
 * @param wf Workflow handle.
 * @param c  Request context to unregister.
 */
void csilk_wf_unregister_monitor(csilk_wf_t* wf, csilk_ctx_t* c);

/**
 * @brief Set a maximum token budget for the workflow.
 * @param wf         Workflow handle.
 * @param max_tokens Maximum total tokens (prompt + completion) allowed.
 */
void csilk_wf_set_budget(csilk_wf_t* wf, int max_tokens);

/* --- Grid Coordination --- */

/**
 * @brief Attach a decentralized multi-agent work-stealing grid to a workflow instance.
 * @param wf Workflow handle.
 * @param grid Grid handle (lifecycle managed independently).
 * @return 0 on success, -1 on failure.
 */
int csilk_wf_set_grid(csilk_wf_t* wf, csilk_wf_grid_t* grid);

/**
 * @brief Get the attached multi-agent work-stealing grid.
 * @param wf Workflow handle.
 * @return Attached grid pointer, or NULL if none attached.
 */
csilk_wf_grid_t* csilk_wf_get_grid(const csilk_wf_t* wf);

/**
 * @brief Submit a task slice to the workflow's attached grid.
 * @param wf Workflow handle.
 * @param task_id Unique task slice ID.
 * @param payload Task payload buffer.
 * @param payload_len Payload length in bytes.
 * @return 0 on success, -1 if wf has no grid or push fails.
 */
int csilk_wf_submit_grid_task(csilk_wf_t* wf,
                              const char* task_id,
                              const char* payload,
                              size_t      payload_len);

/**
 * @brief Poll a ready task slice from the workflow's attached grid.
 * @param wf Workflow handle.
 * @param out_task_id Output buffer for task slice ID.
 * @param max_id_len Capacity of output buffer.
 * @return 0 on success, -1 if wf has no grid or queue is empty.
 */
int csilk_wf_poll_grid_task(csilk_wf_t* wf, char* out_task_id, size_t max_id_len);
