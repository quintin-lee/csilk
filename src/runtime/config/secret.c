#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "csilk/core/platform.h"
#include "csilk/core/secret.h"
#include "csilk/core/sync.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_TEST_OVERRIDES 32
#define TLS_BUF_SIZE 2048

typedef struct {
    char key[128];
    char value[1024];
} test_override_t;

static csilk_mutex_t           s_secret_lock;
static csilk_once_t            s_secret_once = CSILK_ONCE_INIT;
static csilk_secret_manager_fn s_secret_manager = NULL;
static char                    s_custom_prefix[64] = {0};
static test_override_t*        s_test_overrides = NULL;
static size_t                  s_override_count = 0;
static bool                    s_test_mode = false;
static bool                    s_test_mode_initialized = false;

/* ---- External-provider result cache (bounded, TTL) ----
 * The external Secret Manager callback may be slow (Vault/HTTP); we invoke it
 * OUTSIDE s_secret_lock so a slow provider cannot stall every thread that
 * touches any secret. Its results are cached lazily here (fixed table + FNV
 * hash + monotonic-TTL) on first provider hit so idle processes pay 0 .bss. */
#define SECRET_CACHE_ENTRIES 64
typedef struct {
    char     key[128];
    char     value[1024];
    uint64_t expires_ms; /* 0 = empty slot; else monotonic-ms expiry */
} secret_cache_entry_t;
static secret_cache_entry_t* s_secret_cache = NULL;

static _Thread_local char   s_tls_secret_ring[4][TLS_BUF_SIZE];
static _Thread_local size_t s_tls_secret_idx = 0;
static _Thread_local char   s_tls_env_ring[4][TLS_BUF_SIZE];
static _Thread_local size_t s_tls_env_idx = 0;

static const char* const FORBIDDEN_PATTERNS[] = {
    "change-me", "default-secret", "hard-coded-secret", "replace-with-", NULL};

static void secret_secure_zero(void* ptr, size_t len);

static void
secret_atexit_cleanup(void)
{
    if (s_test_overrides) {
        secret_secure_zero(s_test_overrides, MAX_TEST_OVERRIDES * sizeof(test_override_t));
        free(s_test_overrides);
        s_test_overrides = NULL;
    }
    if (s_secret_cache) {
        secret_secure_zero(s_secret_cache, SECRET_CACHE_ENTRIES * sizeof(secret_cache_entry_t));
        free(s_secret_cache);
        s_secret_cache = NULL;
    }
}

static void
secret_lock_init(void)
{
    csilk_mutex_init(&s_secret_lock);
    atexit(secret_atexit_cleanup);
}

static void
ensure_lock_init(void)
{
    csilk_once(&s_secret_once, secret_lock_init);
}

static test_override_t*
ensure_test_overrides(void)
{
    if (!s_test_overrides) {
        s_test_overrides = calloc(MAX_TEST_OVERRIDES, sizeof(test_override_t));
    }
    return s_test_overrides;
}

static secret_cache_entry_t*
ensure_secret_cache(void)
{
    if (!s_secret_cache) {
        s_secret_cache = calloc(SECRET_CACHE_ENTRIES, sizeof(secret_cache_entry_t));
    }
    return s_secret_cache;
}

/* Monotonic-ms clock for cache expiry (immune to wall-clock step). */
static uint64_t
secret_now_ms(void)
{
    return csilk_monotonic_ns() / 1000000ULL;
}

