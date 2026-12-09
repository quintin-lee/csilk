/**
 * @file cmodel_driver.c
 * @brief Unified cmodel-backed AI driver adapter for csilk_ai.
 *
 * Bridges csilk_ai's pluggable driver vtable (`csilk_ai_driver_t`) to the
 * `cmodel` multi-model SDK (`quintin-lee/cmod`), supporting OpenAI Chat,
 * OpenAI Responses, Anthropic (Claude), Gemini, DashScope, and Ollama.
 *
 * @copyright MIT License
 */

#include "ai_internal.h"
#include "csilk/drivers/ai.h"

#include <cmodel/cmodel.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/json/json.h"
#include "csilk/core/log.h"
#include "csilk/core/security.h"
#include "csilk/core/sync.h"

enum {
    CMODEL_TIGHT_TIMEOUT_THRESHOLD_MS = 2000,
    CMODEL_DEFAULT_CONNECT_CAP_MS = 5000,
};

typedef struct {
    const char*   name;
    cm_protocol_t protocol;
    const char*   default_base_url;
    const char*   default_model;
    const char*   options_ns;
    bool          require_api_key;
    bool          require_non_empty_key;
    bool          supports_embeddings;
} cmodel_driver_spec_t;

typedef struct {
    char*        model;
    int          timeout_ms;
    cm_client_t* client;
} cmodel_client_entry_t;

typedef struct {
    const cmodel_driver_spec_t* spec;
    char*                       api_key;
    char*                       base_url;
    csilk_mutex_t               mu;
    cmodel_client_entry_t*      clients;
    size_t                      client_count;
    size_t                      client_cap;
} cmodel_state_t;

typedef struct {
    const csilk_ai_chat_request_t* req;
    csilk_ai_chat_response_t*      res;
    size_t                         content_len;
    size_t                         reasoning_len;
    bool                           oom;
} cmodel_stream_acc_t;

static void* cmodel_init_openai(const char* api_key, const char* base_url);
static void* cmodel_init_openai_responses(const char* api_key, const char* base_url);
static void* cmodel_init_anthropic(const char* api_key, const char* base_url);
static void* cmodel_init_ollama(const char* api_key, const char* base_url);
static void* cmodel_init_gemini(const char* api_key, const char* base_url);
static void* cmodel_init_dashscope(const char* api_key, const char* base_url);
static int   cmodel_driver_chat(void*                          state_ptr,
                                const csilk_ai_chat_request_t* req,
                                csilk_ai_chat_response_t*      res);
static int   cmodel_driver_embeddings(void*                           state_ptr,
                                      const char*                     model,
                                      const char**                    input,
                                      size_t                          count,
                                      csilk_ai_embeddings_response_t* res);
static void  cmodel_driver_free(void* state_ptr);

static const cmodel_driver_spec_t s_spec_openai = {
    .name = "openai",
    .protocol = CM_PROTOCOL_OPENAI_CHAT,
    .default_base_url = "https://api.openai.com/v1",
    .default_model = "gpt-3.5-turbo",
    .options_ns = "openai",
    .require_api_key = true,
    .require_non_empty_key = false,
    .supports_embeddings = true,
};

static const cmodel_driver_spec_t s_spec_openai_responses = {
    .name = "openai_responses",
    .protocol = CM_PROTOCOL_OPENAI_RESPONSES,
    .default_base_url = "https://api.openai.com/v1",
    .default_model = "gpt-4o",
    .options_ns = "openai_responses",
    .require_api_key = true,
    .require_non_empty_key = true,
    .supports_embeddings = false,
};

static const cmodel_driver_spec_t s_spec_anthropic = {
    .name = "anthropic",
    .protocol = CM_PROTOCOL_ANTHROPIC,
    .default_base_url = "https://api.anthropic.com/v1",
    .default_model = "claude-3-5-sonnet-20241022",
    .options_ns = "anthropic",
    .require_api_key = true,
    .require_non_empty_key = true,
    .supports_embeddings = false,
};

static const cmodel_driver_spec_t s_spec_ollama = {
    .name = "ollama",
    .protocol = CM_PROTOCOL_OLLAMA,
    .default_base_url = "http://localhost:11434",
    .default_model = "llama3",
    .options_ns = "ollama",
    .require_api_key = false,
    .require_non_empty_key = false,
    .supports_embeddings = true,
};

static const cmodel_driver_spec_t s_spec_gemini = {
    .name = "gemini",
    .protocol = CM_PROTOCOL_GEMINI,
    .default_base_url = "https://generativelanguage.googleapis.com",
    .default_model = "gemini-2.0-flash",
    .options_ns = "gemini",
    .require_api_key = true,
    .require_non_empty_key = true,
    .supports_embeddings = true,
};

