#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/plugin_spi.h"
#include "csilk/core/server/server.h"
#include "internal/ext_registry.h"

static int g_dtor_calls = 0;
static int g_ext_teardown_calls = 0;

static void
test_dtor(const void* value, void* user_data)
{
    (void)user_data;
    g_dtor_calls++;
    free((void*)value);
}

static void
visit_collect(const char* name, const void* value, void* user_data, void* ctx)
{
    (void)name;
    (void)user_data;
    int* sum = (int*)ctx;
    *sum += *(const int*)value;
}

static int
read_double(const void* value, void* user_data, void* ctx)
{
    (void)user_data;
    *(int*)ctx = (*(const int*)value) * 2;
    return 0;
}

static void
test_ext_registry_basic(void)
{
    csilk_ext_registry_t* reg = _csilk_ext_registry_new();
    assert(reg != NULL);

    int* v1 = malloc(sizeof(int));
    int* v2 = malloc(sizeof(int));
    int* v3 = malloc(sizeof(int));
    *v1 = 10;
    *v2 = 20;
    *v3 = 30;

    int scope_a = 1;
    int scope_b = 2;

    assert(_csilk_ext_registry_register(reg, &scope_a, "ns1", "k1", v1, NULL, test_dtor, false) ==
           0);
    /* Duplicate with overwrite=false must fail */
    assert(_csilk_ext_registry_register(reg, &scope_a, "ns1", "k1", v2, NULL, test_dtor, false) ==
           -1);
    /* Different namespace or scope with same name must succeed */
    assert(_csilk_ext_registry_register(reg, &scope_a, "ns2", "k1", v2, NULL, test_dtor, false) ==
           0);
    assert(_csilk_ext_registry_register(reg, &scope_b, "ns1", "k1", v3, NULL, test_dtor, false) ==
           0);

    assert(_csilk_ext_registry_count(reg, &scope_a, "ns1") == 1);
    assert(_csilk_ext_registry_count(reg, &scope_a, "ns2") == 1);
    assert(_csilk_ext_registry_count(reg, &scope_b, "ns1") == 1);

    const void* out = NULL;
    assert(_csilk_ext_registry_get(reg, &scope_a, "ns1", "k1", &out, NULL) == 0);
    assert(*(const int*)out == 10);

    int doubled = 0;
    assert(_csilk_ext_registry_read(reg, &scope_a, "ns1", "k1", read_double, &doubled) == 0);
    assert(doubled == 20);

    /* Overwrite invokes old dtor */
    int* v1_new = malloc(sizeof(int));
    *v1_new = 42;
    int prev_dtors = g_dtor_calls;
    assert(_csilk_ext_registry_register(
               reg, &scope_a, "ns1", "k1", v1_new, NULL, test_dtor, true) == 0);
    assert(g_dtor_calls == prev_dtors + 1);

    int sum = 0;
    _csilk_ext_registry_foreach(reg, &scope_a, "ns1", visit_collect, &sum);
    assert(sum == 42);

    /* Clear scope_a removes both ns1 and ns2 under scope_a, leaves scope_b intact */
    _csilk_ext_registry_clear_scope(reg, &scope_a);
    assert(_csilk_ext_registry_count(reg, &scope_a, "ns1") == 0);
    assert(_csilk_ext_registry_count(reg, &scope_a, "ns2") == 0);
    assert(_csilk_ext_registry_count(reg, &scope_b, "ns1") == 1);

    assert(_csilk_ext_registry_unregister(reg, &scope_b, "ns1", "k1") == 0);
    assert(_csilk_ext_registry_unregister(reg, &scope_b, "ns1", "k1") == -1);

    _csilk_ext_registry_free(reg);
    assert(g_dtor_calls == 4);
}

static void
test_metrics_cb(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer)
{
    (void)c;
    (void)emit;
    (void)writer;
}

static csilk_json_t*
test_admin_stats_cb(csilk_ctx_t* c)
{
    (void)c;
    return NULL;
}

static void
test_admin_mon_cb(csilk_ctx_t* c)
{
    (void)c;
}

static void
test_route_cb(csilk_ctx_t* c)
{
    (void)c;
}

static void
test_ext_teardown_cb(csilk_server_t* server)
{
    (void)server;
    g_ext_teardown_calls++;
}

static void
test_plugin_spi_public(void)
{
    static const int cap_v1 = 101;
    static const int cap_v2 = 202;

    assert(csilk_plugin_register_capability(NULL, &cap_v1) == -1);
    assert(csilk_plugin_register_capability("", &cap_v1) == -1);
    assert(csilk_plugin_get_capability(NULL) == NULL);
    assert(csilk_plugin_get_capability("") == NULL);

    assert(csilk_plugin_register_capability("test.cap.spi", &cap_v1) == 0);
    assert(csilk_plugin_get_capability("test.cap.spi") == &cap_v1);
    assert(csilk_plugin_register_capability("test.cap.spi", &cap_v2) == 0);
    assert(csilk_plugin_get_capability("test.cap.spi") == &cap_v2);
    assert(csilk_plugin_register_capability("test.cap.spi", NULL) == 0);
    assert(csilk_plugin_get_capability("test.cap.spi") == NULL);

    assert(csilk_obs_register_metrics("test_spi_mod", test_metrics_cb) == 0);
    assert(csilk_obs_register_admin_stats("test_spi_mod", test_admin_stats_cb) == 0);
    assert(csilk_obs_register_admin_monitor("test_spi_mod", test_admin_mon_cb, test_admin_mon_cb) ==
           0);
    assert(csilk_obs_register_route("test_spi_route", "GET", "/_spi_test", test_route_cb) == 0);

    csilk_server_t* srv = csilk_server_new(NULL);
    assert(srv != NULL);
    int dummy = 77;
    g_ext_teardown_calls = 0;
    assert(csilk_server_set_ext(NULL, "spi_ext", &dummy, test_ext_teardown_cb) == -1);
    assert(csilk_server_set_ext(srv, "spi_ext", &dummy, test_ext_teardown_cb) == 0);
    assert(csilk_server_get_ext(srv, "spi_ext") == &dummy);
    csilk_server_free(srv);
    assert(g_ext_teardown_calls == 1);
}

int
main(void)
{
    test_ext_registry_basic();
    test_plugin_spi_public();
    printf("test_ext_registry: ALL PASSED\n");
    return 0;
}
