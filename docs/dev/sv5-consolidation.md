# SOVERSION 5 Consolidation Design

Execution plan for the SOVERSION 4 → 5 major convergence. Inputs: the SOVERSION 5
removal list in [gates.md](gates.md). Target: public export count 616 → ~500, T2
budgets re-measured, one canonical naming per API concept.

**Status: C1–C7 executed and shipped in `v2.0.0` / `SOVERSION 5` (C4 Option A selected: zero export changes, VFTs kept; C6d moved `reflection` into T2 `openapi` — `openapi` budget 4 → 15 and floor 0.90 → 0.60; C7a/C7b moved `metrics` → `observability` and `jwt` → `middleware`). Post-2.0.1 C8 convergence removed `src/runtime/uring/` (0 ABI impact; converged on `libuv`) and extracted the 5 Maintenance `contrib/` packages into [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai). Only C8 T2 `db`/`mq` extraction remains deferred for future major evaluation.**

## 1. Branch & cycle strategy

1. Cut `release/sv5` from master after the 1.5.x freeze; 1.5.x receives no API
   removals (frozen gate stays green).
2. Execute candidates in the order below; each candidate is one PR-shaped unit
   with its own baseline regeneration.
3. After all candidates land: `cmake/options.cmake` version bump to `2.0.0` via
   `scripts/tag-release.sh`, SOVERSION 4 → 5, regenerate both baselines, tighten
   `cmake/modules.manifest` budgets to the new measured values, write CHANGELOG
   entry.

## 2. Execution order (gate-safe)

The frozen T2 gate is bidirectional, so the order is mandatory:

1. **Code first** (per candidate): remove/rename implementations and public
   headers; update all in-tree callers (`src/`, `tests/`, `examples/`,
   `python/` ctypes names).
2. **`check_tier_gates.sh --update-t2-baseline`** for each touched T2 module —
   do this before the CI lint job can see the new export set.
3. **`check_abi_compatibility.sh --update-baseline`** for the umbrella lib.
4. **Manifest ratchet**: only *after* symbols are gone may `api_budget` drop and
   `test_ratio_floor` rise (new floors must be ≤ new measured ratios, strict).
5. **Python ABI parity**: `tests/core/test_python_abi.c` + `test_abi_layout.py`
   with `CSILK_REQUIRE_ABI_PROBE=1` must pass for every renamed public symbol.
6. Both variants: Core-Only + Stable build, full `ctest`, 6 core fuzzers for
   30 s each.

## 3. Candidates

### C1 — remove `@deprecated` marks (already marked, zero in-tree callers)

- `csilk_respond_jsonrpc_result` / `csilk_respond_jsonrpc_error`
  (`include/csilk/core/ctx/response.h`, impl `src/http/ctx/response.c`).
  Migration path: `csilk_mcp_jsonrpc_*` (`csilk-ai`) or `csilk_json_*` +
  `csilk_respond_ok`. Update `tests/core/test_response_envelope.c` and
  `tests/app/test_jsonrpc_frames.c` to the mcp helper (or a local JSON-RPC
  fixture in the test) so the behavior is still covered by tests even after
  removal.
- Root shim `include/csilk/csilk.h` (one-line forward to `csilk/csilk.h`). Grep
  callers across `examples/` and `python/` first; the shim itself is kept
  available as an *internal* header only if the install package test still
  references it — verify `tests/cmake/test_package.cmake`.
- Net: −2 exports, −1 file.

### C2 — session family consolidation (`libcsilk-middleware`, 44 → ~30)

Current state: ~22 of 44 exports are session-related, split across two
generations of the API:

| Legacy generation | Consolidated target |
|---|---|
| `csilk_session_init`, `csilk_session_new`, `csilk_session_free` … | single `csilk_session_t* csilk_session_new(const csilk_session_opts_t*)` |
| `csilk_session_store_new` (3 variants) | `csilk_session_t` owns its TTL store; drop standalone store exports |
| `csilk_session_set_bind`, `csilk_session_set_*` | `csilk_session_use(c, sess)` middleware entry + `csilk_session_opts_t { ttl, max_entries, cookie_name, secure }` |
| `csilk_session_get`, `csilk_session_set` | keep, they are the stable read/write pair |

