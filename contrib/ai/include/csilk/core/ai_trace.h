#pragma once
/**
 * @file ai_trace.h
 * @brief Shared AI trace record layout.
 *
 * This header owns the concrete `csilk_ai_trace_t` layout so that both the AI
 * driver module and the observability module depend downward on Web Core
 * instead of on each other. Keeping the layout here breaks the previous
 * `ai.c <-> otlp_trace.c` include cycle without changing any public symbol.
 *
 * Consumers should normally include `csilk/drivers/ai.h` (which includes this
 * header); the observability module includes this header directly because it
 * only reads the trace fields and must not depend on the AI module.
 *
 * @copyright MIT License
 */

#include <stdint.h>
#include <time.h>

/**
 * @brief Context for end-to-end AI latency, token throughput, and cost tracing.
 */
typedef struct csilk_ai_trace_s {
    int64_t         id;                /**< Trace identifier */
    int64_t         user_id;           /**< User ID */
    int64_t         session_id;        /**< Session / conversation ID */
    char            provider[64];      /**< AI provider ("openai", "ollama", "deepseek") */
    char            model[128];        /**< AI model identifier */
    char*           input_messages;    /**< Serialized input messages JSON */
    char*           output_content;    /**< Accumulated completion text */
    char*           system_prompt;     /**< System prompt */
    int             prompt_tokens;     /**< Prompt tokens */
    int             completion_tokens; /**< Completion tokens */
    int             total_tokens;      /**< Total tokens */
    long            latency_ms;        /**< Total latency in milliseconds */
    long            first_token_ms;    /**< Time to First Token (TTFT) in ms */
    double          tokens_per_sec;    /**< Generation throughput (tokens/sec) */
    double          cost_usd;          /**< Estimated cost in USD */
    double          temperature;       /**< Sampling temperature */
    int             max_tokens;        /**< Max tokens parameter */
    double          top_p;             /**< Top-p parameter */
    char            status[32];        /**< Completion status ("ok", "error") */
    char*           error_message;     /**< Error message if failed */
    char*           metadata;          /**< Custom metadata JSON */
    struct timespec t_start;           /**< Monotonic start timestamp */
    struct timespec t_first_token;     /**< Monotonic first token timestamp */
    struct timespec t_end;             /**< Monotonic end timestamp */
    int             has_first_token;   /**< Flag whether first token was recorded */
    long            accumulated_len;   /**< Accumulated length of output bytes */
    char            tool_spans[3072];  /**< Formatted tool spans JSON array */
} csilk_ai_trace_t;
