#include <assert.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"

#include "csilk/core/config/config.h"
#include "csilk/core/ctx/context.h"
#include "csilk/core/middleware.h"
#include "csilk/core/types.h"
#include "csilk/drivers/db.h"
#include "csilk/messaging/mq.h"
#include "csilk/middleware/middleware.h"

typedef struct {
    const char* name;
    size_t      offset;
    size_t      size;
} abi_field_desc_t;

typedef struct {
    const char*             py_name;
    const char*             c_name;
    size_t                  size;
    const abi_field_desc_t* fields;
    size_t                  field_count;
} abi_struct_desc_t;

// clang-format off
#define ABI_FIELD(type, field) {#field, offsetof(type, field), sizeof(((type){0}).field)}
// clang-format on

static const abi_field_desc_t f_circuit_breaker_config[] = {
    ABI_FIELD(csilk_circuit_breaker_config_t, failure_threshold),
    ABI_FIELD(csilk_circuit_breaker_config_t, recovery_timeout_ms),
    ABI_FIELD(csilk_circuit_breaker_config_t, half_open_success_threshold),
};

static const abi_field_desc_t f_async_token[] = {
    ABI_FIELD(csilk_async_token_t, ctx),
    ABI_FIELD(csilk_async_token_t, request_seq),
};

static const abi_field_desc_t f_cors_config[] = {
    ABI_FIELD(csilk_cors_config_t, allow_origin),
    ABI_FIELD(csilk_cors_config_t, allow_methods),
    ABI_FIELD(csilk_cors_config_t, allow_headers),
    ABI_FIELD(csilk_cors_config_t, allow_credentials),
    ABI_FIELD(csilk_cors_config_t, max_age),
    ABI_FIELD(csilk_cors_config_t, allow_origin_list),
    ABI_FIELD(csilk_cors_config_t, echo_origin),
};

static const abi_field_desc_t f_db_stats[] = {
    ABI_FIELD(csilk_db_stats_t, queries_total),
    ABI_FIELD(csilk_db_stats_t, execs_total),
    ABI_FIELD(csilk_db_stats_t, errors_total),
    ABI_FIELD(csilk_db_stats_t, duration_us_total),
};

static const abi_field_desc_t f_multipart_part[] = {
    ABI_FIELD(csilk_multipart_part_t, name),
    ABI_FIELD(csilk_multipart_part_t, filename),
    ABI_FIELD(csilk_multipart_part_t, content_type),
    ABI_FIELD(csilk_multipart_part_t, data),
    ABI_FIELD(csilk_multipart_part_t, data_len),
    ABI_FIELD(csilk_multipart_part_t, ctx),
};

static const abi_field_desc_t f_mq_stats[] = {
    ABI_FIELD(csilk_mq_stats_t, published_total),
    ABI_FIELD(csilk_mq_stats_t, delivered_total),
    ABI_FIELD(csilk_mq_stats_t, failed_total),
    ABI_FIELD(csilk_mq_stats_t, queue_depth),
    ABI_FIELD(csilk_mq_stats_t, topic_count),
};

static const abi_field_desc_t f_server_config[] = {
    ABI_FIELD(csilk_server_config_t, idle_timeout_ms),
    ABI_FIELD(csilk_server_config_t, read_timeout_ms),
    ABI_FIELD(csilk_server_config_t, write_timeout_ms),
    ABI_FIELD(csilk_server_config_t, request_timeout_ms),
    ABI_FIELD(csilk_server_config_t, max_body_size),
    ABI_FIELD(csilk_server_config_t, max_header_size),
    ABI_FIELD(csilk_server_config_t, max_url_size),
    ABI_FIELD(csilk_server_config_t, max_headers_count),
    ABI_FIELD(csilk_server_config_t, max_connections),
    ABI_FIELD(csilk_server_config_t, listen_backlog),
    ABI_FIELD(csilk_server_config_t, tcp_nodelay),
    ABI_FIELD(csilk_server_config_t, tcp_keepalive),
    ABI_FIELD(csilk_server_config_t, worker_threads),
    ABI_FIELD(csilk_server_config_t, enable_tls),
    ABI_FIELD(csilk_server_config_t, tls_cert_file),
    ABI_FIELD(csilk_server_config_t, tls_key_file),
    ABI_FIELD(csilk_server_config_t, tls_ca_file),
    ABI_FIELD(csilk_server_config_t, tls_verify_peer),
    ABI_FIELD(csilk_server_config_t, h2_push_enable),
    ABI_FIELD(csilk_server_config_t, h2_max_push_per_request),
    ABI_FIELD(csilk_server_config_t, enable_simd),
    ABI_FIELD(csilk_server_config_t, enable_arena_alignment),
    ABI_FIELD(csilk_server_config_t, enable_uring_sqpoll),
    ABI_FIELD(csilk_server_config_t, backpressure_max_queue_depth),
    ABI_FIELD(csilk_server_config_t, backpressure_max_latency_us),
    ABI_FIELD(csilk_server_config_t, enable_openapi),
};

