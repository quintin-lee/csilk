# SOVERSION 5 — Symbol Mapping Table (B1/B2/B3)

**Status: design only — nothing here executes while SOVERSION is 4.**

This document records the exact `csilk_*` symbol mappings for the three
SOVERSION 5 consolidation candidates (B1 session, B2 ctx accessor prefix
unification, B3 crypto surface). These mappings are the input for stage C
execution and for regenerating `cmake/abi_baseline_symbols.txt` +
`cmake/abi_t2/*_frozen_symbols.txt`.

Evidence source: `nm -D --defined-only build_full/libcsilk-*.so.4`
(616 total `csilk_*` exports) + `include/` public headers.

---

## B1 — Session family consolidation (`libcsilk-middleware`, 44 → ~30)

### Current session-related exports (19 symbols)

| Symbol | Layer | B5 Target | Notes |
|--------|-------|-----------|-------|
| `csilk_session_init` | middleware | removed (merged into `csilk_session_new`) | |
| `csilk_session_init_server` | middleware | removed (merged into `csilk_session_new`) | |
| `csilk_session_start` | middleware | removed (merged into `csilk_session_new`) | |
| `csilk_session_destroy` | middleware | `csilk_session_free` | rename |
| `csilk_session_set` | middleware | **keep** (canonical) | |
| `csilk_session_get` | middleware | **keep** (canonical) | |
| `csilk_session_get_ex` | middleware | removed (merged into `csilk_session_get`) | `size_t*` made optional |
| `csilk_session_get_id` | middleware | **keep** | |
| `csilk_session_set_bind_client` | middleware | removed (merged into `csilk_session_opts_t.bind_client`) | |
| `csilk_session_set_ex` | middleware | removed (merged into `csilk_session_set`) | `cleanup` made optional |
| `csilk_session_set_len` | middleware | removed (merged into `csilk_session_set`) | `len` made optional |
| `csilk_session_set_max` | middleware | removed (merged into `csilk_session_opts_t.max_entries`) | global opts |
| `csilk_session_store_del` | storage backend | **keep** | store vtable |
| `csilk_session_store_destroy` | storage backend | **keep** | store vtable |
| `csilk_session_store_get` | storage backend | **keep** | store vtable |
| `csilk_session_store_new_local` | storage backend | **keep** | store vtable |
| `csilk_session_store_new_mq` | storage backend | **keep** | store vtable |
| `csilk_session_store_new_redis` | storage backend | **keep** | store vtable |
| `csilk_session_store_set` | storage backend | **keep** | store vtable |

### New API surface

```c
/** Opaque session handle. */
typedef struct csilk_session_s csilk_session_t;

/** Session creation options. */
typedef struct {
    int      bind_client;   /* 1 = bind session to specific client */
    size_t   max_entries;   /* replaces csilk_session_set_max */
    int32_t  ttl_sec;       /* default TTL, 0 = no expiry */
} csilk_session_opts_t;

/** Create a session bound to request context @p c. */
csilk_session_t* csilk_session_new(csilk_ctx_t* c,
                                   const csilk_session_opts_t* opts);

/** Destroy a session. */
void csilk_session_free(csik_session_t* s);

/* get/set/get_id/destroy keep their current signatures. */
```

**Export delta:** middleware `44 → ~30` (−14 net: −19 removed/renamed,
+5 new `session_new/free/opts`-adjacent, store layer untouched).

---

## B2 — ctx accessor prefix unification (`libcsilk-http`, 181 → ~120 concept)

### Current 63 accessor exports, 4 prefixes colliding

| Prefix | Count | Examples |
|--------|-------|----------|
| `csilk_ctx_get_*` | 7 | handler_path, handler_perm_required, handler_perm_resource, loop, request_seq, server, storage_driver |
| `csilk_ctx_set_*` | 6 | async, cipher_driver, crypto_driver, sse, storage_driver, websocket |
| `csilk_get_*` (bare) | 36 | arena, body/body_len/body_str/body_view, client_ip, cookie, file_fd, form_field, handler_count/handler_index, header/header_id/header_id_view/headers/header_view, method, on_ws_message, param/param_key/param_value/param_view/params_count, path/path_view, query/query_view, request_id, response_body/response_body_ownership, response_header/header_id/header_id_view/header_view, status, string |
| `csilk_set_*` (bare) | 14 | cookie/cookie_ex, ex, file_response, header, on_ws_message/on_ws_send, request_header, request_id, response_body/response_body_ex/response_body_pooled, status, string |