static const cmodel_driver_spec_t s_spec_dashscope = {
    .name = "dashscope",
    .protocol = CM_PROTOCOL_DASHSCOPE,
    .default_base_url = "https://dashscope.aliyuncs.com",
    .default_model = "qwen-plus",
    .options_ns = "dashscope",
    .require_api_key = true,
    .require_non_empty_key = true,
    .supports_embeddings = true,
};

static const csilk_ai_driver_t s_driver_openai = {
    .name = "openai",
    .init = cmodel_init_openai,
    .chat = cmodel_driver_chat,
    .embeddings = cmodel_driver_embeddings,
    .free = cmodel_driver_free,
};

static const csilk_ai_driver_t s_driver_openai_responses = {
    .name = "openai_responses",
    .init = cmodel_init_openai_responses,
    .chat = cmodel_driver_chat,
    .embeddings = nullptr,
    .free = cmodel_driver_free,
};

static const csilk_ai_driver_t s_driver_anthropic = {
    .name = "anthropic",
    .init = cmodel_init_anthropic,
    .chat = cmodel_driver_chat,
    .embeddings = nullptr,
    .free = cmodel_driver_free,
};

static const csilk_ai_driver_t s_driver_claude = {
    .name = "claude",
    .init = cmodel_init_anthropic,
    .chat = cmodel_driver_chat,
    .embeddings = nullptr,
    .free = cmodel_driver_free,
};

static const csilk_ai_driver_t s_driver_ollama = {
    .name = "ollama",
    .init = cmodel_init_ollama,
    .chat = cmodel_driver_chat,
    .embeddings = cmodel_driver_embeddings,
    .free = cmodel_driver_free,
};

static const csilk_ai_driver_t s_driver_gemini = {
    .name = "gemini",
    .init = cmodel_init_gemini,
    .chat = cmodel_driver_chat,
    .embeddings = cmodel_driver_embeddings,
    .free = cmodel_driver_free,
};

static const csilk_ai_driver_t s_driver_dashscope = {
    .name = "dashscope",
    .init = cmodel_init_dashscope,
    .chat = cmodel_driver_chat,
    .embeddings = cmodel_driver_embeddings,
    .free = cmodel_driver_free,
};

static void
scrub_and_free(char* s)
{
    if (!s) {
        return;
    }
    volatile unsigned char* p = (volatile unsigned char*)s;
    for (size_t i = 0; s[i] != '\0'; i++) {
        p[i] = 0;
    }
    free(s);
}

static char*
dup_cm_view(cm_str_view_t v)
{
    if (!v.data || v.len == 0) {
        return nullptr;
    }
    char* out = malloc(v.len + 1);
    if (!out) {
        return nullptr;
    }
    memcpy(out, v.data, v.len);
    out[v.len] = '\0';
    return out;
}

static bool
append_cm_view(char** buf, size_t* len, cm_str_view_t chunk)
{
    if (!chunk.data || chunk.len == 0) {
        return true;
    }
    if (chunk.len > SIZE_MAX - *len - 1) {
        return false;
    }
    char* nb = realloc(*buf, *len + chunk.len + 1);
    if (!nb) {
        return false;
    }
    memcpy(nb + *len, chunk.data, chunk.len);
    *len += chunk.len;
    nb[*len] = '\0';
    *buf = nb;
    return true;
}

static bool
cmodel_url_allowed(const char* url)
{
    if (!url || !url[0]) {
        return false;
    }
    const char* strict = getenv("CSILK_STRICT_SSRF");
    bool        allow_private = !(strict && strcmp(strict, "1") == 0);
    return csilk_security_url_is_ssrf_safe(url, allow_private);
}

static char*
format_cm_error(cm_status_t status, const cm_error_t* err)
{
    const char* status_str = cm_status_str(status);
    char*       msg = err ? dup_cm_view(err->message) : nullptr;
    char*       pcode = err ? dup_cm_view(err->provider_code) : nullptr;
    long        http_status = err ? err->http_status : 0;

    size_t cap = 128 + (msg ? strlen(msg) : 0) + (pcode ? strlen(pcode) : 0);
    char*  out = malloc(cap);
    if (!out) {
        free(msg);
        free(pcode);
        return nullptr;
    }

    if (http_status > 0 && msg && pcode) {
        snprintf(out, cap, "HTTP %ld (%s/%s): %s", http_status, status_str, pcode, msg);
    } else if (http_status > 0 && msg) {
        snprintf(out, cap, "HTTP %ld (%s): %s", http_status, status_str, msg);
    } else if (msg) {
        snprintf(out, cap, "%s: %s", status_str, msg);
    } else if (http_status > 0) {
        snprintf(out, cap, "HTTP %ld (%s)", http_status, status_str);
    } else {
        snprintf(out, cap, "%s", status_str);
    }

    free(msg);
    free(pcode);
    return out;
}

