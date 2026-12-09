# csilk — Gates, Governance & QA Reference

Policy details referenced by AGENTS.md: module boundaries, ABI baseline & T2 freeze,
manifest ratchet, tier policies, security/hot-path rules, packaging hygiene, and the
testing/coverage matrix. These are **enforced budgets** — changing one requires an
intentional, reviewed change.

## Module boundaries

- **Zero-bloat Web Core**: `CSILK_BUILD_STABLE` defaults to `OFF`. The 4 layered core
  targets must build standalone with zero `SQLite3` or `libcurl` linkage
  (`ldd build_core/libcsilk.so | grep -qiE "sqlite|curl"` must return non-zero).
  `SQLite3::SQLite3` and `CURL::libcurl` must never be pulled into Web Core, and Web
  Core must not contain simulated production stubs.
- **Strict downward dependency**: Web Core files (`src/base/`, `src/runtime/`,
  `src/http/`, `src/app/`) must not call optional-module symbols (`db`, `mq`,
  `observability`) unconditionally — register hooks/callbacks at runtime via
  `obs_registry.h` / `ext_registry.h` instead of `#ifdef` upward references.
- **Extensible server teardown**: per-server optional or stateful subsystems
  (`session`, `ws_room`, `otlp_trace`, `h3_state` via `h3_spi.h`, `mq`, etc.) must use
  `_csilk_server_set_ext()` / `_csilk_server_ensure_ext()` /
  `_csilk_server_register_teardown()` (executed LIFO on shutdown, max 16 slots in
  `srv_internal.h`) rather than hardcoding subsystem fields or teardown calls in
  `server_lifecycle.c`.

## ABI & public API (SOVERSION 5)

- **Export whitelist**: `cmake/libcsilk.map` restricts dynamic exports strictly to
  `csilk_*` (`global: csilk_*; local: *;`). Never invent non-`csilk_` public symbols;
  internal cross-TU symbols must use `_csilk_` and stay `static` whenever single-TU.
- **Opaque handle encapsulation**: `include/csilk/` headers expose only opaque pointer
  typedefs (`csilk_*_t`); concrete `struct csilk_*_s` layouts live in `src/`, and
  internal headers under `src/internal/` must never leak into public headers.
- **ABI baseline gate**: `bash ./scripts/check_abi_compatibility.sh
  build_full/libcsilk.so` checks exports against `cmake/abi_baseline_symbols.txt`
  (SOVERSION 5). Never remove or break existing baseline symbols within a major
  SOVERSION; intentionally adding/removing exported API in Stable mode requires
  regenerating `cmake/abi_baseline_symbols.txt` (commit the diff with the API change).
- **Python struct layout parity**: any edit to public structs mirrored by `ctypes` in
  `python/csilk/` must also update `tests/core/test_python_abi.c` and pass
  `test_abi_layout.py` with `CSILK_REQUIRE_ABI_PROBE=1`.

## API convergence ratchet (SOVERSION 5)

- **T2 module symbol freeze**: in-repo optional modules (`db`, `mq`, `observability`,
  `middleware`, `openapi`) are API-frozen at the symbol level. Every `csilk_*` symbol a
  module archive exports must already appear in
  `cmake/abi_t2/<module>_frozen_symbols.txt`; a new export fails
  `scripts/check_tier_gates.sh --t2-frozen-check` (wired into the CI lint job) until the
  baseline is deliberately regenerated with `--update-t2-baseline` and the diff committed
  and reviewed. This complements — does not replace — the numeric `api_budget` ceiling
  in `cmake/modules.manifest`.
- **Manifest ratchet**: `test_ratio_floor` only moves up and `api_budget` only moves down
  for existing T2 modules; `scripts/check_module_manifest.sh` enforces this against the
  last-committed manifest. New T2 modules must start with `test_ratio_floor >= 0.50`. As
  of the SOVERSION 5 convergence cycle, all existing T2 floors and budgets are pinned to
  their manifest bounds (`db` 0.59/64, `mq` 0.50/15, `observability` 0.50/33,
  `middleware` 0.73/50, `openapi` 0.60/15). Do not re-tighten
  these values without a new measurement pass; any further floor increase or budget
  decrease will immediately fail the gate until the underlying test count or symbol set
  actually changes.
