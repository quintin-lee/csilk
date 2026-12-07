#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_compat.h"

#include "csilk/core/secret.h"

static int
mock_secret_manager(const char* key, char* out, size_t out_size)
{
    if (strcmp(key, "VAULT_KEY") == 0) {
        snprintf(out, out_size, "vault-token-xyz");
        return 0;
    }
    return -1;
}

static void
test_test_overrides(void)
{
    csilk_secret_clear_test_overrides();
    csilk_secret_set_test_override("JWT_SECRET", "super-secret-jwt-key");

    char        buf[128];
    const char* val = csilk_secret_get("JWT_SECRET", buf, sizeof(buf));
    assert(val != NULL);
    assert(strcmp(val, "super-secret-jwt-key") == 0);

    /* Test prefix matching */
    csilk_secret_set_prefix("MINEFOLIO");
    val = csilk_secret_get("MINEFOLIO_JWT_SECRET", buf, sizeof(buf));
    assert(val != NULL);
    assert(strcmp(val, "super-secret-jwt-key") == 0);

    /* Remove single override and clear remaining */
    csilk_secret_set_test_override("JWT_SECRET", NULL);
    assert(csilk_secret_get("JWT_SECRET", buf, sizeof(buf)) == NULL);

    /* Clear overrides */
    csilk_secret_clear_test_overrides();
    csilk_secret_set_prefix(NULL);
}

static void
test_env_and_file_provider(void)
{
    /* Environment lookup */
    csilk_test_setenv("CSILK_DB_PASS", "db-pass-secure");
    char        buf[128];
    const char* val = csilk_secret_get("DB_PASS", buf, sizeof(buf));
    assert(val != NULL);
    assert(strcmp(val, "db-pass-secure") == 0);
    csilk_test_unsetenv("CSILK_DB_PASS");

    /* File lookup */
    char tmp_file[CSILK_PATH_MAX];
    int  fd = csilk_test_mkstemp(tmp_file, sizeof(tmp_file), "csilk_sec");
    assert(fd >= 0);
    const char* file_content = "secret-from-disk\r\n";
    assert((size_t)csilk_write_fd(fd, file_content, strlen(file_content)) == strlen(file_content));
    csilk_close_fd(fd);

    csilk_test_setenv("CSILK_DISK_KEY_FILE", tmp_file);
    val = csilk_secret_get("DISK_KEY", buf, sizeof(buf));
    assert(val != NULL);
    assert(strcmp(val, "secret-from-disk") == 0);

    csilk_test_unsetenv("CSILK_DISK_KEY_FILE");
    csilk_unlink(tmp_file);
}

static void
test_external_manager(void)
{
    csilk_secret_set_manager(mock_secret_manager);

    char        buf[128];
    const char* val = csilk_secret_get("VAULT_KEY", buf, sizeof(buf));
    assert(val != NULL);
    assert(strcmp(val, "vault-token-xyz") == 0);

    val = csilk_secret_get("NON_EXISTENT_KEY", buf, sizeof(buf));
    assert(val == NULL);

    csilk_secret_set_manager(NULL);
}

/* Mock that counts how many times the provider is actually invoked. */
static atomic_int s_mock_provider_calls;

static int
counting_secret_manager(const char* key, char* out, size_t out_size)
{
    atomic_fetch_add_explicit(&s_mock_provider_calls, 1, memory_order_relaxed);
    if (strcmp(key, "COUNTED_KEY") == 0) {
        snprintf(out, out_size, "counted-value");
        return 0;
    }
    return -1;
}

/**
 * Regression: provider results are cached, so a repeated lookup of the same
 * key must NOT re-invoke the (possibly slow) external provider. */
static void
test_external_manager_cached(void)
{
    s_mock_provider_calls = 0;
    csilk_secret_set_manager(counting_secret_manager);

    char        buf[128];
    const char* val = csilk_secret_get("COUNTED_KEY", buf, sizeof(buf));
    assert(val != NULL && strcmp(val, "counted-value") == 0);
    assert(atomic_load_explicit(&s_mock_provider_calls, memory_order_relaxed) == 1);

    /* Second lookup of the same key must be served from the cache -> the
     * provider call count must remain 1. */
    val = csilk_secret_get("COUNTED_KEY", buf, sizeof(buf));
    assert(val != NULL && strcmp(val, "counted-value") == 0);
    assert(atomic_load_explicit(&s_mock_provider_calls, memory_order_relaxed) == 1);

    csilk_secret_set_manager(NULL);
}

static void
test_safety_circuit_breaker(void)
{
    csilk_test_setenv("CSILK_DANGEROUS_SECRET", "please-change-me-later");

    /* In production mode, forbidden pattern must trip circuit breaker */
    csilk_secret_set_test_mode(false);
    assert(csilk_secret_is_test_mode() == false);

    char buf[128];
    memset(buf, 'X', sizeof(buf));
    const char* val = csilk_secret_get("DANGEROUS_SECRET", buf, sizeof(buf));
    assert(val == NULL);
    for (size_t i = 0; i < sizeof(buf); i++) {
        assert(buf[i] == '\0');
    }
    assert(csilk_secret_is_valid("DANGEROUS_SECRET") == false);

    /* In test mode, allowed */
    csilk_secret_set_test_mode(true);
    assert(csilk_secret_is_test_mode() == true);
    val = csilk_secret_get("DANGEROUS_SECRET", buf, sizeof(buf));
    assert(val != NULL);
    assert(strcmp(val, "please-change-me-later") == 0);

    csilk_test_unsetenv("CSILK_DANGEROUS_SECRET");
}

static void
test_env_get_fallback(void)
{
    char        buf[128];
    const char* val = csilk_env_get("NON_EXISTENT_CFG", buf, sizeof(buf), "default-val-8080");
    assert(val != NULL);
    assert(strcmp(val, "default-val-8080") == 0);
}

static void
test_zero_out_size_safety(void)
{
    char sentinel[4] = {'A', 'B', 'C', 'D'};
    assert(csilk_secret_get("ANY_KEY", sentinel, 0) == NULL);
    assert(sentinel[0] == 'A');
    const char* fb = csilk_env_get("NON_EXISTENT_ZERO", sentinel, 0, "fallback");
    assert(fb != NULL && strcmp(fb, "fallback") == 0);
    assert(sentinel[0] == 'A');
}

int
main(void)
{
    test_test_overrides();
    test_env_and_file_provider();
    test_external_manager();
    test_external_manager_cached();
    test_safety_circuit_breaker();
    test_env_get_fallback();
    test_zero_out_size_safety();
    return 0;
}