Design rules: one handle, one opts struct, one middleware entry point; everything
else either merged into those three or removed. `session_store` semantics (heap
TTL table, `atexit` cleanup) stay — they just stop being a public surface.

### C3 — ctx accessor prefix unification (`libcsilk-http`, 181 → ~120)

63 accessor exports mix four prefixes for one concept (request context
read/write). Rename the bare families to the ctx-prefixed form:

- `csilk_get_<x>` (36) → `csilk_ctx_get_<x>` — includes `get_body*`, `get_header*`,
  `get_param*`, `get_cookie`, `get_method`, `get_path*`, `get_query*`,
  `get_response*` (6), `get_status`, `get_string`, handler/ws accessors.
- `csilk_set_<x>` (14) → `csilk_ctx_set_<x>` — includes `set_cookie*`, `set_header`,
  `set_response_body*` (3), `set_status`, `set_string`, `set_on_ws_*`,
  `set_file_response`, `set_request_*`.
- **Collision audit (done for sv5 planning):** the existing
  `csilk_ctx_get_*`/`csilk_ctx_set_*` families (7+6: handler_path, handler_perm_*,
  loop, request_seq, server, storage_driver, async, cipher_driver, crypto_driver,
  sse, websocket) share **no name** with the 50 renames. `csilk_set_ex`
  (deferred-cleanup, `csilk_set_ex(c, key, ptr, destructor)`) →
  `csilk_ctx_set_ex`; it is the arena-RAII pattern referenced in AGENTS.md, so
  AGENTS.md + CONTRIBUTING.md examples must be updated in the same commit.
- Keep `csilk_server_get_*`/`server_set_*` (12+4) untouched — they are
  server-lifecycle, not request context.
- Keep `csilk_swar_*`, `csilk_view_*`, `csilk_str_view*` untouched.
- Net: −50 bare-prefix exports replaced by 50 ctx-prefixed ones (count-neutral
  for the library, but the *budget* counts exports per concept: the point is
  one canonical prefix; the api_budget gate stays, the export list shrinks only
  where C1/C2 removed symbols).

### C4 — crypto surface decision

Evidence (2026-12 quantitative audit): **both** `csilk_cipher_driver_t`
(`include/csilk/drivers/cipher.h`) and `csilk_crypto_driver_t`
(`include/csilk/crypto/crypto.h`) + their 4 setters
(`csilk_server_set_cipher_driver`, `csilk_ctx_set_cipher_driver`,
`csilk_server_set_crypto_driver`, `csilk_ctx_set_crypto_driver`) have **zero
in-tree consumers outside `src/base/crypto` and `src/http/ctx/ctx_crypto.c`**.
Furthermore, `cipher_dispatch.c` (613 LOC) exports 7 `csilk_rsa_*` /
`csilk_symmetric_*` symbols with zero in-tree business callers; `src/modules/middleware/jwt.c`
is the sole internal production consumer of `cipher_dispatch.c` (`_csilk_jwt_sign_with` /
`_csilk_jwt_verify_with`). Two options:

- **Option A:** keep the VFT as the single dispatch path; make the standalone
  `include/csilk/crypto/cipher.h` functions route through it (internal-only
  refactoring + doc unification). No export changes.
- **Option B (recommended):** drop both unused VFTs (`csilk_cipher_driver_t` and
  `csilk_crypto_driver_t`) and their 4 setter exports (`csilk_server_set_*_driver`,
  `csilk_ctx_set_*_driver`, −4 exports), delete `ctx_crypto.c` dispatch wrappers,
  and consolidate on direct OpenSSL in `cipher_openssl.c` / `crypto.c`. (If
  pluggable hardware/HSM offload is needed later, expose it via `ext_registry`
  rather than maintaining parallel VFTs; `jwt` moving to T2 under C7 also
  allows moving `csilk_rsa_*` / `csilk_symmetric_*` out of T1 `base`.)

### C5 — remove `CSILK_BUILD_FULL` alias handling (DONE at SOVERSION 4)

