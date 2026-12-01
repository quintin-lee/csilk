/**
 * @file ai.c
 * @brief AI unified interface engine implementation.
 *
 * Architecture: Facade pattern over pluggable AI driver backends (OpenAI,
 * Ollama, etc.). The global driver registry is populated once at first use
 * via lazy initialization. Each csilk_ai_t instance wraps a single driver
 * with its private state.
 *
 * The module provides both synchronous (blocking) and asynchronous (I/O
 * thread-pool) variants for chat completions and embeddings. Chat requests
 * include automatic retry with exponential backoff for transient failures
 * (network errors, rate limits, server errors).
 *
 * A context helper manages sliding-window conversation history for multi-turn
 * interactions. Memory for async operations is heap-allocated and freed in
 * the after-work callback on the main loop thread.
 *
 * @copyright MIT License
 */

#include "ai_internal.h"
#include "csilk/drivers/ai.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <csilk/core/sys_io.h>

#include "csilk/core/json/json.h"
#include "csilk/core/log.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/csilk.h"

/* --- Capability adapter & global AI driver registry --- */
typedef struct {
    int (*attach)(csilk_ctx_t* ctx, const void* trace);
} ai_trace_cap_ops_t;

static const csilk_ai_driver_t* g_drivers[MAX_DRIVERS];
static size_t                   g_driver_count = 0;

/* Forward declarations for default drivers */
extern void _csilk_ai_openai_init_driver(void);
extern void _csilk_ai_ollama_init_driver(void);
extern void _csilk_ai_anthropic_init_driver(void);

/** @brief Global registry of AI driver implementations.
 *  Populated once during the first csilk_ai_new() call via lazy init of
 *  the built-in drivers (OpenAI, Ollama). Not thread-safe for concurrent
 *  registration — all registration happens during the single-threaded
 *  startup phase. */
/** @brief Opaque AI engine handle wrapping a single driver backend.
 *  Each instance pairs a driver vtable with its private initialization
 *  state (API credentials, connection pool, etc.). Created via
 *  csilk_ai_new() and freed via csilk_ai_free(). Not thread-safe for
 *  concurrent use from multiple threads. */
struct csilk_ai_s {
    const csilk_ai_driver_t* driver;       /**< Driver vtable (init, chat, embeddings, free). */
    void*                    driver_state; /**< Driver-private state (API key, base URL, etc.). */
};

static void
ai_ensure_default_drivers(void)
{
    static int initialized = 0;
    static int in_init = 0;
    if (initialized || in_init) {
        return;
    }
    in_init = 1;
    _csilk_ai_register_observability();
    CSILK_LOG_D("Lazy-initializing default AI drivers (OpenAI, Ollama, Anthropic)...");
    _csilk_ai_openai_init_driver();
    _csilk_ai_ollama_init_driver();
    _csilk_ai_anthropic_init_driver();
    in_init = 0;
    initialized = 1;
}

/** @brief Register an AI driver implementation in the global registry.
 *  Called during driver module initialization (e.g.,
 * _csilk_ai_openai_init_driver()). Silently ignores registration if the registry
 * is full.
 *  @param driver Driver vtable with name, init, chat, embeddings, free. */
void
csilk_ai_register_driver(const csilk_ai_driver_t* driver)
{
    if (!driver || !driver->name) {
        return;
    }
    ai_ensure_default_drivers();
    for (size_t i = 0; i < g_driver_count; i++) {
        if (strcmp(g_drivers[i]->name, driver->name) == 0) {
            g_drivers[i] = driver;
            return;
        }
    }
    if (g_driver_count < MAX_DRIVERS) {
        g_drivers[g_driver_count++] = driver;
        CSILK_LOG_I("Registered AI driver: '%s'", driver->name);
    } else {
        CSILK_LOG_E("Failed to register AI driver '%s': registry is full", driver->name);
    }
}

/** @brief Linear search of the global driver registry by name.
 *  @param name Driver name (e.g., "openai", "ollama").
 *  @return Pointer to the driver vtable, or NULL if not found. */
static const csilk_ai_driver_t*
find_driver(const char* name)
{
    ai_ensure_default_drivers();
    for (size_t i = 0; i < g_driver_count; i++) {
        if (strcmp(g_drivers[i]->name, name) == 0) {
            return g_drivers[i];
        }
    }
    return NULL;
}

