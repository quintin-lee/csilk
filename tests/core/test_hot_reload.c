/**
 * @file test_hot_reload.c
 * @brief Unit tests for Safe RCU / EBR Router Hot-Reload subsystem.
 * @copyright MIT License
 */

#include "../test_compat.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/server/hot_reload.h"
#include "csilk/csilk.h"
#include "internal/srv_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int tests_run = 0;
static int tests_passed = 0;

#define PASS()                                                                                     \
    do {                                                                                           \
        tests_run++;                                                                               \
        tests_passed++;                                                                            \
        printf("  [PASS] %s\n", __func__);                                                         \
    } while (0)

static void
h_v1(csilk_ctx_t* c)
{
    csilk_string(c, 200, "version_1");
}

static void
h_v2(csilk_ctx_t* c)
{
    csilk_string(c, 200, "version_2");
}

/* ------------------------------------------------------------------ */
/* Test 1: Basic RCU acquire and release                              */
/* ------------------------------------------------------------------ */

static void
test_rcu_acquire_release(void)
{
    csilk_router_t* r1 = csilk_router_new();
    csilk_handler_t h1[] = {h_v1, NULL};
    csilk_router_add(r1, "GET", "/api/v1", h1, 1);

    csilk_server_t* s = csilk_server_new(r1);
    assert(s != NULL);

    csilk_rcu_token_t token;
    csilk_router_t*   active = csilk_server_router_acquire(s, &token);
    assert(active == r1);
    assert(token.active == 1);
    assert(token.slot != NULL);

    /* Matching works */
    csilk_handler_t* m = csilk_router_match(active, "GET", "/api/v1");
    assert(m != NULL);
    assert(m[0] == h_v1);

    csilk_server_router_release(s, &token);
    assert(token.active == 0);

    csilk_server_free(s);
    csilk_router_free(r1);
    PASS();
}

/* ------------------------------------------------------------------ */
/* Test 2: Atomic router swap with in-flight reader                   */
/* ------------------------------------------------------------------ */

static void
test_atomic_router_swap_inflight(void)
{
    csilk_router_t* r1 = csilk_router_new();
    csilk_handler_t h1[] = {h_v1, NULL};
    csilk_router_add(r1, "GET", "/api/v1", h1, 1);

    csilk_server_t* s = csilk_server_new(r1);
    assert(s != NULL);

    /* Reader 1 acquires r1 */
    csilk_rcu_token_t token1;
    csilk_router_t*   held_r1 = csilk_server_router_acquire(s, &token1);
    assert(held_r1 == r1);

    /* Swap to r2 (r1 is retired and scheduled for EBR reclamation) */
    csilk_router_t* r2 = csilk_router_new();
    csilk_handler_t h2[] = {h_v2, NULL};
    csilk_router_add(r2, "GET", "/api/v2", h2, 1);

    csilk_server_set_router(s, r2);

    /* New reader acquires r2 immediately */
    csilk_rcu_token_t token2;
    csilk_router_t*   held_r2 = csilk_server_router_acquire(s, &token2);
    assert(held_r2 == r2);

    /* Reader 1 can still use r1 safely */
    csilk_handler_t* m1 = csilk_router_match(held_r1, "GET", "/api/v1");
    assert(m1 != NULL);
    assert(m1[0] == h_v1);

    /* Reader 2 uses r2 */
    csilk_handler_t* m2 = csilk_router_match(held_r2, "GET", "/api/v2");
    assert(m2 != NULL);
    assert(m2[0] == h_v2);

    /* Reader 1 finishes and releases */
    csilk_server_router_release(s, &token1);

    /* Reader 2 finishes and releases */
    csilk_server_router_release(s, &token2);

    /* Wait for grace period and clean up server */
    csilk_server_wait_grace_period(s);

    csilk_server_free(s);
    csilk_router_free(r2);
    PASS();
}

/* ------------------------------------------------------------------ */
/* Test 3: Multiple rapid generations without reader                  */
/* ------------------------------------------------------------------ */

static void
test_rapid_router_swaps(void)
{
    csilk_router_t* r0 = csilk_router_new();
    csilk_server_t* s = csilk_server_new(r0);
    assert(s != NULL);

    csilk_router_t* last_r = NULL;
    for (int i = 1; i <= 50; i++) {
        csilk_router_t* r = csilk_router_new();
        char            path[32];
        snprintf(path, sizeof(path), "/api/v%d", i);
        csilk_handler_t h[] = {h_v1, NULL};
        csilk_router_add(r, "GET", path, h, 1);
        csilk_server_set_router(s, r);
        last_r = r;
    }

    /* Active router should match the last registered generation */
    csilk_rcu_token_t token;
    csilk_router_t*   active = csilk_server_router_acquire(s, &token);
    assert(active != NULL);
    assert(csilk_router_match(active, "GET", "/api/v50") != NULL);
    assert(csilk_router_match(active, "GET", "/api/v1") == NULL);
    csilk_server_router_release(s, &token);

    csilk_server_free(s);
    if (last_r) {
        csilk_router_free(last_r);
    }
    PASS();
}

/* ------------------------------------------------------------------ */
/* Test 4: Unified Runtime Config Hot-Reload SPI                      */
/* ------------------------------------------------------------------ */

typedef struct {
    _Atomic int  calls;
    size_t       last_max_body;
    unsigned int last_idle_ms;
} cfg_listener_state_t;

