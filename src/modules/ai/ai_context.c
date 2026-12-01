/**
 * @file ai_context.c
 * @brief Sliding-window AI conversation context helpers.
 *
 * Extracted from ai.c.
 *
 * @copyright MIT License
 */

#include "csilk/drivers/ai.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/log.h"

/* --- Context Helpers Implementation --- */

/** @brief Create a new conversation context with sliding-window history.
 *
 * Allocates a context struct that manages a rolling window of
 * message history. When max_history messages are reached, the
 * oldest message is evicted on each new add().
 *
 * @param max_history Maximum number of messages to retain (0 = unlimited).
 * @return A new context handle, or NULL on allocation failure.
 * @note The caller must free the handle with csilk_ai_context_free(). */
csilk_ai_context_t*
csilk_ai_context_new(size_t max_history)
{
    csilk_ai_context_t* ctx = calloc(1, sizeof(csilk_ai_context_t));
    if (ctx) {
        ctx->max_history = max_history;
        CSILK_LOG_D("Created new AI context (max_history: %zu)", max_history);
    } else {
        CSILK_LOG_E("Failed to allocate memory for new AI context");
    }
    return ctx;
}

/** @brief Add a message to the conversation context with sliding-window
 * eviction.
 *
 * Algorithm:
 * 1. If the internal message array is full, double its capacity.
 * 2. If max_history > 0 and count >= max_history, remove the oldest
 *    message (free its role and content strings, shift remaining messages
 *    left via memmove, decrement count).
 * 3. strdup the role and content, append to the message array.
 *
 * @param ctx     Conversation context.
 * @param role    Message role (e.g., "user", "assistant", "system").
 * @param content Message content text.
 * @note The role and content strings are deep-copied internally. */
void
csilk_ai_context_add(csilk_ai_context_t* ctx, const char* role, const char* content)
{
    if (!ctx || !role || !content) {
        CSILK_LOG_E("Invalid arguments provided to csilk_ai_context_add");
        return;
    }

    if (ctx->count >= ctx->capacity) {
        size_t              old_cap = ctx->capacity;
        size_t              new_cap = ctx->capacity == 0 ? 8 : ctx->capacity * 2;
        csilk_ai_message_t* new_msgs = realloc(ctx->messages, sizeof(csilk_ai_message_t) * new_cap);
        if (!new_msgs) {
            CSILK_LOG_E("Failed to allocate memory to expand AI context messages array");
            return;
        }
        memset(new_msgs + old_cap, 0, sizeof(csilk_ai_message_t) * (new_cap - old_cap));
        ctx->messages = new_msgs;
        ctx->capacity = new_cap;
    }

    /* Sliding window check */
    if (ctx->max_history > 0 && ctx->count >= ctx->max_history) {
        CSILK_LOG_D("AI context sliding window reached limit (%zu). Evicting oldest message.",
                    ctx->max_history);
        /* Remove oldest message */
        free((char*)ctx->messages[0].role);
        free((char*)ctx->messages[0].content);
        if (ctx->messages[0].tool_calls) {
            for (size_t j = 0; j < ctx->messages[0].tool_call_count; j++) {
                free(ctx->messages[0].tool_calls[j].id);
                free(ctx->messages[0].tool_calls[j].name);
                free(ctx->messages[0].tool_calls[j].arguments);
            }
            free((void*)ctx->messages[0].tool_calls);
        }
        free((char*)ctx->messages[0].tool_call_id);
        memmove(
            &ctx->messages[0], &ctx->messages[1], sizeof(csilk_ai_message_t) * (ctx->count - 1));
        ctx->count--;
    }

    memset(&ctx->messages[ctx->count], 0, sizeof(csilk_ai_message_t));
    ctx->messages[ctx->count].role = strdup(role);
    ctx->messages[ctx->count].content = strdup(content);
    ctx->messages[ctx->count].tool_calls = NULL;
    ctx->messages[ctx->count].tool_call_count = 0;
    ctx->messages[ctx->count].tool_call_id = NULL;
    CSILK_LOG_T("Added message to AI context. Role: '%s', Content: '%.30s...'", role, content);
    ctx->count++;
}

/** @brief Add a tool-result sequence to the context.
 *
 * Serializes the assistant response (with tool_calls) as an assistant message,
 * then appends one tool message per call result. All strings are deep-copied.
 *
 * @param ctx Conversation context.
 * @param res Chat response containing tool_calls (must have tool_call_count > 0). */