/** @brief Create a new AI engine instance bound to a specific driver backend.
 *
 *  On the very first call, lazy-initializes the built-in driver registry
 *  (OpenAI and Ollama). Subsequent calls reuse the already-registered drivers.
 *  If the named driver is not found or its init() fails, returns NULL.
 *
 *  @param driver_name Backend name (e.g., "openai", "ollama").
 *  @param api_key     API key for authentication (e.g., OpenAI API key).
 *  @param base_url    Optional custom base URL (NULL for driver default).
 *  @return Newly allocated csilk_ai_t, or NULL on failure.
 *  @note The caller owns the returned handle and must free with
 * csilk_ai_free(). On allocation failure, the driver state is freed internally
 * to avoid leaks. */
csilk_ai_t*
csilk_ai_new(const char* driver_name, const char* api_key, const char* base_url)
{
    ai_ensure_default_drivers();

    const csilk_ai_driver_t* driver = find_driver(driver_name);
    if (!driver) {
        CSILK_LOG_E("Failed to create AI instance: driver '%s' not found", driver_name);
        return NULL;
    }

    void* state = driver->init(api_key, base_url);
    if (!state) {
        CSILK_LOG_E("Failed to initialize AI driver '%s' state (base_url: %s)",
                    driver_name,
                    base_url ? base_url : "default");
        return NULL;
    }

    csilk_ai_t* ai = malloc(sizeof(csilk_ai_t));
    if (!ai) {
        CSILK_LOG_E("Failed to allocate memory for AI instance (driver: '%s')", driver_name);
        driver->free(state);
        return NULL;
    }

    ai->driver = driver;
    ai->driver_state = state;
    CSILK_LOG_I("AI instance successfully created using driver '%s' (base_url: %s)",
                driver_name,
                base_url ? base_url : "default");
    return ai;
}

/** @brief Send a chat completion request with automatic retry on transient
 *  failures.
 *
 *  Algorithm:
 *  1. Zero out the response struct for each attempt.
 *  2. Call the driver's chat() implementation.
 *  3. On success (status == 0), return immediately.
 *  4. On failure, check the error message for known transient error patterns
 *     (CURL transport errors, HTTP 429 rate limit, 502/503 server errors).
 *  5. If retryable and attempts remain, sleep with exponential backoff
 *     (1s, 2s) and retry. Non-retryable errors break immediately.
 *
 *  @param ai  AI engine handle (must not be NULL).
 *  @param req Chat request parameters (model, messages, temperature, tools).
 *  @param res [out] Receives the chat response, including content, tool calls,
 *              and token usage. Zeroed on each retry attempt.
 *  @return 0 on success, -1 if all retries are exhausted or parameters invalid.
 *  @note Not thread-safe. The caller must serialize access to the same
 *        csilk_ai_t handle. */
int
csilk_ai_chat(csilk_ai_t* ai, const csilk_ai_chat_request_t* req, csilk_ai_chat_response_t* res)
{
    if (!ai || !req || !res) {
        CSILK_LOG_E("Invalid arguments provided to csilk_ai_chat");
        return -1;
    }

    char span_name[128];
    snprintf(span_name, sizeof(span_name), "AI:chat %s", req->model ? req->model : "default");
    void* span = csilk_trace_span_start(span_name);

    uint64_t start = csilk_io_hrtime();
    _csilk_ai_metrics_inc_requests();

    CSILK_LOG_D("AI chat request initiated. Model: '%s', Messages count: %zu, Tools count: %zu",
                req->model ? req->model : "default",
                req->message_count,
                req->tool_count);

    int retries = 0;
    int max_retries = 2;
    int status = -1;

    while (retries <= max_retries) {
        memset(res, 0, sizeof(*res));
        status = ai->driver->chat(ai->driver_state, req, res);

        if (status == 0) {
            break;
        }

        /* Retry only on transient errors: network issues (CURL),
       rate limits (429), or temporary server unavailability (502/503). */
        if (res->error_message &&
            (strstr(res->error_message, "CURL error") || strstr(res->error_message, "429") ||
             strstr(res->error_message, "502") || strstr(res->error_message, "503"))) {
            retries++;
            if (retries <= max_retries) {
                /* Exponential backoff: 1s, then 2s. This avoids thundering herd
           on rate-limited endpoints. */
                unsigned int wait_ms = (unsigned int)(1000 * (1 << (retries - 1)));
                CSILK_LOG_W("AI chat transient failure: '%s'. Retrying in %u ms "
                            "(attempt %d/%d)...",
                            res->error_message,
                            wait_ms,
                            retries,
                            max_retries);
                csilk_io_sleep(wait_ms);
                csilk_ai_chat_response_free(res);
                continue;
            }
        }
        break;
    }

    uint64_t duration = (csilk_io_hrtime() - start) / 1000; // us
    _csilk_ai_metrics_record_result(
        duration, status == 0, res->total_tokens, res->prompt_tokens, res->completion_tokens);

    if (status == 0) {
        CSILK_LOG_I("AI chat request succeeded. Model: '%s', Prompt tokens: %d, Completion "
                    "tokens: %d, Total tokens: %d, Duration: %.2f ms",
                    req->model ? req->model : "default",
                    res->prompt_tokens,
                    res->completion_tokens,
                    res->total_tokens,
                    (double)duration / 1000.0);
    } else {
        CSILK_LOG_E("AI chat request failed after %d attempts. Model: '%s', Error: %s",
                    retries + 1,
                    req->model ? req->model : "default",
                    res->error_message ? res->error_message : "Unknown error");
    }

    _csilk_ai_broadcast("ai_chat",
                        req->model,
                        status,
                        res->prompt_tokens,
                        res->completion_tokens,
                        duration,
                        res->error_message);

    csilk_trace_span_end(span, status == 0 ? 1 : 2);
    return status;
}