static void
on_cfg_reloaded(csilk_server_t* srv, const csilk_config_t* cfg, void* user_data)
{
    (void)srv;
    cfg_listener_state_t* st = (cfg_listener_state_t*)user_data;
    atomic_fetch_add(&st->calls, 1);
    st->last_max_body = cfg->server.max_body_size;
    st->last_idle_ms = cfg->server.idle_timeout_ms;
}

static void
test_unified_config_reload_spi(void)
{
    printf("Testing CSILK_CAP_CONFIG_RELOAD_OPS unified hot-reload...\n");

    const csilk_config_reload_ops_t* ops =
        (const csilk_config_reload_ops_t*)csilk_plugin_get_capability(CSILK_CAP_CONFIG_RELOAD_OPS);
    assert(ops != nullptr);
    assert(ops->apply_config != nullptr);
    assert(ops->reload_from_memory != nullptr);
    assert(ops->reload_from_file != nullptr);
    assert(ops->register_listener != nullptr);
    assert(ops->unregister_listener != nullptr);
    assert(ops->version != nullptr);

    csilk_router_t* r = csilk_router_new();
    csilk_server_t* s = csilk_server_new(r);
    assert(s != nullptr);
    assert(ops->version(s) == 0);

    cfg_listener_state_t lst = {0};
    assert(ops->register_listener(s, on_cfg_reloaded, &lst) == 0);

    csilk_log_config_t lcfg = {.level = CSILK_LOG_INFO};
    (void)csilk_log_init(lcfg);

    const char* yaml_v1 = "port: 8080\n"
                          "server:\n"
                          "  idle_timeout_ms: 45000\n"
                          "  max_body_size: 262144\n"
                          "  max_header_size: 8192\n"
                          "logger:\n"
                          "  level: DEBUG\n";
    assert(ops->reload_from_memory(s, yaml_v1, strlen(yaml_v1)) == 0);
    assert(ops->version(s) == 1);
    assert(atomic_load(&lst.calls) == 1);
    assert(lst.last_max_body == 262144);
    assert(lst.last_idle_ms == 45000);
    assert(csilk_log_level_enabled(CSILK_LOG_DEBUG));

    csilk_server_config_t sc = {0};
    assert(csilk_server_get_config(s, &sc) == 0);
    assert(sc.max_body_size == 262144);
    assert(sc.idle_timeout_ms == 45000);

    /* Invalid config (max_body_size: 0) must fail closed and leave prior state intact. */
    const char* yaml_bad = "port: 8080\n"
                           "server:\n"
                           "  idle_timeout_ms: 9999\n"
                           "  max_body_size: 0\n"
                           "  max_header_size: 8192\n"
                           "logger:\n"
                           "  level: ERROR\n";
    assert(ops->reload_from_memory(s, yaml_bad, strlen(yaml_bad)) < 0);
    assert(ops->version(s) == 1);
    assert(atomic_load(&lst.calls) == 1);
    assert(csilk_server_get_config(s, &sc) == 0);
    assert(sc.max_body_size == 262144);
    assert(sc.idle_timeout_ms == 45000);
    assert(csilk_log_level_enabled(CSILK_LOG_DEBUG));

    /* Test reload_from_file + listener unregister. */
    char tmp_path[256];
    snprintf(tmp_path, sizeof(tmp_path), "%s/csilk_cfg_reload_test.yaml", csilk_test_tmpdir());
    FILE* f = fopen(tmp_path, "w");
    assert(f != nullptr);
    fputs("port: 8080\n"
          "server:\n"
          "  idle_timeout_ms: 12000\n"
          "  max_body_size: 524288\n"
          "  max_header_size: 8192\n"
          "logger:\n"
          "  level: WARN\n",
          f);
    fclose(f);

    assert(ops->reload_from_file(s, tmp_path) == 0);
    remove(tmp_path);
    assert(ops->version(s) == 2);
    assert(atomic_load(&lst.calls) == 2);
    assert(lst.last_max_body == 524288);
    assert(csilk_server_get_config(s, &sc) == 0);
    assert(sc.idle_timeout_ms == 12000);
    assert(!csilk_log_level_enabled(CSILK_LOG_DEBUG));

    assert(ops->unregister_listener(s, on_cfg_reloaded, &lst) == 0);
    assert(ops->unregister_listener(s, on_cfg_reloaded, &lst) < 0);
    assert(ops->reload_from_memory(s, yaml_v1, strlen(yaml_v1)) == 0);
    assert(ops->version(s) == 3);
    assert(atomic_load(&lst.calls) == 2);

    csilk_log_close();
    csilk_server_free(s);
    csilk_router_free(r);
    PASS();
}

/* ------------------------------------------------------------------ */
/* Main Runner                                                        */
/* ------------------------------------------------------------------ */

int
main(void)
{
    printf("=== Safe RCU / EBR Router Hot-Reload Tests ===\n\n");

    test_rcu_acquire_release();
    test_atomic_router_swap_inflight();
    test_rapid_router_swaps();
    test_unified_config_reload_spi();

    printf("\n=== Results: %d passed, %d failed ===\n", tests_passed, tests_run - tests_passed);
    return (tests_passed == tests_run) ? EXIT_SUCCESS : EXIT_FAILURE;
}