static cm_status_t
cmodel_cred_provider(
    void* userdata, cm_str_view_t endpoint_id, char* out_buf, size_t buf_cap, size_t* out_len)
{
    (void)endpoint_id;
    const cmodel_state_t* st = (const cmodel_state_t*)userdata;
    if (!out_buf || !out_len) {
        return CM_ERR_INVALID_ARGUMENT;
    }
    if (!st || !st->api_key || !st->api_key[0]) {
        *out_len = 0;
        return CM_OK;
    }
    size_t len = strlen(st->api_key);
    if (len > buf_cap) {
        return CM_ERR_NO_MEMORY;
    }
    memcpy(out_buf, st->api_key, len);
    *out_len = len;
    return CM_OK;
}

static void*
cmodel_driver_init_with_spec(const cmodel_driver_spec_t* spec,
                             const char*                 api_key,
                             const char*                 base_url)
{
    if (!spec) {
        return nullptr;
    }
    if (spec->require_api_key && !api_key) {
        return nullptr;
    }
    if (spec->require_non_empty_key && (!api_key || !api_key[0])) {
        return nullptr;
    }

    cmodel_state_t* st = calloc(1, sizeof(*st));
    if (!st) {
        return nullptr;
    }
    st->spec = spec;
    st->base_url = strdup((base_url && base_url[0]) ? base_url : spec->default_base_url);
    if (!st->base_url) {
        free(st);
        return nullptr;
    }
    if (api_key) {
        st->api_key = strdup(api_key);
        if (!st->api_key) {
            free(st->base_url);
            free(st);
            return nullptr;
        }
    }
    if (csilk_mutex_init(&st->mu) != 0) {
        scrub_and_free(st->api_key);
        free(st->base_url);
        free(st);
        return nullptr;
    }
    return st;
}

static void*
cmodel_init_openai(const char* api_key, const char* base_url)
{
    return cmodel_driver_init_with_spec(&s_spec_openai, api_key, base_url);
}

static void*
cmodel_init_openai_responses(const char* api_key, const char* base_url)
{
    return cmodel_driver_init_with_spec(&s_spec_openai_responses, api_key, base_url);
}

static void*
cmodel_init_anthropic(const char* api_key, const char* base_url)
{
    return cmodel_driver_init_with_spec(&s_spec_anthropic, api_key, base_url);
}

static void*
cmodel_init_ollama(const char* api_key, const char* base_url)
{
    return cmodel_driver_init_with_spec(&s_spec_ollama, api_key, base_url);
}

static void*
cmodel_init_gemini(const char* api_key, const char* base_url)
{
    return cmodel_driver_init_with_spec(&s_spec_gemini, api_key, base_url);
}

static void*
cmodel_init_dashscope(const char* api_key, const char* base_url)
{
    return cmodel_driver_init_with_spec(&s_spec_dashscope, api_key, base_url);
}

static void
cmodel_driver_free(void* state_ptr)
{
    cmodel_state_t* st = (cmodel_state_t*)state_ptr;
    if (!st) {
        return;
    }
    csilk_mutex_lock(&st->mu);
    for (size_t i = 0; i < st->client_count; i++) {
        cm_client_destroy(st->clients[i].client);
        free(st->clients[i].model);
    }
    free(st->clients);
    st->clients = nullptr;
    st->client_count = 0;
    st->client_cap = 0;
    csilk_mutex_unlock(&st->mu);

    csilk_mutex_destroy(&st->mu);
    scrub_and_free(st->api_key);
    free(st->base_url);
    free(st);
}