- **Bidirectional freeze check**: `scripts/check_tier_gates.sh --t2-frozen-check` fails
  on both newly-exported and no-longer-exported symbols relative to
  `cmake/abi_t2/<module>_frozen_symbols.txt`, so the frozen set cannot silently grow or
  shrink without a deliberate `--update-t2-baseline` regeneration.
- **Contrib tier policy**: `contrib/` packages follow the tier rules defined in
  `CONTRIBUTING.md` ("Contrib Package Lifecycle"): Active tier evolves in lockstep with
  Web Core and must pass the shared-ABI compatibility gate; Maintenance tier accepts bug
  fixes and SPI-compatibility patches only (new features require a tier-upgrade review);
  Experimental tier is opt-in and excluded from the ABI baseline; the previously
  Deprecated `contrib/python` package has been removed — top-level `python/` ctypes
  bindings are the supported path.

## Honest implementation & fail-closed

- **No stubs or fake drivers**: every public entrypoint must do real work (e.g.
  `session_store` = real TTL hash table) or explicitly report capability absence.
- **Fail closed when a runtime is missing**: optional native integrations (WASM/WAMR,
  HTTP/3 via `CSILK_HAS_NGTCP2`/`nghttp3`, optional MySQL/PG/Redis/Mongo drivers) set
  `errno = ENOTSUP` (or the OS socket errno) and return `-1` / `nullptr`.
- **No duplicated subsystems**: shared WAL/scan/group-commit →
  `src/modules/mq/mq_wal_async.{h,c}` (used by MQ and extracted `csilk-ai` Raft/Workflow); unified extension registry →
  `src/internal/ext_registry.{h,c}` (backing `obs_registry`, `service_locator`,
  `tool_registry`); fixed+sliding rate limiters → `ratelimit.c`; one umbrella header
  `include/csilk/csilk.h` (+ root shim `include/csilk/csilk.h`); WAF rules →
  `src/modules/middleware/waf.c`.

## Per-server isolation, security & hot path

- **Per-server isolation over global singletons**: bind mutable runtime state (sessions,
  WS rooms, OTLP tracer, H3/MQ/MCP state) to `csilk_server_t` or explicit handles so
  multiple servers in one process stay isolated and reentrant.
- **No bloated static `.bss` tables**: large hash/override tables (`ip_table`/`key_table`
  in `ratelimit.c`, `s_test_overrides`/`s_secret_cache` in `secret.c`) must be lazily
  heap-allocated on first use via `csilk_once` and cleaned up on exit (`atexit`), not
  statically reserved in `.bss`.
- **Input, path & SSRF validation**: reject `..` path traversal, NUL/control characters,
  and non-HTTP(S) URI schemes across static file serving, `.so` plugin loading
  (`loader.c`), and outbound HTTP drivers (`ssrf.c`).
- **Hot-path allocation discipline**: keep request parsing, header indexing, routing, and
  response serialization on `c->arena` + zero-copy `csilk_str_view_t`; avoid per-request
  heap `malloc`/`free` churn on the hot path.
- **Toolchain & static-analysis compliance**: new code must build cleanly under both
  GCC 13+ and Clang 19+ and pass `tidy` (`.clang-tidy` enforces
  `WarningsAsErrors: '*'`). Prefer `enum` constants over C23 `constexpr` when
  cross-compiler header compatibility requires it.

## CMake, packaging & workspace hygiene

- **Guard optional CTest properties**: always wrap `set_tests_properties(<name> ...)`
  for optional tests inside `if(TEST <name>)` in `CMakeLists.txt`.