int
csilk_ai_chat_ctx(csilk_ai_t*                    ai,
                  csilk_ctx_t*                   ctx,
                  const csilk_ai_chat_request_t* req,
                  csilk_ai_chat_response_t*      res)
{
    if (!ai || !req || !res) {
        return -1;
    }
    uint64_t t0 = csilk_io_hrtime();
    int      rc = csilk_ai_chat(ai, req, res);
    uint64_t t1 = csilk_io_hrtime();
    uint64_t latency_ms = (t1 > t0) ? (t1 - t0) / 1000000ULL : 0;

    if (ctx) {
        csilk_ai_trace_t* trace = csilk_ai_trace_new(0, 0);
        if (trace) {
            csilk_ai_trace_set_provider(
                trace, ai->driver ? ai->driver->name : "ai", req->model ? req->model : "default");
            trace->latency_ms = (double)latency_ms;
            if (rc == 0) {
                trace->prompt_tokens = res->prompt_tokens;
                trace->completion_tokens = res->completion_tokens;
                trace->total_tokens = res->total_tokens;
            }
            const ai_trace_cap_ops_t* trace_ops =
                (const ai_trace_cap_ops_t*)csilk_plugin_get_capability(CSILK_CAP_AI_TRACE_ATTACH);
            if (trace_ops && trace_ops->attach) {
                trace_ops->attach(ctx, trace);
            }
            csilk_ctx_defer(ctx, (void (*)(void*))csilk_ai_trace_free, trace);
        }
    }
    return rc;
}

/** @brief Per-async-chat-request context passed between the work callback
 *  (on a thread-pool thread) and the after-work callback (on the main loop
 *  thread). Keeps the response and request copy on the heap so it survives across threads
 *  without data races on the caller's stack or arena. */
typedef struct {
    csilk_ai_t*              ai;            /**< AI engine handle. */
    csilk_ai_chat_request_t  req_copy;      /**< Deep-copied request parameters. */
    csilk_ai_message_t*      messages_copy; /**< Cloned messages array. */
    csilk_ai_chat_response_t res;           /**< Response buffer (filled by worker). */
    csilk_ai_chat_async_cb   cb;            /**< Completion callback. */
    void*                    user_data;     /**< Opaque user context for callback. */
    int                      status;        /**< Result code from csilk_ai_chat(). */
} async_chat_req_t;

static void
free_async_chat_req(async_chat_req_t* ar)
{
    if (!ar) {
        return;
    }
    free((char*)ar->req_copy.model);
    free((char*)ar->req_copy.user);
    free((char*)ar->req_copy.tool_choice);
    if (ar->req_copy.chat_template_kwargs) {
        csilk_json_free((csilk_json_t*)ar->req_copy.chat_template_kwargs);
    }
    if (ar->messages_copy) {
        for (size_t i = 0; i < ar->req_copy.message_count; i++) {
            free((char*)ar->messages_copy[i].role);
            free((char*)ar->messages_copy[i].content);
            if (ar->messages_copy[i].tool_calls) {
                for (size_t j = 0; j < ar->messages_copy[i].tool_call_count; j++) {
                    free(ar->messages_copy[i].tool_calls[j].id);
                    free(ar->messages_copy[i].tool_calls[j].name);
                    free(ar->messages_copy[i].tool_calls[j].arguments);
                }
                free(ar->messages_copy[i].tool_calls);
            }
            free((char*)ar->messages_copy[i].tool_call_id);
        }
        free(ar->messages_copy);
    }
    csilk_ai_chat_response_free(&ar->res);
    free(ar);
}