static cm_client_t*
cmodel_get_or_create_client(
    cmodel_state_t* st, const char* model, int timeout_ms, cm_error_t* err, cm_status_t* out_rc)
{
    *out_rc = CM_OK;
    csilk_mutex_lock(&st->mu);

    for (size_t i = 0; i < st->client_count; i++) {
        if (st->clients[i].timeout_ms == timeout_ms && strcmp(st->clients[i].model, model) == 0) {
            cm_client_t* cached = st->clients[i].client;
            csilk_mutex_unlock(&st->mu);
            return cached;
        }
    }

    cm_client_config_t cfg;
    cm_client_config_init(&cfg);
    if (timeout_ms > 0) {
        cfg.retry_total_budget_ms = timeout_ms;
        if (timeout_ms <= CMODEL_TIGHT_TIMEOUT_THRESHOLD_MS) {
            cfg.retry_max_attempts = 1;
        }
    }

    cm_client_t* client = cm_client_create(&cfg, err);
    if (!client) {
        *out_rc = (err && err->code != CM_OK) ? err->code : CM_ERR_NO_MEMORY;
        csilk_mutex_unlock(&st->mu);
        return nullptr;
    }

    cm_endpoint_config_t ep;
    cm_endpoint_config_init(&ep);
    ep.id = CM_STR_LIT("default");
    ep.protocol = st->spec->protocol;
    ep.base_url = cm_str_from_cstr(st->base_url);
    if (st->api_key && st->api_key[0]) {
        ep.credential_provider = cmodel_cred_provider;
        ep.credential_userdata = st;
    }
    if (timeout_ms > 0) {
        ep.request_timeout_ms = timeout_ms;
        ep.connect_timeout_ms =
            timeout_ms < CMODEL_DEFAULT_CONNECT_CAP_MS ? timeout_ms : CMODEL_DEFAULT_CONNECT_CAP_MS;
        ep.stream_idle_timeout_ms = timeout_ms;
    }

    cm_status_t rc = cm_client_add_endpoint(client, &ep, err);
    if (rc != CM_OK) {
        *out_rc = rc;
        cm_client_destroy(client);
        csilk_mutex_unlock(&st->mu);
        return nullptr;
    }

    cm_capability_bits_t caps = CM_CAP_CHAT | CM_CAP_STREAM | CM_CAP_TOOL_CALL |
                                CM_CAP_PARALLEL_TOOL | CM_CAP_JSON_MODE | CM_CAP_JSON_SCHEMA |
                                CM_CAP_REASONING;
    if (st->spec->supports_embeddings) {
        caps |= CM_CAP_EMBEDDING;
    }

    cm_model_config_t mcfg;
    cm_model_config_init(&mcfg);
    mcfg.id = cm_str_from_cstr(model);
    mcfg.endpoint_id = CM_STR_LIT("default");
    mcfg.remote_model = cm_str_from_cstr(model);
    mcfg.capabilities.known = caps;
    mcfg.capabilities.supported = caps;

    rc = cm_client_add_model(client, &mcfg, err);
    if (rc != CM_OK) {
        *out_rc = rc;
        cm_client_destroy(client);
        csilk_mutex_unlock(&st->mu);
        return nullptr;
    }

    rc = cm_client_start(client, err);
    if (rc != CM_OK) {
        *out_rc = rc;
        cm_client_destroy(client);
        csilk_mutex_unlock(&st->mu);
        return nullptr;
    }

    if (st->client_count == st->client_cap) {
        size_t ncap = st->client_cap == 0 ? 4 : st->client_cap * 2;
        if (ncap > SIZE_MAX / sizeof(cmodel_client_entry_t)) {
            *out_rc = CM_ERR_NO_MEMORY;
            cm_client_destroy(client);
            csilk_mutex_unlock(&st->mu);
            return nullptr;
        }
        cmodel_client_entry_t* nentries = realloc(st->clients, ncap * sizeof(*nentries));
        if (!nentries) {
            *out_rc = CM_ERR_NO_MEMORY;
            cm_client_destroy(client);
            csilk_mutex_unlock(&st->mu);
            return nullptr;
        }
        st->clients = nentries;
        st->client_cap = ncap;
    }

    char* model_dup = strdup(model);
    if (!model_dup) {
        *out_rc = CM_ERR_NO_MEMORY;
        cm_client_destroy(client);
        csilk_mutex_unlock(&st->mu);
        return nullptr;
    }

    st->clients[st->client_count++] = (cmodel_client_entry_t){
        .model = model_dup,
        .timeout_ms = timeout_ms,
        .client = client,
    };

    csilk_mutex_unlock(&st->mu);
    return client;
}

static cm_role_t
map_role(const char* role)
{
    if (!role) {
        return CM_ROLE_USER;
    }
    if (strcmp(role, "system") == 0) {
        return CM_ROLE_SYSTEM;
    }
    if (strcmp(role, "developer") == 0) {
        return CM_ROLE_DEVELOPER;
    }
    if (strcmp(role, "assistant") == 0) {
        return CM_ROLE_ASSISTANT;
    }
    if (strcmp(role, "tool") == 0) {
        return CM_ROLE_TOOL;
    }
    return CM_ROLE_USER;
}

static cm_tool_choice_t
map_tool_choice(const char* tool_choice)
{
    cm_tool_choice_t tc = {
        .type = CM_TOOL_CHOICE_AUTO, .function_name = {nullptr, 0}
    };
    if (!tool_choice || !tool_choice[0] || strcmp(tool_choice, "auto") == 0) {
        return tc;
    }
    if (strcmp(tool_choice, "none") == 0) {
        tc.type = CM_TOOL_CHOICE_NONE;
        return tc;
    }
    if (strcmp(tool_choice, "required") == 0) {
        tc.type = CM_TOOL_CHOICE_REQUIRED;
        return tc;
    }
    tc.type = CM_TOOL_CHOICE_NAMED;
    tc.function_name = cm_str_from_cstr(tool_choice);
    return tc;
}