### Collision audit (completed)

The 13 existing `csilk_ctx_get_*`/`csilk_ctx_set_*` exports share **zero
names** with the 50 proposed renames. No symbol table collision.

### Mapping: bare → ctx-prefixed

| Bare symbol | Target symbol |
|-------------|---------------|
| `csilk_get_arena` | `csilk_ctx_get_arena` |
| `csilk_get_body` | `csilk_ctx_get_body` |
| `csilk_get_body_len` | `csilk_ctx_get_body_len` |
| `csilk_get_body_str` | `csilk_ctx_get_body_str` |
| `csilk_get_body_view` | `csilk_ctx_get_body_view` |
| `csilk_get_client_ip` | `csilk_ctx_get_client_ip` |
| `csilk_get_cookie` | `csilk_ctx_get_cookie` |
| `csilk_get_file_fd` | `csilk_ctx_get_file_fd` |
| `csilk_get_form_field` | `csilk_ctx_get_form_field` |
| `csilk_get_handler_count` | `csilk_ctx_get_handler_count` |
| `csilk_get_handler_index` | `csilk_ctx_get_handler_index` |
| `csilk_get_header` | `csilk_ctx_get_header` |
| `csilk_get_header_id` | `csilk_ctx_get_header_id` |
| `csilk_get_header_id_view` | `csilk_ctx_get_header_id_view` |
| `csilk_get_headers` | `csilk_ctx_get_headers` |
| `csilk_get_header_view` | `csilk_ctx_get_header_view` |
| `csilk_get_method` | `csilk_ctx_get_method` |
| `csilk_get_on_ws_message` | `csilk_ctx_get_on_ws_message` |
| `csilk_get_param` | `csilk_ctx_get_param` |
| `csilk_get_param_key` | `csilk_ctx_get_param_key` |
| `csilk_get_param_value` | `csilk_ctx_get_param_value` |
| `csilk_get_param_view` | `csilk_ctx_get_param_view` |
| `csilk_get_params_count` | `csilk_ctx_get_params_count` |
| `csilk_get_path` | `csilk_ctx_get_path` |
| `csilk_get_path_view` | `csilk_ctx_get_path_view` |
| `csilk_get_query` | `csilk_ctx_get_query` |
| `csilk_get_query_view` | `csilk_ctx_get_query_view` |
| `csilk_get_request_id` | `csilk_ctx_get_request_id` |
| `csilk_get_response_body` | `csilk_ctx_get_response_body` |
| `csilk_get_response_body_ownership` | `csilk_ctx_get_response_body_ownership` |
| `csilk_get_response_header` | `csilk_ctx_get_response_header` |
| `csilk_get_response_header_id` | `csilk_ctx_get_response_header_id` |
| `csilk_get_response_header_id_view` | `csilk_ctx_get_response_header_id_view` |
| `csilk_get_response_header_view` | `csilk_ctx_get_response_header_view` |
| `csilk_get_status` | `csilk_ctx_get_status` |
| `csilk_get_string` | `csilk_ctx_get_string` |
| `csilk_set_cookie` | `csilk_ctx_set_cookie` |
| `csilk_set_cookie_ex` | `csilk_ctx_set_cookie_ex` |
| `csilk_set_ex` | `csilk_ctx_set_ex` *(arena-RAII — update AGENTS.md/CONTRIBUTING.md examples)* |
| `csilk_set_file_response` | `csilk_ctx_set_file_response` |
| `csilk_set_header` | `csilk_ctx_set_header` |
| `csilk_set_on_ws_message` | `csilk_ctx_set_on_ws_message` |
| `csilk_set_on_ws_send` | `csilk_ctx_set_on_ws_send` |
| `csilk_set_request_header` | `csilk_ctx_set_request_header` |
| `csilk_set_request_id` | `csilk_ctx_set_request_id` |
| `csilk_set_response_body` | `csilk_ctx_set_response_body` |
| `csilk_set_response_body_ex` | `csilk_ctx_set_response_body_ex` |
| `csilk_set_response_body_pooled` | `csilk_ctx_set_response_body_pooled` |
| `csilk_set_status` | `csilk_ctx_set_status` |
| `csilk_set_string` | `csilk_ctx_set_string` |