/* FNV-1a 64-bit over the key -> cache slot. */
static size_t
secret_cache_slot(const char* key)
{
    uint64_t h = 1469598101534361881ULL;
    for (const unsigned char* p = (const unsigned char*)key; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return (size_t)(h % SECRET_CACHE_ENTRIES);
}

/* Wipe secret buffers without relying on platform-specific explicit_bzero. */
static void
secret_secure_zero(void* ptr, size_t len)
{
    if (!ptr || len == 0) {
        return;
    }
    volatile unsigned char* p = (volatile unsigned char*)ptr;
    while (len--) {
        *p++ = 0;
    }
}

/* Callers MUST hold s_secret_lock. Stores key/value with a TTL. */
static void
secret_cache_put(const char* key, const char* value, uint64_t ttl_ms)
{
    secret_cache_entry_t* cache = ensure_secret_cache();
    if (!cache) {
        return;
    }
    secret_cache_entry_t* e = &cache[secret_cache_slot(key)];
    secret_secure_zero(e, sizeof(*e));
    strncpy(e->key, key, sizeof(e->key) - 1);
    e->key[sizeof(e->key) - 1] = '\0';
    strncpy(e->value, value, sizeof(e->value) - 1);
    e->value[sizeof(e->value) - 1] = '\0';
    e->expires_ms = secret_now_ms() + ttl_ms;
}

/* Callers MUST hold s_secret_lock. Returns true and fills [out,out_size] when
 * a non-expired cache entry matches. */
static bool
secret_cache_get(const char* key, char* out, size_t out_size)
{
    if (!s_secret_cache) {
        return false;
    }
    secret_cache_entry_t* e = &s_secret_cache[secret_cache_slot(key)];
    if (e->expires_ms == 0 || strncmp(e->key, key, sizeof(e->key)) != 0) {
        return false;
    }
    if (e->expires_ms <= secret_now_ms()) {
        secret_secure_zero(e, sizeof(*e)); /* wipe expired secret */
        return false;
    }
    strncpy(out, e->value, out_size - 1);
    out[out_size - 1] = '\0';
    return true;
}

static void
init_test_mode_from_env(void)
{
    if (s_test_mode_initialized) {
        return;
    }
    /* Only an explicit CSILK_TEST opt-in may relax production secret checks.
     * CI=true is inherited by many container images, Kubernetes sidecars and
     * CI runners and MUST NOT disable the forbidden-secret guard. */
    const char* env_test = getenv("CSILK_TEST");
    if (env_test && env_test[0] && strcmp(env_test, "0") != 0) {
        s_test_mode = true;
    }
    s_test_mode_initialized = true;
}

void
csilk_secret_set_test_mode(bool enabled)
{
    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    s_test_mode = enabled;
    s_test_mode_initialized = true;
    csilk_mutex_unlock(&s_secret_lock);
}

bool
csilk_secret_is_test_mode(void)
{
    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    init_test_mode_from_env();
    bool mode = s_test_mode;
    csilk_mutex_unlock(&s_secret_lock);
    return mode;
}

void
csilk_secret_set_manager(csilk_secret_manager_fn fn)
{
    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    s_secret_manager = fn;
    csilk_mutex_unlock(&s_secret_lock);
}

void
csilk_secret_set_prefix(const char* prefix)
{
    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    if (prefix && prefix[0]) {
        strncpy(s_custom_prefix, prefix, sizeof(s_custom_prefix) - 1);
        s_custom_prefix[sizeof(s_custom_prefix) - 1] = '\0';
        /* Strip trailing underscore if present */
        size_t l = strlen(s_custom_prefix);
        if (l > 0 && s_custom_prefix[l - 1] == '_') {
            s_custom_prefix[l - 1] = '\0';
        }
    } else {
        s_custom_prefix[0] = '\0';
    }
    csilk_mutex_unlock(&s_secret_lock);
}

void
csilk_secret_set_test_override(const char* key, const char* value)
{
    if (!key || !key[0]) {
        return;
    }
    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    s_test_mode = true;
    s_test_mode_initialized = true;

    test_override_t* overrides = ensure_test_overrides();
    if (!overrides) {
        csilk_mutex_unlock(&s_secret_lock);
        return;
    }

    for (size_t i = 0; i < s_override_count; i++) {
        if (strcasecmp(overrides[i].key, key) == 0) {
            if (value) {
                secret_secure_zero(overrides[i].value, sizeof(overrides[i].value));
                strncpy(overrides[i].value, value, sizeof(overrides[i].value) - 1);
                overrides[i].value[sizeof(overrides[i].value) - 1] = '\0';
            } else {
                overrides[i] = overrides[s_override_count - 1];
                s_override_count--;
                secret_secure_zero(&overrides[s_override_count], sizeof(overrides[0]));
            }
            csilk_mutex_unlock(&s_secret_lock);
            return;
        }
    }

    if (value && s_override_count < MAX_TEST_OVERRIDES) {
        strncpy(overrides[s_override_count].key, key, sizeof(overrides[s_override_count].key) - 1);
        overrides[s_override_count].key[sizeof(overrides[s_override_count].key) - 1] = '\0';
        strncpy(overrides[s_override_count].value,
                value,
                sizeof(overrides[s_override_count].value) - 1);
        overrides[s_override_count].value[sizeof(overrides[s_override_count].value) - 1] = '\0';
        s_override_count++;
    }
    csilk_mutex_unlock(&s_secret_lock);
}

void
csilk_secret_clear_test_overrides(void)
{
    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    if (s_test_overrides) {
        secret_secure_zero(s_test_overrides, MAX_TEST_OVERRIDES * sizeof(test_override_t));
    }
    s_override_count = 0;
    csilk_mutex_unlock(&s_secret_lock);
}

/**
 * @brief Portable case-insensitive substring search.
 *
 * glibc exposes strcasestr under _GNU_SOURCE; MSVC / MSYS2 (UCRT) and
 * macOS (libSystem) do not.  The WAF middleware has an equivalent
 * helper (_csilk_strcasestr_pattern) but that lives in a T2 module
 * which the runtime layer cannot depend on, so this TU inlines a
 * local O(n*m) implementation using tourol from <ctype.h>.
 *
 * @param haystack  NUL-terminated string to search.
 * @param needle    NUL-terminated pattern (must already be lowercase).
 * @return 1 if @p needle is found in @p haystack (case-insensitive), 0 otherwise.
 */
static int
_csilk_strcasestr_local(const char* haystack, const char* needle)
{
    if (!haystack || !needle) {
        return 0;
    }
    size_t haystack_len = strlen(haystack);
    size_t needle_len = strlen(needle);
    if (needle_len > haystack_len) {
        return 0;
    }
    for (size_t i = 0; i <= haystack_len - needle_len; i++) {
        size_t j;
        for (j = 0; j < needle_len; j++) {
            if (toupper((unsigned char)haystack[i + j]) != toupper((unsigned char)needle[j])) {
                break;
            }
        }
        if (j == needle_len) {
            return 1;
        }
    }
    return 0;
}

static bool
contains_forbidden_pattern(const char* val)
{
    if (!val) {
        return false;
    }
    for (int i = 0; FORBIDDEN_PATTERNS[i] != NULL; i++) {
        if (_csilk_strcasestr_local(val, FORBIDDEN_PATTERNS[i])) {
            return true;
        }
    }
    return false;
}

static int
read_secret_from_file(const char* filepath, char* out, size_t out_size)
{
    if (!filepath || !filepath[0] || !out || out_size == 0) {
        return -1;
    }
    FILE* fp = fopen(filepath, "r");
    if (!fp) {
        return -1;
    }

    size_t n = fread(out, 1, out_size - 1, fp);
    fclose(fp);
    out[n] = '\0';

    while (n > 0 &&
           (out[n - 1] == '\r' || out[n - 1] == '\n' || out[n - 1] == ' ' || out[n - 1] == '\t')) {
        out[--n] = '\0';
    }

    return (n > 0) ? 0 : -1;
}

const char*
csilk_secret_get(const char* key, char* out, size_t out_size)
{
    if (!key || !key[0] || (out && out_size == 0)) {
        return NULL;
    }

    char*  target_buf = out ? out : s_tls_secret_ring[(s_tls_secret_idx++) & 3];
    size_t target_sz = out ? out_size : sizeof(s_tls_secret_ring[0]);
    target_buf[0] = '\0';

    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    init_test_mode_from_env();
    bool is_test = s_test_mode;
    char prefix[64];
    strncpy(prefix, s_custom_prefix, sizeof(prefix) - 1);
    prefix[sizeof(prefix) - 1] = '\0';

    /* 1. In-memory test overrides */
    for (size_t i = 0; i < s_override_count; i++) {
        if (strcasecmp(s_test_overrides[i].key, key) == 0) {
            strncpy(target_buf, s_test_overrides[i].value, target_sz - 1);
            target_buf[target_sz - 1] = '\0';
            csilk_mutex_unlock(&s_secret_lock);
            return target_buf;
        }
        if (prefix[0] && strncasecmp(key, prefix, strlen(prefix)) == 0 &&
            key[strlen(prefix)] == '_' &&
            strcasecmp(s_test_overrides[i].key, key + strlen(prefix) + 1) == 0) {
            strncpy(target_buf, s_test_overrides[i].value, target_sz - 1);
            target_buf[target_sz - 1] = '\0';
            csilk_mutex_unlock(&s_secret_lock);
            return target_buf;
        }
    }

    /* 2. External Secret Manager (bounded TTL cache; provider runs OUTSIDE
     *    s_secret_lock so a slow Vault/HTTP callback cannot stall every other
     *    thread that touches any secret). */
    bool lock_held = true;
    if (s_secret_manager) {
        /* 2a. Serve from the provider-result cache if a non-expired entry
         *     exists (cache is guarded by the same s_secret_lock). */
        if (secret_cache_get(key, target_buf, target_sz)) {
            csilk_mutex_unlock(&s_secret_lock);
            lock_held = false;
            goto validate_and_return;
        }

        /* 2b. Cache miss: release the lock, then invoke the provider WITHOUT
         *     holding s_secret_lock. */
        csilk_mutex_unlock(&s_secret_lock);
        lock_held = false;

        int provider_rc = s_secret_manager(key, target_buf, target_sz);
        if (provider_rc == 0 && target_buf[0] != '\0') {
            /* Cache the hit (60 s TTL) so the next lookup skips the provider. */
            csilk_mutex_lock(&s_secret_lock);
            secret_cache_put(key, target_buf, 60 * 1000);
            csilk_mutex_unlock(&s_secret_lock);
            goto validate_and_return;
        }
        /* Provider miss/failure -> fall through to the env / file providers.
         * lock_held is already false; skip the trailing unlock below. */
    }
    if (lock_held) {
        csilk_mutex_unlock(&s_secret_lock);
    }

    /* 3. Environment Provider */
    const char* env_val = getenv(key);
    if (!env_val && prefix[0]) {
        char full_env[128];
        snprintf(full_env, sizeof(full_env), "%s_%s", prefix, key);
        env_val = getenv(full_env);
    }
    if (!env_val && strncasecmp(key, "CSILK_", 6) != 0) {
        char csilk_env[128];
        snprintf(csilk_env, sizeof(csilk_env), "CSILK_%s", key);
        env_val = getenv(csilk_env);
    }
    if (!env_val && strncasecmp(key, "CSILK_", 6) == 0) {
        env_val = getenv(key + 6);
    }

    if (env_val && env_val[0] != '\0') {
        strncpy(target_buf, env_val, target_sz - 1);
        target_buf[target_sz - 1] = '\0';
        goto validate_and_return;
    }

    /* 4. File Provider */
    char file_env[128];
    snprintf(file_env, sizeof(file_env), "%s_FILE", key);
    const char* custom_file = getenv(file_env);
    if (!custom_file && prefix[0]) {
        snprintf(file_env, sizeof(file_env), "%s_%s_FILE", prefix, key);
        custom_file = getenv(file_env);
    }
    if (!custom_file && strncasecmp(key, "CSILK_", 6) != 0) {
        snprintf(file_env, sizeof(file_env), "CSILK_%s_FILE", key);
        custom_file = getenv(file_env);
    }
    if (custom_file && custom_file[0] != '\0') {
        if (read_secret_from_file(custom_file, target_buf, target_sz) == 0) {
            goto validate_and_return;
        }
    }

    /* Lowercase key for container secret paths */
    const char* pure_name = key;
    if (prefix[0] && strncasecmp(key, prefix, strlen(prefix)) == 0 && key[strlen(prefix)] == '_') {
        pure_name = key + strlen(prefix) + 1;
    } else if (strncasecmp(key, "CSILK_", 6) == 0) {
        pure_name = key + 6;
    }

    char   lower_name[64];
    size_t klen = strlen(pure_name);
    if (klen < sizeof(lower_name)) {
        for (size_t i = 0; i < klen; i++) {
            lower_name[i] = (char)tolower((unsigned char)pure_name[i]);
        }
        lower_name[klen] = '\0';

        char secret_path[256];
        /* /run/secrets/xxx (Docker / Kubernetes secret mounts) */
        snprintf(secret_path, sizeof(secret_path), "/run/secrets/%s", lower_name);
        if (read_secret_from_file(secret_path, target_buf, target_sz) == 0) {
            goto validate_and_return;
        }

        /* config/secrets/xxx (local file path) */
        snprintf(secret_path, sizeof(secret_path), "config/secrets/%s", lower_name);
        if (read_secret_from_file(secret_path, target_buf, target_sz) == 0) {
            goto validate_and_return;
        }
    }

    return NULL;

validate_and_return:
    /* Circuit breaker: reject default placeholder/weak secret in non-test mode */
    if (!is_test && contains_forbidden_pattern(target_buf)) {
        fprintf(stderr,
                "[CSILK SECURITY ERROR] Secret '%s' matched forbidden default pattern. "
                "Production execution refused! Please configure a secure secret.\n",
                key);
        secret_secure_zero(target_buf, target_sz);
        return NULL;
    }

    return target_buf;
}

const char*
csilk_env_get(const char* key, char* out, size_t out_size, const char* default_val)
{
    if (!key || !key[0] || (out && out_size == 0)) {
        return default_val;
    }

    char*  target_buf = out ? out : s_tls_env_ring[(s_tls_env_idx++) & 3];
    size_t target_sz = out ? out_size : sizeof(s_tls_env_ring[0]);
    target_buf[0] = '\0';

    const char* sec = csilk_secret_get(key, target_buf, target_sz);
    if (sec && sec[0] != '\0') {
        return sec;
    }

    ensure_lock_init();
    csilk_mutex_lock(&s_secret_lock);
    char prefix[64];
    strncpy(prefix, s_custom_prefix, sizeof(prefix) - 1);
    prefix[sizeof(prefix) - 1] = '\0';
    csilk_mutex_unlock(&s_secret_lock);

    const char* val = getenv(key);
    if (!val && prefix[0]) {
        char full_env[128];
        snprintf(full_env, sizeof(full_env), "%s_%s", prefix, key);
        val = getenv(full_env);
    }
    if (!val && strncasecmp(key, "CSILK_", 6) != 0) {
        char csilk_env[128];
        snprintf(csilk_env, sizeof(csilk_env), "CSILK_%s", key);
        val = getenv(csilk_env);
    }

    if (val && val[0] != '\0') {
        strncpy(target_buf, val, target_sz - 1);
        target_buf[target_sz - 1] = '\0';
        return target_buf;
    }

    if (default_val) {
        strncpy(target_buf, default_val, target_sz - 1);
        target_buf[target_sz - 1] = '\0';
        return target_buf;
    }

    return NULL;
}

bool
csilk_secret_is_valid(const char* key)
{
    char        buf[128];
    const char* val = csilk_secret_get(key, buf, sizeof(buf));
    bool        valid = (val != NULL && val[0] != '\0');
    secret_secure_zero(buf, sizeof(buf));
    return valid;
}