static char*
build_provider_options_json(const cmodel_driver_spec_t* spec, const csilk_ai_chat_request_t* req)
{
    bool need_opts = (req->user && req->user[0]) ||
                     (req->reasoning_effort && req->reasoning_effort[0]) ||
                     req->has_enable_thinking || req->chat_template_kwargs != nullptr;
    if (!need_opts || !spec->options_ns) {
        return nullptr;
    }

    csilk_json_t* root = csilk_json_object();
    csilk_json_t* ns = csilk_json_object();
    if (!root || !ns) {
        csilk_json_free(root);
        csilk_json_free(ns);
        return nullptr;
    }

    if (req->user && req->user[0]) {
        csilk_json_add_string(ns, "user", req->user);
    }
    if (req->reasoning_effort && req->reasoning_effort[0]) {
        csilk_json_add_string(ns, "reasoning_effort", req->reasoning_effort);
    }
    if (req->has_enable_thinking) {
        if (spec->protocol == CM_PROTOCOL_OLLAMA) {
            csilk_json_add_bool(ns, "think", req->enable_thinking);
        } else if (spec->protocol == CM_PROTOCOL_DASHSCOPE) {
            csilk_json_add_bool(ns, "enable_thinking", req->enable_thinking);
        }
    }
    if (req->chat_template_kwargs ||
        (req->has_enable_thinking && spec->protocol != CM_PROTOCOL_OLLAMA &&
         spec->protocol != CM_PROTOCOL_DASHSCOPE)) {
        csilk_json_t* ctk = req->chat_template_kwargs
                                ? csilk_json_copy((csilk_json_t*)req->chat_template_kwargs)
                                : csilk_json_object();
        if (!ctk) {
            csilk_json_free(ns);
            csilk_json_free(root);
            return nullptr;
        }
        if (req->has_enable_thinking && spec->protocol != CM_PROTOCOL_OLLAMA &&
            spec->protocol != CM_PROTOCOL_DASHSCOPE) {
            csilk_json_add_bool(ctk, "enable_thinking", req->enable_thinking);
        }
        csilk_json_add_object(ns, "chat_template_kwargs", ctk);
    }

    csilk_json_add_object(root, spec->options_ns, ns);
    char* out = csilk_json_serialize(root, nullptr);
    csilk_json_free(root);
    return out;
}

static bool
append_tool_call(csilk_ai_chat_response_t* res, const cm_tool_call_t* src)
{
    if (!res || !src) {
        return false;
    }
    size_t                idx = res->tool_call_count;
    csilk_ai_tool_call_t* ncalls = realloc(res->tool_calls, (idx + 1) * sizeof(*ncalls));
    if (!ncalls) {
        return false;
    }
    res->tool_calls = ncalls;
    memset(&res->tool_calls[idx], 0, sizeof(res->tool_calls[idx]));

    res->tool_calls[idx].id = src->id.data && src->id.len > 0 ? dup_cm_view(src->id) : strdup("");
    res->tool_calls[idx].name =
        src->name.data && src->name.len > 0 ? dup_cm_view(src->name) : strdup("");
    res->tool_calls[idx].arguments = src->arguments_json.data && src->arguments_json.len > 0
                                         ? dup_cm_view(src->arguments_json)
                                         : strdup("{}");
    if (!res->tool_calls[idx].id || !res->tool_calls[idx].name || !res->tool_calls[idx].arguments) {
        free(res->tool_calls[idx].id);
        free(res->tool_calls[idx].name);
        free(res->tool_calls[idx].arguments);
        return false;
    }
    res->tool_call_count = idx + 1;
    return true;
}

static cm_stream_action_t
cmodel_stream_event_cb(const cm_event_t* event, void* userdata)
{
    cmodel_stream_acc_t* acc = (cmodel_stream_acc_t*)userdata;
    if (!event || !acc || !acc->res) {
        return CM_STREAM_CONTINUE;
    }

    switch (event->type) {
    case CM_EVENT_TEXT_DELTA:
    case CM_EVENT_CONTENT_DELTA: {
        cm_str_view_t tv = event->as.text;
        if (tv.data && tv.len > 0) {
            if (!append_cm_view(&acc->res->content, &acc->content_len, tv)) {
                acc->oom = true;
                return CM_STREAM_STOP;
            }
            if (acc->req && acc->req->on_chunk) {
                char* tmp = dup_cm_view(tv);
                if (!tmp) {
                    acc->oom = true;
                    return CM_STREAM_STOP;
                }
                acc->req->on_chunk(tmp, acc->req->user_data);
                free(tmp);
            }
        }
        break;
    }
    case CM_EVENT_THINKING_DELTA: {
        cm_str_view_t tv = event->as.text;
        if (tv.data && tv.len > 0) {
            if (!append_cm_view(&acc->res->reasoning_content, &acc->reasoning_len, tv)) {
                acc->oom = true;
                return CM_STREAM_STOP;
            }
            if (acc->req && acc->req->on_reasoning_chunk) {
                char* tmp = dup_cm_view(tv);
                if (!tmp) {
                    acc->oom = true;
                    return CM_STREAM_STOP;
                }
                acc->req->on_reasoning_chunk(tmp, acc->req->user_data);
                free(tmp);
            }
        }
        break;
    }
    case CM_EVENT_TOOL_CALL_READY: {
        if (!append_tool_call(acc->res, &event->as.tool_call)) {
            acc->oom = true;
            return CM_STREAM_STOP;
        }
        break;
    }
    case CM_EVENT_USAGE: {
        const cm_usage_t* u = &event->as.usage;
        if (u->available) {
            acc->res->prompt_tokens =
                u->input_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->input_tokens;
            acc->res->completion_tokens =
                u->output_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->output_tokens;
            acc->res->total_tokens =
                u->total_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->total_tokens;
        }
        break;
    }
    default:
        break;
    }

    return CM_STREAM_CONTINUE;
}