### Kept unchanged

| Symbol | Reason |
|--------|--------|
| `csilk_ctx_get_*` (7 existing) | already canonical |
| `csilk_ctx_set_*` (6 existing) | already canonical |
| `csilk_server_get_*` (12) | server lifecycle, not request context |
| `csilk_server_set_*` (4) | server lifecycle, not request context |
| `csilk_swar_*`, `csilk_view_*`, `csilk_str_view*` | different domain |

**Export delta:** http `181` → conceptually `~120` (50 renames are
count-neutral per-symbol, but collapse 4 prefix families into 2; the
`api_budget` gate counts per-concept, so this tightens the budget).

---

## B3 — Crypto surface decision (`libcsilk-base`)

### Evidence

| Surface | File | Exports | In-tree consumers outside `base/crypto` |
|---------|------|---------|-----------------------------------------|
| Standalone API | `include/csilk/crypto/cipher.h` | `csilk_rsa_generate_keypair` (1) | 0 |
| Pluggable VFT | `include/csilk/drivers/cipher.h` | `csilk_cipher_driver_t` struct (0 fn decls) | 0 |
| Driver setters | `libcsilk-http` | `csilk_ctx_set_cipher_driver` (1) | 0 |
| Driver setters | `libcsilk-runtime` | `csilk_server_set_cipher_driver` (1) | 0 |
| Default impl | `src/base/crypto/cipher_openssl.c` | `csilk_default_cipher_driver` | internal only |

**Decision: Option A (selected)** — Verified as current state.

All standalone functions in `include/csilk/crypto/cipher.h`
(`csilk_symmetric_encrypt`, `csilk_symmetric_decrypt`,
`csilk_rsa_generate_keypair`, `csilk_rsa_encrypt`, `csilk_rsa_decrypt`,
`csilk_rsa_sign`, `csilk_rsa_verify`) already route through
`_csilk_*_with(NULL, ...)` in `src/base/crypto/cipher_dispatch.c`, which
resolves to `csilk_default_cipher_driver` (OpenSSL) or a user-installed
driver via `csilk_ctx_set_cipher_driver` / `csilk_server_set_cipher_driver`.

**Result: 0 export changes.** VFT remains as the sole dispatch path;
standalone API and pluggable drivers share the same code path. Option B
(drop VFT, −3 exports) was rejected — embedding users need BearSSL/HSM
pluggability.

---

## Stage C Execution Order (gate-safe)

Nothing below executes while SOVERSION is 4. Order is mandatory because
the T2 frozen gate is bidirectional:

1. **C1** — Remove `@deprecated` symbols (`respond_jsonrpc_*`, root shim `include/csilk/csilk.h`)
2. **C2** — Session family consolidation (B1 mapping)
3. **C3** — ctx accessor prefix unification (B2 mapping)
4. **C4** — Crypto surface decision (B3, owner confirms A or B)
5. **C5** — Regenerate baselines (`--update-t2-baseline` ×5, `--update-baseline`)
6. **C6** — Python ABI parity (`test_python_abi.c` + `CSILK_REQUIRE_ABI_PROBE=1`)
7. **C7** — Dual-variant full test (Core-Only + Stable)

---

## Baseline Preview (theoretical, pre-build)

| Baseline file | Current | B1 removed | B2 renamed | B3 Option A (selected) | Estimated SOV5 |
|---------------|---------|------------|------------|------------------------|----------------|
| `abi_baseline_symbols.txt` | 615 | −14 | 0 (renames are count-neutral) | 0 | ~601 |
| `abi_t2/middleware_frozen_symbols.txt` | 49 | −~10 (session subset) | 0 | 0 | ~39 |

*Note: B2 renames do not change export count; they change symbol names. The
baseline must list the NEW `csilk_ctx_*` names and drop the bare names.*