/** @brief Thread-pool work callback — runs csilk_ai_chat() off the main
 *  loop thread. The response is stored in the heap-allocated async context. */
static void
chat_work_cb(csilk_io_work_t* req)
{
    async_chat_req_t* ar = (async_chat_req_t*)req->data;
    ar->status = csilk_ai_chat(ar->ai, &ar->req_copy, &ar->res);
}

/** @brief After-work callback — delivers the result on the main loop
 *  thread via the user's callback, then frees the async context. */
static void
chat_after_work_cb(csilk_io_work_t* req, int status)
{
    (void)status;
    async_chat_req_t* ar = (async_chat_req_t*)req->data;
    ar->cb(ar->status, &ar->res, ar->user_data);
    free_async_chat_req(ar);
    free(req);
}

/** @brief Send a chat completion request asynchronously on the thread
 *  pool.
 *
 *  Allocates a work request and an async context on the heap, queues the
 *  work via csilk_io_queue_work(), and returns immediately. The callback fires
 *  on the main loop thread after the driver's chat() completes. The response
 *  is valid only during the callback invocation.
 *
 *  Ownership: The caller retains ownership of @p req. The response @p res
 *  is owned by the async context and is freed after the callback returns.
 *  If the caller needs the response beyond the callback, it must deep-copy it.
 *
 *  @param ai        AI engine handle.
 *  @param req       Chat request (must remain valid until the callback fires).
 *  @param cb        Completion callback (required).
 *  @param user_data Opaque pointer passed through to the callback.
 *  @note Thread-safe to call from any thread (the I/O backend queues the work).
 *        On allocation failure, this is a silent no-op. */
void
csilk_ai_chat_async(csilk_ai_t*                    ai,
                    const csilk_ai_chat_request_t* req,
                    csilk_ai_chat_async_cb         cb,
                    void*                          user_data)
{
    if (!ai || !req || !cb) {
        CSILK_LOG_E("Invalid arguments provided to csilk_ai_chat_async");
        return;
    }

    csilk_io_work_t*  work = malloc(sizeof(csilk_io_work_t));
    async_chat_req_t* ar = malloc(sizeof(async_chat_req_t));
    if (!work || !ar) {
        CSILK_LOG_E("Failed to allocate memory for async chat request");
        free(work);
        free(ar);
        return;
    }

    ar->ai = ai;
    ar->req_copy = *req;
    ar->req_copy.model = req->model ? strdup(req->model) : NULL;
    ar->req_copy.user = req->user ? strdup(req->user) : NULL;
    ar->req_copy.tool_choice = req->tool_choice ? strdup(req->tool_choice) : NULL;
    ar->req_copy.chat_template_kwargs =
        req->chat_template_kwargs ? csilk_json_copy((csilk_json_t*)req->chat_template_kwargs)
                                  : NULL;
    if (req->messages && req->message_count > 0) {
        ar->messages_copy = calloc(req->message_count, sizeof(csilk_ai_message_t));
        if (ar->messages_copy) {
            for (size_t i = 0; i < req->message_count; i++) {
                ar->messages_copy[i].role =
                    req->messages[i].role ? strdup(req->messages[i].role) : NULL;
                ar->messages_copy[i].content =
                    req->messages[i].content ? strdup(req->messages[i].content) : NULL;
                ar->messages_copy[i].tool_call_id =
                    req->messages[i].tool_call_id ? strdup(req->messages[i].tool_call_id) : NULL;
                if (req->messages[i].tool_calls && req->messages[i].tool_call_count > 0) {
                    ar->messages_copy[i].tool_call_count = req->messages[i].tool_call_count;
                    ar->messages_copy[i].tool_calls =
                        calloc(req->messages[i].tool_call_count, sizeof(csilk_ai_tool_call_t));
                    if (ar->messages_copy[i].tool_calls) {
                        for (size_t j = 0; j < req->messages[i].tool_call_count; j++) {
                            ar->messages_copy[i].tool_calls[j].id =
                                req->messages[i].tool_calls[j].id
                                    ? strdup(req->messages[i].tool_calls[j].id)
                                    : NULL;
                            ar->messages_copy[i].tool_calls[j].name =
                                req->messages[i].tool_calls[j].name
                                    ? strdup(req->messages[i].tool_calls[j].name)
                                    : NULL;
                            ar->messages_copy[i].tool_calls[j].arguments =
                                req->messages[i].tool_calls[j].arguments
                                    ? strdup(req->messages[i].tool_calls[j].arguments)
                                    : NULL;
                        }
                    }
                }
            }
            ar->req_copy.messages = ar->messages_copy;
        } else {
            ar->req_copy.message_count = 0;
            ar->req_copy.messages = NULL;
        }
    } else {
        ar->messages_copy = NULL;
        ar->req_copy.messages = NULL;
    }
    ar->cb = cb;
    ar->user_data = user_data;
    memset(&ar->res, 0, sizeof(ar->res));

    work->data = ar;
    CSILK_LOG_D("Queueing async chat request for model '%s'", req->model ? req->model : "default");
    if (csilk_io_queue_work(csilk_io_default_loop(), work, chat_work_cb, chat_after_work_cb) != 0) {
        free_async_chat_req(ar);
        free(work);
    }
}