static int
populate_sync_response(const cm_chat_response_t* cm_resp, csilk_ai_chat_response_t* res)
{
    const cm_message_t* msg = cm_chat_response_get_message(cm_resp);
    if (msg) {
        size_t content_len = 0;
        size_t reasoning_len = 0;
        for (size_t i = 0; i < msg->part_count; i++) {
            const cm_content_part_t* p = &msg->parts[i];
            if (p->type == CM_PART_TEXT || p->type == CM_PART_JSON || p->type == CM_PART_REFUSAL) {
                if (!append_cm_view(&res->content, &content_len, p->as.text)) {
                    return -1;
                }
            } else if (p->type == CM_PART_THINKING) {
                if (!append_cm_view(&res->reasoning_content, &reasoning_len, p->as.thinking.text)) {
                    return -1;
                }
            }
        }
        for (size_t i = 0; i < msg->tool_call_count; i++) {
            if (!append_tool_call(res, &msg->tool_calls[i])) {
                return -1;
            }
        }
    }

    const cm_usage_t* u = cm_chat_response_get_usage(cm_resp);
    if (u && u->available) {
        res->prompt_tokens = u->input_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->input_tokens;
        res->completion_tokens =
            u->output_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->output_tokens;
        res->total_tokens = u->total_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->total_tokens;
    }

    return 0;
}