- **Drift-free test registration**: prefer single-list `foreach` loops for uniform test
  directories in `cmake/tests.cmake`; when using `ZIP_LISTS` for mixed directories,
  maintain exact 1-to-1 list parity.
- **Package contract synchronization**: any added/removed module must stay synchronized
  across `cmake/targets.cmake`, `cmake/install.cmake` (`CSILK_INSTALL_TARGETS`, `.pc`
  variables), `cmake/csilk-config.cmake.in` (`csilk::<mod>`, `csilk::<mod>_shared`,
  `csilk::shared`), and `tests/cmake/test_package.cmake`.
- **Workspace hygiene**: never leave temporary test outputs (`*.db`, `*.yaml`, `*.wal`)
  or redundant `build_*` trees tracked or littered across the repository root.

## Non-obvious files & gates

| Path | Why it matters |
|---|---|
| `cmake/options.cmake` | Version SSOT (`CSILK_VERSION_*`) + build options |
| `cmake/modules.manifest` | Module-set SSOT (parsed by `cmake/manifest.cmake`) |
| `cmake/libcsilk.map` | Export whitelist — only `csilk_*` may be exported |
| `cmake/abi_baseline_symbols.txt` | Frozen SOVERSION 5 export baseline (595 symbols; 592 at v2.0.0 + 3 additive TLS APIs in v2.0.2) |
| `cmake/abi_t2/<module>_frozen_symbols.txt` | Per-module T2 frozen export baseline (enforced by `check_tier_gates.sh --t2-frozen-check`) |
| `cmake/abi_variant_symbols.txt` | Environment-conditional exports exempt from every bidirectional baseline check: build-variant hooks (e.g. `TEST_OOM`) and conditionally-compiled driver symbols (e.g. the PostgreSQL driver exports present only when libpq is available) |
| `cmake/.lsan-suppressions`, `cmake/.tsan-suppressions` | Sanitizer suppressions used by CI |
| `docs/legacy_paths.map` | Legacy→current path overrides for the docs-path gate |