Deleted the `if(DEFINED CSILK_BUILD_FULL)` block from `cmake/options.cmake`.
This is a build-system-only change: no ABI impact, no exported-symbol change.
Use `CSILK_BUILD_STABLE=ON` directly instead.

### C6 — T1 zero-caller & non-core extraction (~2,306 LOC, −28 exports)

Quantitative audit of T1 Web Core identified four self-contained surfaces with
minimal or zero core Web usage (all marked `@deprecated SOVERSION 5` in headers):

- **`totp` (`(removed)`, 306 LOC, −6 exports):** zero non-test
  callers anywhere in-tree (`src/`, `contrib/`, `python/`, `examples/`). Move
  to T2/contrib or drop.
- **`secret` (`(removed)`, 545 LOC, −9 exports):** 8
  `csilk_secret_*` + `csilk_env_get`. The sole non-test caller (`mcp_stdio_pool.c`)
  was decoupled onto `getenv()` in SOVERSION 4; zero non-test callers remain.
- **`bcrypt` (`src/base/crypto/bcrypt.c`, 441 LOC, −2 exports):** zero business
  callers in-tree (only wrapped by `crypto.c`/`ctx_crypto.c`). Move to T2
  `middleware` or `contrib/`.
- **`reflection` (`src/base/reflection/*.c`, 1,014 LOC, −11 exports incl. `csilk_bind_reflect` / `csilk_json_reflect`):**
  `src/app/middleware/logger.c` (the sole T1 non-wrapper caller) was decoupled
  onto `csilk_json_object()` in SOVERSION 4. The sole remaining heavy consumer
  is T2 `openapi` (`src/modules/openapi/openapi_gen.c`); move `reflection` out
  of T1 Web Core into T2 alongside `openapi`.

### C7 — T1 middleware boundary unification (~1,493 LOC, −19 T1 exports)

Two domain middlewares currently live in `src/app/middleware/` (T1) instead of
their matching T2 domain modules:

- **`jwt.c` (860 LOC, 13 exports):** move from T1 `app` to T2 `middleware`
  (zero T1/T2 callers; consumed only by tests, examples, and Python bindings).
- **`metrics.c` (633 LOC, 6 exports):** move from T1 `app` to T2
  `observability` (already decoupled via `obs_registry` / `csilk_obs_register_metrics`).

### C8 — T2 heavy module & `contrib/` scope decisions

- **T2 `db` (5,708 LOC, 64 `api_budget` / 69 frozen) & `mq` (2,120 LOC, 15 `api_budget` / 20 frozen):**
  evaluate merging `db` with `contrib/db-drivers` into `contrib/db` (eliminating
  `sqlite3`/`libpq` from the main repo entirely) and moving `mq` (already
  decoupled via `CSILK_CAP_MQ_RUNTIME_OPS`, primary callers in extracted `workflow`)
  to `contrib/mq`. Main-repo T2 would retain only HTTP-adjacent `middleware`,
  `observability`, and `openapi`.
- **`uring` backend (`src/runtime/uring/`, 10 files, 3,527 LOC, 0 exports):**
  accounts for 38% of `src/runtime/` (`uring_fs` only serves `hot_reload.c`;
  `uring_udp` only serves `h3_transport_spi.c`). Measured 2026-12-06 on Intel
  i7-8550U (8-core), Linux `6.12.117`, `libuv 1.53.0`, `liburing 2.15`
  (`Release + -DCSILK_ENABLE_NATIVE_ARCH=ON`, 3-run median):
  - Built-in `test_http1_e2e_bench` (4 keep-alive clients × 5,000 reqs):
    - 1 worker: `libuv` 38.2k QPS / P99 390 us vs `UV_USE_IO_URING=1` 24.8k / 1,365 us vs native `io_uring` 22.0k / 980 us.
    - 4 workers: `libuv` 38.5k QPS / P99 636 us vs `UV_USE_IO_URING=1` 35.8k / 662 us vs native `io_uring` 28.9k / 923 us.
    - 8 workers: `libuv` 43.3k QPS / P99 329 us vs `UV_USE_IO_URING=1` 37.0k / 627 us vs native `io_uring` 39.7k / 402 us.
  - High-concurrency `wrk -t4 -c128 -d6s --latency`:
    - 4 workers: `libuv` 73.0k RPS / P99 8.68 ms vs `UV_USE_IO_URING=1` 70.3k / 8.69 ms vs native `io_uring` 46.7k (−36%) / 11.98 ms (+38%).
    - 8 workers: `libuv` 58.2k RPS / P99 11.67 ms vs `UV_USE_IO_URING=1` 52.0k / 11.57 ms vs native `io_uring` 56.7k / 14.74 ms (+26%).
  - **Status (executed post-2.0.1):** removed `src/runtime/uring/`, `CSILK_USE_URING`, `uring_buf.h` (removed), 8 uring-only tests, and `check_uring_equivalence.sh` (0 ABI impact; `csilk_server_config_t.enable_uring_sqpoll` retained as a reserved no-op field for SOVERSION 5 struct layout parity). Converged onto single-backend `libuv` (`UV_USE_IO_URING=1` remains available on Linux).