static int
cmodel_driver_chat(void*                          state_ptr,
                   const csilk_ai_chat_request_t* req,
                   csilk_ai_chat_response_t*      res)
{
    cmodel_state_t* st = (cmodel_state_t*)state_ptr;
    if (!st || !req || !res) {
        return -1;
    }
    if (!cmodel_url_allowed(st->base_url)) {
        res->error_message = strdup("URL blocked by SSRF security policy");
        return -1;
    }

    const char* model = (req->model && req->model[0]) ? req->model : st->spec->default_model;

    cm_error_t err;
    cm_error_init(&err, nullptr);

    cm_status_t  rc = CM_OK;
    cm_client_t* client = cmodel_get_or_create_client(st, model, req->timeout_ms, &err, &rc);
    if (!client) {
        res->error_message = format_cm_error(rc, &err);
        cm_error_cleanup(&err);
        return -1;
    }

    cm_message_t*      cm_msgs = nullptr;
    cm_content_part_t* cm_parts = nullptr;
    cm_tool_call_t*    cm_msg_tcs = nullptr;
    cm_tool_t*         cm_tools = nullptr;
    char**             schema_strs = nullptr;
    cm_str_view_t*     stop_views = nullptr;
    char*              prov_opts = nullptr;
    int                ret = -1;

    if (req->message_count > 0) {
        if (!req->messages) {
            res->error_message = strdup("Invalid messages array");
            goto cleanup;
        }
        cm_msgs = calloc(req->message_count, sizeof(*cm_msgs));
        cm_parts = calloc(req->message_count, sizeof(*cm_parts));
        if (!cm_msgs || !cm_parts) {
            res->error_message = strdup("Out of memory allocating chat messages");
            goto cleanup;
        }

        size_t total_msg_tcs = 0;
        for (size_t i = 0; i < req->message_count; i++) {
            if (req->messages[i].tool_calls && req->messages[i].tool_call_count > 0) {
                total_msg_tcs += req->messages[i].tool_call_count;
            }
        }
        if (total_msg_tcs > 0) {
            cm_msg_tcs = calloc(total_msg_tcs, sizeof(*cm_msg_tcs));
            if (!cm_msg_tcs) {
                res->error_message = strdup("Out of memory allocating message tool calls");
                goto cleanup;
            }
        }

        size_t tc_offset = 0;
        for (size_t i = 0; i < req->message_count; i++) {
            const csilk_ai_message_t* src = &req->messages[i];
            cm_message_init(&cm_msgs[i], map_role(src->role));
            if (src->content) {
                cm_content_part_init(&cm_parts[i], CM_PART_TEXT);
                cm_parts[i].as.text = cm_str_from_cstr(src->content);
                cm_msgs[i].parts = &cm_parts[i];
                cm_msgs[i].part_count = 1;
            }
            if (src->tool_call_id) {
                cm_msgs[i].tool_call_id = cm_str_from_cstr(src->tool_call_id);
            }
            if (cm_msg_tcs && src->tool_calls && src->tool_call_count > 0) {
                cm_tool_call_t* dst_tcs = &cm_msg_tcs[tc_offset];
                for (size_t j = 0; j < src->tool_call_count; j++) {
                    dst_tcs[j].id = cm_str_from_cstr(src->tool_calls[j].id);
                    dst_tcs[j].name = cm_str_from_cstr(src->tool_calls[j].name);
                    dst_tcs[j].arguments_json = src->tool_calls[j].arguments
                                                    ? cm_str_from_cstr(src->tool_calls[j].arguments)
                                                    : CM_STR_LIT("{}");
                }
                cm_msgs[i].tool_calls = dst_tcs;
                cm_msgs[i].tool_call_count = src->tool_call_count;
                tc_offset += src->tool_call_count;
            }
        }
    }

    if (req->tool_count > 0 && req->tools) {
        cm_tools = calloc(req->tool_count, sizeof(*cm_tools));
        schema_strs = calloc(req->tool_count, sizeof(*schema_strs));
        if (!cm_tools || !schema_strs) {
            res->error_message = strdup("Out of memory allocating chat tools");
            goto cleanup;
        }
        for (size_t i = 0; i < req->tool_count; i++) {
            cm_tool_init(&cm_tools[i]);
            cm_tools[i].name = cm_str_from_cstr(req->tools[i].function.name);
            if (req->tools[i].function.description) {
                cm_tools[i].description = cm_str_from_cstr(req->tools[i].function.description);
            }
            if (req->tools[i].function.parameters_json) {
                schema_strs[i] = csilk_json_serialize(
                    (csilk_json_t*)req->tools[i].function.parameters_json, nullptr);
                if (!schema_strs[i]) {
                    res->error_message = strdup("Failed to serialize tool schema JSON");
                    goto cleanup;
                }
                cm_tools[i].parameters_json_schema = cm_str_from_cstr(schema_strs[i]);
            } else {
                cm_tools[i].parameters_json_schema =
                    CM_STR_LIT("{\"type\":\"object\",\"properties\":{}}");
            }
        }
    }

    cm_chat_request_t cm_req;
    cm_chat_request_init(&cm_req);
    cm_req.model_id = cm_str_from_cstr(model);
    cm_req.messages = cm_msgs;
    cm_req.message_count = req->message_count;
    cm_req.tools = cm_tools;
    cm_req.tool_count = req->tools ? req->tool_count : 0;
    cm_req.tool_choice = map_tool_choice(req->tool_choice);

    cm_generation_options_init(&cm_req.options);
    if (req->temperature > 0.0) {
        cm_req.options.has_temperature = true;
        cm_req.options.temperature = req->temperature;
    }
    if (req->top_p > 0.0) {
        cm_req.options.has_top_p = true;
        cm_req.options.top_p = req->top_p;
    }
    if (req->max_tokens > 0) {
        cm_req.options.has_max_output_tokens = true;
        cm_req.options.max_output_tokens = req->max_tokens;
    }
    if (req->presence_penalty != 0.0) {
        cm_req.options.has_presence_penalty = true;
        cm_req.options.presence_penalty = req->presence_penalty;
    }
    if (req->frequency_penalty != 0.0) {
        cm_req.options.has_frequency_penalty = true;
        cm_req.options.frequency_penalty = req->frequency_penalty;
    }
    if (req->stop && req->stop_count > 0) {
        stop_views = calloc(req->stop_count, sizeof(*stop_views));
        if (!stop_views) {
            res->error_message = strdup("Out of memory allocating stop sequences");
            goto cleanup;
        }
        for (size_t i = 0; i < req->stop_count; i++) {
            stop_views[i] = cm_str_from_cstr(req->stop[i]);
        }
        cm_req.options.stop_sequences = stop_views;
        cm_req.options.stop_sequence_count = req->stop_count;
    }

    prov_opts = build_provider_options_json(st->spec, req);
    if (prov_opts) {
        cm_req.provider_options_json = cm_str_from_cstr(prov_opts);
    }

    if (req->stream) {
        cmodel_stream_acc_t acc = {
            .req = req,
            .res = res,
            .content_len = 0,
            .reasoning_len = 0,
            .oom = false,
        };
        rc = cm_chat_stream(client, &cm_req, nullptr, cmodel_stream_event_cb, &acc, &err);
        if (acc.oom) {
            res->error_message = strdup("Out of memory accumulating streamed chat response");
            goto cleanup;
        }
        if (rc != CM_OK) {
            res->error_message = format_cm_error(rc, &err);
            goto cleanup;
        }
        if (res->total_tokens == 0 && (res->prompt_tokens > 0 || res->completion_tokens > 0)) {
            res->total_tokens = res->prompt_tokens + res->completion_tokens;
        }
        if (!res->content && !res->reasoning_content && res->tool_call_count == 0) {
            res->content = strdup("");
        }
        ret = 0;
    } else {
        cm_chat_response_t* cm_resp = nullptr;
        rc = cm_chat(client, &cm_req, nullptr, &cm_resp, &err);
        if (rc != CM_OK) {
            res->error_message = format_cm_error(rc, &err);
            cm_chat_response_destroy(cm_resp);
            goto cleanup;
        }
        if (!cm_resp || populate_sync_response(cm_resp, res) != 0) {
            res->error_message = strdup("Failed to decode chat response");
            cm_chat_response_destroy(cm_resp);
            goto cleanup;
        }
        cm_chat_response_destroy(cm_resp);
        if (!res->content && !res->reasoning_content && res->tool_call_count == 0) {
            res->error_message = strdup("Empty response from AI provider");
            goto cleanup;
        }
        ret = 0;
    }

cleanup:
    free(prov_opts);
    free(stop_views);
    if (schema_strs) {
        for (size_t i = 0; i < req->tool_count; i++) {
            free(schema_strs[i]);
        }
        free(schema_strs);
    }
    free(cm_tools);
    free(cm_msg_tcs);
    free(cm_parts);
    free(cm_msgs);
    cm_error_cleanup(&err);
    return ret;
}