/** @brief Generate embeddings for a batch of input strings.
 *
 * Checks that the driver supports embeddings (optional operation),
 * then delegates to the driver's embeddings() implementation.
 *
 * @param ai    AI engine handle.
 * @param model Model name (e.g., "text-embedding-3-small").
 * @param input Array of input strings to embed.
 * @param count Number of input strings.
 * @param res   [out] Receives the embeddings values and error message.
 * @return 0 on success, -1 if the driver lacks embeddings support or
 *         parameters are invalid.
 * @note Not thread-safe on the same csilk_ai_t handle. */
int
csilk_ai_embeddings(csilk_ai_t*                     ai,
                    const char*                     model,
                    const char**                    input,
                    size_t                          count,
                    csilk_ai_embeddings_response_t* res)
{
    if (!ai || !model || !input || !res) {
        CSILK_LOG_E("Invalid arguments provided to csilk_ai_embeddings");
        return -1;
    }

    uint64_t start = csilk_io_hrtime();
    _csilk_ai_metrics_inc_requests();

    CSILK_LOG_D("AI embeddings request initiated. Model: '%s', Inputs count: %zu", model, count);

    memset(res, 0, sizeof(*res));
    if (!ai->driver->embeddings) {
        res->error_message = strdup("Driver does not support embeddings");
        _csilk_ai_metrics_record_result(0, 0, 0, 0, 0);
        CSILK_LOG_E("Failed to generate AI embeddings: driver '%s' does not support embeddings",
                    ai->driver->name);
        _csilk_ai_broadcast("ai_embeddings", model, -1, 0, 0, 0, res->error_message);
        return -1;
    }

    int status = ai->driver->embeddings(ai->driver_state, model, input, count, res);

    uint64_t duration = (csilk_io_hrtime() - start) / 1000;
    _csilk_ai_metrics_record_result(
        duration, status == 0, res->total_tokens, res->prompt_tokens, 0);

    if (status == 0) {
        CSILK_LOG_I("AI embeddings generated successfully. Model: '%s', Prompt tokens: %d, "
                    "Total tokens: %d, Duration: %.2f ms",
                    model,
                    res->prompt_tokens,
                    res->total_tokens,
                    (double)duration / 1000.0);
    } else {
        CSILK_LOG_E("Failed to generate AI embeddings. Model: '%s', Error: %s",
                    model,
                    res->error_message ? res->error_message : "Unknown error");
    }

    _csilk_ai_broadcast(
        "ai_embeddings", model, status, res->prompt_tokens, 0, duration, res->error_message);

    return status;
}

/** @brief Per-async-embedding-request context passed between the work
 *  callback (thread-pool thread) and after-work callback (main loop). */
typedef struct {
    csilk_ai_t*                    ai;
    const char*                    model;
    const char**                   input;
    size_t                         count;
    csilk_ai_embeddings_response_t res;
    csilk_ai_embeddings_async_cb   cb;
    void*                          user_data;
    int                            status;
} async_emb_req_t;