- **`contrib/` Maintenance split (~42,014 LOC, executed post-2.0.1):** moved the 5 Maintenance packages
  (`workflow` 16,123 + `ai` 8,016 + `raft` 7,773 + `vector` 5,134 + `mcp` 4,968)
  with full git history into [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai),
  leaving only Active Web extensions (`http3`, `grpc`, `permission`, `db-drivers`)
  and Experimental `wasm` in-repo.

## 4. Budget targets (manifest, tightened in step 4)

| Scope | Current | C1–C4 conservative | C1–C8 expanded | Driver |
|---|---|---|---|---|
| `libcsilk-middleware` | 44 budget (49 frozen) | ~30 | ~43 (with `jwt` +13, `bcrypt` +2, `session` −7..−14) | C2, C6, C7 |
| `libcsilk-observability` | 27 budget (32 frozen) | 27 | ~33 (with `metrics` +6) | C7 |
| `libcsilk-openapi` | 4 budget (9 frozen) | 4 | ~15 (with `reflection` +11, or separate T2) | C6 |
| `libcsilk-db` | 64 budget (69 frozen) | 64 | extracted to `contrib/db` (−64) | C8 |
| `libcsilk-mq` | 15 budget (20 frozen) | 15 | extracted to `contrib/mq` (−15) | C8 |
| T1 Web Core (`libcsilk`) | ~457 exports | ~451 (C1 −2, C4B −4) | ~405 (C1 −2, C4B −4, C6 −28, C7 −19) | C1, C4B, C6, C7 |
| Main baseline total | 616 lines | ~606–610 | ~450–480 | C1–C8 combined |
| T1 json family | 64 decls | 64 (frozen, canonical 4 families) | 64 | gates.md rule |

> Note: [sv5-baseline-preview.md](sv5-baseline-preview.md) currently models C1–C4 only and will be updated once C6–C8 scope is finalized.

New test floors: re-measure after removals, pin one step *below* measured
ratios (same rule that produced `mq` 0.47).

## 5. New-API rule (ratchet input)

From sv5 onward, every new public `csilk_*` export must carry either
`@deprecated SOVERSION N` or a one-line convergence note in its doxygen block
(gates.md "New-API rule"). Review enforces it; the ABI gate cannot detect the
absence mechanically.

## 6. Exit checklist (C1–C7 shipped)

- [x] `ldd build_core/libcsilk.so | grep -qiE "sqlite|curl"` still non-zero
- [x] `check_abi_compatibility.sh` green on regenerated baseline (592 symbols)
- [x] `check_tier_gates.sh --t2-frozen-check` green on regenerated T2 baselines
- [x] `check_module_manifest.sh` green with ratcheted budgets
- [x] `test_python_abi` + `CSILK_REQUIRE_ABI_PROBE=1 test_abi_layout.py` green
- [x] both variants full `ctest` green; 6 core fuzzers clean at 30 s
- [x] CHANGELOG.md + CHANGELOG.zh-CN.md v2.0.0 entry lists removed/renamed
      symbols with migration paths
- [x] `SOVERSION "5"` + `tag-release.sh 2.0.x` + `check_version_sync.sh` green