static int
cmodel_driver_embeddings(void*                           state_ptr,
                         const char*                     model,
                         const char**                    input,
                         size_t                          count,
                         csilk_ai_embeddings_response_t* res)
{
    cmodel_state_t* st = (cmodel_state_t*)state_ptr;
    if (!st || !model || !input || count == 0 || !res) {
        return -1;
    }
    if (!cmodel_url_allowed(st->base_url)) {
        res->error_message = strdup("URL blocked by SSRF security policy");
        return -1;
    }

    cm_error_t err;
    cm_error_init(&err, nullptr);

    cm_status_t  rc = CM_OK;
    cm_client_t* client = cmodel_get_or_create_client(st, model, 0, &err, &rc);
    if (!client) {
        res->error_message = format_cm_error(rc, &err);
        cm_error_cleanup(&err);
        return -1;
    }

    cm_embedding_request_t ereq;
    cm_embedding_request_init(&ereq);
    ereq.model_id = cm_str_from_cstr(model);
    ereq.inputs = input;
    ereq.input_count = count;

    cm_embedding_response_t* eresp = nullptr;
    rc = cm_embeddings(client, &ereq, nullptr, &eresp, &err);
    if (rc != CM_OK || !eresp) {
        res->error_message = format_cm_error(rc, &err);
        cm_embedding_response_destroy(eresp);
        cm_error_cleanup(&err);
        return -1;
    }

    size_t n = cm_embedding_response_get_count(eresp);
    size_t dim = cm_embedding_response_get_dimension(eresp);
    if (n == 0 || dim == 0) {
        res->error_message = strdup("No embedding vectors returned");
        cm_embedding_response_destroy(eresp);
        cm_error_cleanup(&err);
        return -1;
    }
    if (n > SIZE_MAX / dim || (n * dim) > SIZE_MAX / sizeof(float)) {
        res->error_message = strdup("Embedding matrix size overflow");
        cm_embedding_response_destroy(eresp);
        cm_error_cleanup(&err);
        return -1;
    }

    float* values = malloc(n * dim * sizeof(float));
    if (!values) {
        res->error_message = strdup("Out of memory allocating embedding vectors");
        cm_embedding_response_destroy(eresp);
        cm_error_cleanup(&err);
        return -1;
    }

    for (size_t i = 0; i < n; i++) {
        const double* vec = cm_embedding_response_get_vector(eresp, i);
        if (!vec) {
            free(values);
            res->error_message = strdup("Missing embedding vector row");
            cm_embedding_response_destroy(eresp);
            cm_error_cleanup(&err);
            return -1;
        }
        for (size_t j = 0; j < dim; j++) {
            values[i * dim + j] = (float)vec[j];
        }
    }

    res->values = values;
    res->count = n;
    res->dimension = dim;

    const cm_usage_t* u = cm_embedding_response_get_usage(eresp);
    if (u && u->available) {
        res->prompt_tokens = u->input_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->input_tokens;
        res->total_tokens = u->total_tokens > (uint64_t)INT_MAX ? INT_MAX : (int)u->total_tokens;
    }

    cm_embedding_response_destroy(eresp);
    cm_error_cleanup(&err);
    return 0;
}

void
_csilk_ai_cmodel_init_drivers(void)
{
    csilk_ai_register_driver(&s_driver_openai);
    csilk_ai_register_driver(&s_driver_openai_responses);
    csilk_ai_register_driver(&s_driver_anthropic);
    csilk_ai_register_driver(&s_driver_claude);
    csilk_ai_register_driver(&s_driver_ollama);
    csilk_ai_register_driver(&s_driver_gemini);
    csilk_ai_register_driver(&s_driver_dashscope);
}

bool
_csilk_ai_is_cmodel_driver(const csilk_ai_driver_t* driver)
{
    return driver != nullptr && driver->chat == cmodel_driver_chat;
}