/** @brief Thread-pool work callback for async embeddings.
 *  Runs csilk_ai_embeddings() off the main loop thread, storing
 *  the result in the heap-allocated async context. */
static void
emb_work_cb(csilk_io_work_t* req)
{
    async_emb_req_t* ar = (async_emb_req_t*)req->data;
    ar->status = csilk_ai_embeddings(ar->ai, ar->model, ar->input, ar->count, &ar->res);
}

/** @brief After-work callback for async embeddings — delivers the
 *  result on the main loop thread via the user's callback, then frees
 *  the async context. */
static void
emb_after_work_cb(csilk_io_work_t* req, int status)
{
    (void)status;
    async_emb_req_t* ar = (async_emb_req_t*)req->data;
    ar->cb(ar->status, &ar->res, ar->user_data);
    csilk_ai_embeddings_response_free(&ar->res);
    free(ar);
    free(req);
}

/** @brief Generate embeddings asynchronously on the thread pool.
 *
 * Allocates a work request and async context on the heap, queues
 * via csilk_io_queue_work(), and returns immediately. The callback fires
 * on the main loop thread after completion.
 *
 * @param ai         AI engine handle.
 * @param model      Model name.
 * @param input      Array of input strings (must remain valid until callback).
 * @param count      Number of input strings.
 * @param cb         Completion callback (required).
 * @param user_data  Opaque pointer passed through to callback.
 * @note The response is valid only during the callback invocation.
 *       Thread-safe to call from any thread. */
void
csilk_ai_embeddings_async(csilk_ai_t*                  ai,
                          const char*                  model,
                          const char**                 input,
                          size_t                       count,
                          csilk_ai_embeddings_async_cb cb,
                          void*                        user_data)
{
    if (!ai || !model || !input || !cb) {
        CSILK_LOG_E("Invalid arguments provided to csilk_ai_embeddings_async");
        return;
    }

    csilk_io_work_t* work = malloc(sizeof(csilk_io_work_t));
    async_emb_req_t* ar = malloc(sizeof(async_emb_req_t));
    if (!work || !ar) {
        CSILK_LOG_E("Failed to allocate memory for async embeddings request");
        free(work);
        free(ar);
        return;
    }

    ar->ai = ai;
    ar->model = model;
    ar->input = input;
    ar->count = count;
    ar->cb = cb;
    ar->user_data = user_data;
    memset(&ar->res, 0, sizeof(ar->res));

    work->data = ar;
    CSILK_LOG_D("Queueing async embeddings request for model '%s' (inputs: %zu)", model, count);
    if (csilk_io_queue_work(csilk_io_default_loop(), work, emb_work_cb, emb_after_work_cb) != 0) {
        free(ar);
        free(work);
    }
}

/** @brief Free an AI engine handle and its driver state.
 *  Calls the driver's free() callback first, then frees the handle.
 *  @param ai The handle to free (may be NULL). */
void
csilk_ai_free(csilk_ai_t* ai)
{
    if (!ai) {
        return;
    }
    CSILK_LOG_D("Freeing AI engine instance and driver state for driver '%s'", ai->driver->name);
    if (ai->driver->free) {
        ai->driver->free(ai->driver_state);
    }
    free(ai);
}

/** @brief Free all dynamically allocated fields in a chat response.
 *  Frees content, tool calls (with their id/name/arguments), raw_response,
 *  and error_message. Does NOT free the struct itself.
 *  @param res Response struct to clean (may be NULL). Safe to call on
 *         a zero-initialized struct. */
void
csilk_ai_chat_response_free(csilk_ai_chat_response_t* res)
{
    if (!res) {
        return;
    }
    free(res->content);
    free(res->reasoning_content);
    if (res->tool_calls) {
        for (size_t i = 0; i < res->tool_call_count; i++) {
            free(res->tool_calls[i].id);
            free(res->tool_calls[i].name);
            free(res->tool_calls[i].arguments);
        }
        free(res->tool_calls);
    }
    free(res->raw_response);
    free(res->error_message);
}

/** @brief Free dynamically allocated fields in an embeddings response.
 *  Frees values array and error_message. Does NOT free the struct itself.
 *  @param res Response struct to clean (may be NULL). */
void
csilk_ai_embeddings_response_free(csilk_ai_embeddings_response_t* res)
{
    if (!res) {
        return;
    }
    free(res->values);
    free(res->error_message);
}