CI gates and their exact invocations are catalogued under
[Pre-commit gates](../../CONTRIBUTING.md#pre-commit-gates).

## Runtime & tooling preferences

- **CMake** ≥ 3.24 recommended (3.11+ fallback works); no other build backend.
  **ccache** auto-detected as compiler launcher.
- **Compiler**: Clang 19+ default; GCC 13+ for coverage. Apple Clang and MSVC are
  rejected.
- **Shared libs**: `.so` on Linux (SOVERSION 5), `.dylib` on macOS; always built
  alongside `.a` when `CSILK_BUILD_SHARED=ON`.
- **pkg-config**: `pkg-config --cflags --libs csilk` works after install (reflecting
  enabled modules).

## Testing & QA

### Test categories

| Category | Filter | Timeout | Notes |
|---|---|---|---|
| Unit (core, app, middleware, protocols, security, drivers, reflection, messaging) | `-E test_integration` | 10s–60s | Crypto/bcrypt/UUID property tests use `/dev/urandom` salts — assert-hash tests are `#ifdef TEST_OOM`-guarded |
| Integration | `-R test_integration` | 30s | Live HTTP fixture; also SSE, session, middleware-chain, OpenAPI, admin |
| Stress | `test_*_stress` | 30s–60s | Multi-worker, RCU reader storm, hot-reload ramp |
| Package smoke | `-R test_cmake_package_target_split` | 180s | Installs to a temp prefix and compiles an external `find_package(csilk)` consumer |
| Fuzz | `fuzz_*` | Manual (CI 30–120s) | 7 Core harnesses + 4 T2 harnesses (`fuzz_sql_rewrite`, `fuzz_waf`, `fuzz_jwt`, `fuzz_session`); `contrib/` fuzzers live with their packages |

### Coverage

Built with `-DCSILK_BUILD_STABLE=ON -DUSE_COVERAGE=ON -DENABLE_OOM_TEST=OFF` under gcc
(ASAN/TSAN incompatible). `gcovr` enforces `--fail-under-line 74`;
`scripts/check_tier_gates.sh` adds per-tier gates. Excludes `flamegraph.c`,
`redis_storage.c`, `workflow_debug.c`. The full CI job matrix lives in
[`.github/workflows/ci.yml`](../../.github/workflows/ci.yml).

## SOVERSION 5 & next-major convergence plan

Detailed execution design (per-candidate API shapes, budget targets, gate-safe
ordering, exit checklist): [sv5-consolidation.md](sv5-consolidation.md).

**C1–C7 shipped in `v2.0.0` (SOVERSION 5); post-2.0.1 executed C8 convergence removed `src/runtime/uring/` (0 ABI impact; converged on `libuv`) and extracted the 5 Maintenance `contrib/` packages (`ai`, `vector`, `raft`, `workflow`, `mcp`) into [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai).** Only the remaining **C8** evaluation (T2 `db`/`mq` extraction) stays deferred ahead of the next major SOVERSION bump; nothing under C8 may break the frozen SOVERSION 5 ABI while `SOVERSION` is 5.

### Executed in `v2.0.0` / SOVERSION 5 (C1–C7 summary)

| Symbol | Replacement | Status |
|---|---|---|
| `csilk_respond_jsonrpc_result` / `csilk_respond_jsonrpc_error` (in `libcsilk-http`) | `csilk_mcp_jsonrpc_*` helpers (`csilk-ai`), or `csilk_json_*` + `csilk_respond_ok` | `@deprecated` marker in `include/csilk/core/ctx/response.h`; zero in-tree callers in `src/` |
| Root shim (top-level one-line `csilk.h` forwarder, removed at sv5 C1) | include the umbrella `include/csilk/csilk.h` directly | shim removed; all in-tree callers use the umbrella |
| `csilk_totp_*` (6 exports, `(removed)`, 306 LOC) | move out of T1 Web Core to T2/contrib or drop | `@deprecated` marker in `(removed)`; zero non-test callers |
| `csilk_secret_*` + `csilk_env_get` (9 exports, `(removed)`, 545 LOC) | `getenv()` or external config provider | `@deprecated` marker in `(removed)`; zero non-test callers after `mcp` decoupling |
| `csilk_bcrypt_*` (2 exports, `src/base/crypto/bcrypt.c`, 441 LOC) | move to T2 `middleware` or `contrib/` | `@deprecated` marker in `(removed)`; zero business callers (only `crypto.c`/`ctx_crypto.c` dispatch wrappers) |
| `csilk_cipher_driver_t` + `csilk_crypto_driver_t` VFTs & 4 setters (`csilk_{server,ctx}_set_{cipher,crypto}_driver`) | direct OpenSSL path (C4 Option B) | `@deprecated` markers in `drivers/cipher.h`, `crypto/crypto.h`, `server.h`, `context.h`; zero external driver consumers |
| `reflection` (11 exports: `csilk_reflect_*`, `csilk_json_{marshal,unmarshal}*`, `csilk_struct_free_reflect`, `csilk_{bind,json}_reflect`, 1,014 LOC) | move out of T1 Web Core into T2 alongside `openapi` | `@deprecated` markers in `reflection/reflect.h`, `context.h`, `response.h`; `logger.c` decoupled in SOVERSION 4 |

### Audited — no action (evidence recorded so the next cycle doesn't re-litigate)

- **JSON accessor family (64 decls in `core/json/json.h`, 83 of 158 base exports):**
  census shows no true synonym pairs — constructors (`csilk_json_int/bool/number/string_new`),
  direct reads (`*_value`), coercion with default (`as_*`), by-key reads (`get_*` / `get_*_v`),
  and `add_*` mutators each have distinct semantics. `bounded_json` (stack-buffer
  serializer) is complementary, not duplicative. Keep the family; **freeze its budget
  at 64 declarations** and route any new accessor through the four canonical families.
- **`csilk_sha1_*` (3 exports):** already documented as weak/legacy in
  `include/csilk/core/primitives/hash.h`; retained for RFC 6455 WebSocket key and
  TOTP-SHA1. Do not mark `@deprecated` — note it in the SOVERSION 5 changelog only.
- **`CSILK_BUILD_FULL`:** removed at SOVERSION 4 convergence; use
  `CSILK_BUILD_STABLE=ON` directly. No compatibility shim remains.

### Major-only consolidation candidates (design before removing)

| Candidate | Evidence | Target |
|---|---|---|
| Unify `session` family in `libcsilk-middleware` | ~22 of 44 exports are session/store-related (`session_store_new`, `session_*`, `session_set_*`, `session_get_*`) | one `csilk_session_t` handle + middleware entry → budget 44 → ~30 |
| Unify ctx accessor prefixes in `libcsilk-http` | ~63 accessor exports mixing `ctx_get/set_*`, `get_*`, `set_*`, `server_*` | single `csilk_ctx_*` prefix (server-lifecycle accessors stay `server_*`) → 181 → ~120 |
| Pick one crypto surface | both `csilk_cipher_driver_t` and `csilk_crypto_driver_t` VFTs (4 setter exports; `cipher_dispatch.c` 613 LOC) have **zero** external driver consumers; `csilk_rsa_*`/`csilk_symmetric_*` (7 exports) have zero in-tree business callers; `jwt.c` is the sole internal consumer | recommend **Option B**: drop both unused VFTs + 4 setters (−4 exports) and consolidate on direct OpenSSL |
| Split T1 middleware boundaries (`src/app/middleware/`) | `jwt.c` (860 LOC, 13 exports) and `metrics.c` (633 LOC, 6 exports) sit in T1 `app` rather than T2 `middleware` / `observability`; `metrics.c` is already decoupled via `obs_registry` | move `jwt.c` → T2 `middleware` and `metrics.c` → T2 `observability` (T1 −19 exports, −1,493 LOC) |
| Extract heavy T2 modules (`db`, `mq`) | `db` (5,708 LOC, 64 budget / 69 frozen) and `mq` (2,120 LOC, 15 budget / 20 frozen; decoupled via `CSILK_CAP_MQ_RUNTIME_OPS`, primary callers in extracted `workflow`) | merge `db` + `contrib/db-drivers` → `contrib/db`; extract `mq` → `contrib/mq`; main repo T2 keeps `middleware`, `observability`, `openapi` |
| Drop `uring` dual-backend (`src/runtime/uring/`) | 11 files (3.8k LOC), 0 exports; measured 2026-12-06: default `libuv` beats native `CSILK_USE_URING=ON` across 1/2/4/8-worker E2E and `wrk -c128` (4w: 73.0k vs 46.7k RPS, P99 8.68 ms vs 11.98 ms; 8w: 58.2k vs 56.7k RPS, P99 11.67 ms vs 14.74 ms) | **Completed** — removed `src/runtime/uring/` and converged on single-backend `libuv` (`UV_USE_IO_URING=1` on Linux) |
| Split `contrib/` Maintenance packages out of repo | `workflow` (16.1k), `ai` (8.0k), `raft` (7.8k), `vector` (5.1k), `mcp` (5.0k) = ~42.0k LOC (~42k vs ~37.9k T1 core) | **Completed** — moved 5 Maintenance packages to [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai); kept Active Web extensions (`http3`, `grpc`, `permission`, `db-drivers`) |
| `csilk_json_s`-style struct-tag typedef exposure | `include/csilk/core/json/json.h` exports the opaque tag | keep — required for opaque-pointer users |

### New-API rule (ratchet input)

Every new public `csilk_*` export added after this document must carry either a
`@deprecated SOVERSION N` path or a one-line convergence note in its doxygen block,
so the next removal cycle has a pre-built input list. Enforce in review; `tidy`
and the ABI gate cannot detect its absence mechanically.
