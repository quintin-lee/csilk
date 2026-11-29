#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/internal/ext_registry.h"

static int g_dtor_calls = 0;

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

int
main(void)
{
    test_ext_registry_basic();
    printf("test_ext_registry: ALL PASSED\n");
    return 0;
}