void
csilk_ai_context_add_tool_result(csilk_ai_context_t* ctx, const csilk_ai_chat_response_t* res)
{
    if (!ctx || !res || res->tool_call_count == 0) {
        return;
    }

    /* Expand capacity if needed */
    size_t needed = ctx->count + 1 + res->tool_call_count;
    if (needed > ctx->capacity) {
        size_t old_cap = ctx->capacity;
        size_t new_cap = ctx->capacity == 0 ? 8 : ctx->capacity * 2;
        if (new_cap < needed) {
            new_cap = needed;
        }
        csilk_ai_message_t* new_msgs = realloc(ctx->messages, sizeof(csilk_ai_message_t) * new_cap);
        if (!new_msgs) {
            CSILK_LOG_E("Failed to expand AI context for tool result");
            return;
        }
        memset(new_msgs + old_cap, 0, sizeof(csilk_ai_message_t) * (new_cap - old_cap));
        ctx->messages = new_msgs;
        ctx->capacity = new_cap;
    }

    /* Append assistant message with tool_calls struct fields */
    size_t ai_idx = ctx->count++;
    memset(&ctx->messages[ai_idx], 0, sizeof(csilk_ai_message_t));
    ctx->messages[ai_idx].role = strdup("assistant");
    ctx->messages[ai_idx].content = res->content ? strdup(res->content) : strdup("");
    ctx->messages[ai_idx].tool_call_count = res->tool_call_count;
    ctx->messages[ai_idx].tool_calls = calloc(res->tool_call_count, sizeof(csilk_ai_tool_call_t));
    if (ctx->messages[ai_idx].tool_calls) {
        for (size_t i = 0; i < res->tool_call_count; i++) {
            ctx->messages[ai_idx].tool_calls[i].id =
                strdup(res->tool_calls[i].id ? res->tool_calls[i].id : "");
            ctx->messages[ai_idx].tool_calls[i].name =
                strdup(res->tool_calls[i].name ? res->tool_calls[i].name : "");
            ctx->messages[ai_idx].tool_calls[i].arguments =
                strdup(res->tool_calls[i].arguments ? res->tool_calls[i].arguments : "{}");
        }
    }
    ctx->messages[ai_idx].tool_call_id = NULL;

    /* Append one tool message per call */
    for (size_t i = 0; i < res->tool_call_count; i++) {
        size_t ti = ctx->count++;
        memset(&ctx->messages[ti], 0, sizeof(csilk_ai_message_t));
        ctx->messages[ti].role = strdup("tool");
        ctx->messages[ti].content = strdup("{}");
        ctx->messages[ti].tool_call_id = strdup(res->tool_calls[i].id ? res->tool_calls[i].id : "");
        ctx->messages[ti].tool_calls = NULL;
        ctx->messages[ti].tool_call_count = 0;
    }
}

/** @brief Clear all messages from the conversation context.
 *  Frees each message's role and content strings and resets the
 *  message count to zero. The internal array capacity is preserved
 *  to avoid repeated reallocation.
 *  @param ctx Conversation context (may be NULL). */
void
csilk_ai_context_clear(csilk_ai_context_t* ctx)
{
    if (!ctx) {
        return;
    }
    for (size_t i = 0; i < ctx->count; i++) {
        free((char*)ctx->messages[i].role);
        ctx->messages[i].role = NULL;
        free((char*)ctx->messages[i].content);
        ctx->messages[i].content = NULL;
        if (ctx->messages[i].tool_calls) {
            for (size_t j = 0; j < ctx->messages[i].tool_call_count; j++) {
                free(ctx->messages[i].tool_calls[j].id);
                ctx->messages[i].tool_calls[j].id = NULL;
                free(ctx->messages[i].tool_calls[j].name);
                ctx->messages[i].tool_calls[j].name = NULL;
                free(ctx->messages[i].tool_calls[j].arguments);
                ctx->messages[i].tool_calls[j].arguments = NULL;
            }
            free(ctx->messages[i].tool_calls);
            ctx->messages[i].tool_calls = NULL;
            ctx->messages[i].tool_call_count = 0;
        }
        free((char*)ctx->messages[i].tool_call_id);
        ctx->messages[i].tool_call_id = NULL;
    }
    ctx->count = 0;
}

/** @brief Free a conversation context and all associated resources.
 *  Clears messages, frees the message array, and frees the context struct.
 *  @param ctx Context to free (may be NULL). */
void
csilk_ai_context_free(csilk_ai_context_t* ctx)
{
    if (!ctx) {
        return;
    }
    CSILK_LOG_D("Freeing AI context with %zu messages", ctx->count);
    csilk_ai_context_clear(ctx);
    free(ctx->messages);
    free(ctx);
}