// clang-format off
#define ABI_STRUCT(py_name, c_type, field_arr)                                                     \
    {#py_name, #c_type, sizeof(c_type), (field_arr), sizeof(field_arr) / sizeof((field_arr)[0])}
// clang-format on

static const abi_struct_desc_t g_abi_structs[] = {
    ABI_STRUCT(CsilkCircuitBreakerConfig, csilk_circuit_breaker_config_t, f_circuit_breaker_config),
    ABI_STRUCT(CsilkAsyncToken, csilk_async_token_t, f_async_token),
    ABI_STRUCT(CsilkCorsConfig, csilk_cors_config_t, f_cors_config),
    ABI_STRUCT(CsilkDbStats, csilk_db_stats_t, f_db_stats),
    ABI_STRUCT(CsilkMultipartPart, csilk_multipart_part_t, f_multipart_part),
    ABI_STRUCT(CsilkMqStats, csilk_mq_stats_t, f_mq_stats),
    ABI_STRUCT(CsilkServerConfig, csilk_server_config_t, f_server_config),
};

static void
dump_json(void)
{
    size_t n = sizeof(g_abi_structs) / sizeof(g_abi_structs[0]);
    printf("{\n");
    for (size_t i = 0; i < n; i++) {
        const abi_struct_desc_t* s = &g_abi_structs[i];
        printf("  \"%s\": {\n", s->py_name);
        printf("    \"c_name\": \"%s\",\n", s->c_name);
        printf("    \"size\": %zu,\n", s->size);
        printf("    \"fields\": [\n");
        for (size_t j = 0; j < s->field_count; j++) {
            const abi_field_desc_t* f = &s->fields[j];
            printf("      [\"%s\", %zu, %zu]%s\n",
                   f->name,
                   f->offset,
                   f->size,
                   (j + 1 < s->field_count) ? "," : "");
        }
        printf("    ]\n");
        printf("  }%s\n", (i + 1 < n) ? "," : "");
    }
    printf("}\n");
}

static void
verify_c_invariants(void)
{
    size_t n = sizeof(g_abi_structs) / sizeof(g_abi_structs[0]);
    assert(n == 7);
    for (size_t i = 0; i < n; i++) {
        const abi_struct_desc_t* s = &g_abi_structs[i];
        assert(s->size > 0);
        assert(s->field_count > 0);
        size_t prev_end = 0;
        for (size_t j = 0; j < s->field_count; j++) {
            const abi_field_desc_t* f = &s->fields[j];
            assert(f->size > 0);
            assert(f->offset >= prev_end);
            assert(f->offset + f->size <= s->size);
            prev_end = f->offset + f->size;
        }
    }
}

static int
resolve_repo_root(char* out, size_t out_sz)
{
    const char* file_path = __FILE__;
    const char* marker = "/tests/core/test_python_abi.c";
    const char* pos = strstr(file_path, marker);
    if (pos == nullptr) {
        pos = strstr(file_path, "\\tests\\core\\test_python_abi.c");
    }
    if (pos != nullptr) {
        size_t len = (size_t)(pos - file_path);
        if (len > 0 && len < out_sz) {
            memcpy(out, file_path, len);
            out[len] = '\0';
            return 0;
        }
    }
    return -1;
}

int
main(int argc, char** argv)
{
    if (argc >= 2 && strcmp(argv[1], "--dump-json") == 0) {
        dump_json();
        return 0;
    }

    verify_c_invariants();

#ifdef _WIN32
    if (system("python3 --version >nul 2>&1") != 0) {
#else
    if (system("command -v python3 >/dev/null 2>&1") != 0) {
#endif
        printf("python3 not found; skipping Python ctypes ABI layout comparison\n");
        return 0;
    }

    char repo_root[CSILK_PATH_MAX] = {0};
    if (resolve_repo_root(repo_root, sizeof(repo_root)) != 0) {
        fprintf(stderr, "Failed to resolve repository root from __FILE__ (%s)\n", __FILE__);
        return 1;
    }

    char script_path[CSILK_PATH_MAX + 64] = {0};
    snprintf(script_path, sizeof(script_path), "%s/python/tests/test_abi_layout.py", repo_root);

    FILE* fp = fopen(script_path, "r");
    if (fp == nullptr) {
        fprintf(stderr, "ABI layout script not found at %s\n", script_path);
        return 1;
    }
    fclose(fp);

    char        resolved_bin[CSILK_PATH_MAX] = {0};
    const char* probe_bin =
        (csilk_realpath(argv[0], resolved_bin, sizeof(resolved_bin)) == 0) ? resolved_bin : argv[0];

    csilk_test_setenv("CSILK_ABI_PROBE_BIN", probe_bin);
    csilk_test_setenv("CSILK_REQUIRE_ABI_PROBE", "1");

    char cmd[CSILK_PATH_MAX + 128] = {0};
    snprintf(cmd, sizeof(cmd), "python3 \"%s\"", script_path);
    int rc = system(cmd);
    if (rc != 0) {
        fprintf(stderr, "Python ABI layout verification failed (rc=%d)\n", rc);
        return 1;
    }

    printf("All C/Python ABI layout checks passed!\n");
    return 0;
}
