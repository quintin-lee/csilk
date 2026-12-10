# csilk Roadmap (v2.0.x / SOVERSION 5)

> **Current version**: `2.0.3` | **SOVERSION**: `5` | **Status**: Core + 5 in-repo optional modules (`db`/`mq`/`observability`/`middleware`/`openapi`); domain extensions extracted to `contrib/` standalone packages
>
> [English](ROADMAP.md) | [中文](../../zh-CN/meta/ROADMAP.md)

This is the single canonical roadmap. The historical `ROADMAP-v1.2.md` has been
merged into this document. Version numbers and the module inventory are verified
by `scripts/check_version_sync.sh` and `scripts/check_module_manifest.sh`.

---

## 1. Current State

| Item | Value |
|---|---|
| Language / standard | C23 (GCC 13+ / Clang 19+) |
| Build layout | 4 layered Web Core libraries (`base`, `runtime`, `http`, `app`) + 5 in-repo optional modules (+ standalone packages under `contrib/`) |
| Module single source of truth | `cmake/modules.manifest` (parsed by `cmake/manifest.cmake`) |
| Default build | `CSILK_BUILD_STABLE=OFF` — T1 Web Core only, zero `sqlite3` / `libcurl` linkage |
| Stable tier | `CSILK_BUILD_STABLE=ON` enables all 5 T2 `supported` modules (`db`, `mq`, `observability`, `middleware`, `openapi`) |
| Platforms | Linux (glibc & Alpine musl CI), macOS (single-worker), Windows (`MSYS2 UCRT64` & `clang-cl` + `vcpkg`, single-worker libuv IOCP) |
| Tests | Core-Only + Stable + in-repo `contrib/` 5-package (`http3`/`grpc`/`permission`/`db-drivers`/`wasm`) CI matrix (`ctest`, 100% pass; enforced per tier via `scripts/check_tier_gates.sh`; 5 Maintenance packages extracted to `csilk-dev/csilk-ai`) |
| ABI | SOVERSION 5, 595 stable exported symbols (`592` at `v2.0.0` + 3 additive TLS operational APIs in `v2.0.2`) + `cmake/abi_variant_symbols.txt` variant hooks (see [Public Symbol Review](ABI_SYMBOL_REVIEW.md)) |
| Implementation policy | fail-closed (`ENOTSUP`) on missing runtimes; no simulated stubs |

---

## 2. Completed Milestones

| Version | Delivered |
|---|---|
| v0.7.0 | Modular CMake Target DAG, native Anthropic driver, full-stack MCP server, Raft WAL replication, native prepared statements, DB container CI matrix |
| v0.8.0 | Native `io_uring` stability, Raft WAL/snapshot persistence, HNSW skip-graph retrieval, OTLP end-to-end tracing, C/Python ABI layout gate |
| v0.9.0 | ABI opaque-ization (Phase C & D), `libcsilk.map` export whitelist, WASM sandbox, coverage sprint |
| v1.0.0 LTS | SOVERSION 1 lockdown + automated ABI gate, Python `asyncio`-first bindings + PyPI OIDC, Conan/Homebrew/vcpkg distribution, comparative benchmark whitepaper |
| v1.1.x | Real HTTP/3 QUIC transport, JWT constant-time compare, secret cache, sliding limiter saturation fix, Redis/Session hardening |
| v1.2.0 | HTTP/3 data plane, pluggable session store, gRPC codec + gateway, WAMR real runtime, AF_XDP kernel bypass, production hardening, "strategic feature convergence" milestone |
| **v1.3.0** | **Top-down feature convergence + bottom-up architecture hardening**: 4-layer Web Core, `obs_registry` runtime decoupling, deduplicated subsystems, removal of simulated stubs and hollow plugin wrappers, real WASM/HTTP3 runtimes, security hardening |
| **v1.4.0** | **Architecture convergence release**: SOVERSION 3 ABI freeze (834 stable symbols), module manifest tiers, per-tier coverage gates, hardened T2 DB tests, and fixes for MCP SSE stack-UAF, HTTP/3 OpenSSL compatibility and MySQL 8.0 transactions |
| **v1.5.0** | **SOVERSION 3 final convergence & guardrail release**: public Plugin SPI (`plugin_spi.h`, +11 symbols → 845), zero `src/internal/` in extraction candidates + `wasm`, out-of-tree package smoke tests (`vector`/`ai`/`raft`/`workflow`/`mcp`), v2.0 deprecation notices, T1/T2 file splits, automated `<= 845` ABI/LOC gates, and macOS `@rpath` / `csilk::shared` packaging fixes |
| **v1.6.0** | **Web Core convergence & module governance closeout**: `contrib/csv` retirement + `contrib/` metadata gate, T2 per-module API freeze (`cmake/abi_t2/` + `--t2-frozen-check`), `csilk_middleware` / `csilk_openapi` extraction (T1 core symbols 505 → 457), DB driver convergence to `contrib/db-drivers`, `WAL async` promoted to public SPI, `mq` test ratio ratcheted 0.47 → **0.50** |
| **v2.0.0** | **SOVERSION 5 API consolidation (C1–C7) & Windows portability**: removed `totp`/`secret`/JSON-RPC deprecated APIs, consolidated `csilk_session_*` and unified 50 `csilk_ctx_get/set_*` accessors, moved `reflection`→`openapi`, `metrics`→`observability`, `jwt`→`middleware` (ABI 611 → **592**), added full Windows single-worker CI (`MSYS2 UCRT64` + `clang-cl`), `verify_variants.sh`, cgroup v2 test isolation, and migrated `ai` providers onto `csilk-dev/cmod` (later extracted into `csilk-dev/csilk-ai`) |
| **v2.0.1** | **SOVERSION 5 alignment & hardening**: bumped shared-library `SOVERSION` to `5` and tightened ABI ceilings (`595` / `450`), migrated `contrib/ai` onto `cmod`, hardened session double-free and JWT signature cleansing, fixed `contrib/http3` path stack-use-after-return |
| **v2.0.2** | **Web Core focus, zero-downtime TLS & 1M+ QPS scaling**: removed custom `io_uring` backend and converged on `libuv`, extracted 5 Maintenance `contrib/` packages to `csilk-dev/csilk-ai`, added zero-downtime TLS reload / SNI routing / mTLS peer CN (+3 exports → **595**), Alpine musl CI & `Dockerfile`, 4 high-risk libFuzzer harnesses, and multi-worker / HTTP/1.1 / HTTP/2 hot-path optimizations (1.30M QPS HTTP/1.1 and 1.76M QPS TLS HTTP/2 at 8 workers) |

### v1.4.0 architectural convergence (released)

The `v1.4.0` release consolidates 26 commits after the `v1.3.0` tag, covering the structural convergence and subsequent hardening:

- Optional modules consolidated under `src/modules/`; public headers, tests and docs aligned.
- Workflow decoupled from `csilk_app` via `obs_registry`; `csilk.h` conditional module includes; legacy forwarding headers and compatibility target aliases removed.
- Per-server extension slots unified (`_csilk_server_set_ext` / `ensure_ext` / `register_teardown`).
- `curl_common.h`, `wal_common.*`, pointer registries unified; dead helpers dropped.
- `SOVERSION` bumped 2 → 3; CSV split into a standalone optional module.
- Real `inotify`-backed io_uring `fs_event`; TSan ABA fix in the logger free pool.

See `CHANGELOG.md` for the commit-by-commit record.

### v1.6.0 Web Core convergence & module governance (released)

`v1.6.0` closes out the SOVERSION 4 governance cycle with module extraction, API freeze, and quantified guardrails:

- **T2 module extraction**: `csilk_middleware` (session / ratelimit / waf / csrf / auth / circuit_breaker) and `csilk_openapi` (spec + Swagger UI) split out of Web Core; T1 core exported symbols 505 → 457.
- **T2 module API freeze**: each T2 module's `csilk_*` export set is frozen in `cmake/abi_t2/`, enforced bidirectionally by `check_tier_gates.sh --t2-frozen-check` (additions/removals require review).
- **DB driver convergence**: SQLite3 + PostgreSQL stay in `csilk_db`; MySQL / Redis / MongoDB drivers extracted to `contrib/db-drivers/`; opaque prepared-statement SPI helpers (`csilk_stmt_alloc` / `csilk_stmt_get_handle` / `csilk_stmt_free`) exposed.
- **WAL async group-commit SPI**: the `mq_wal_async` writer thread and FNV-1a checksum helpers promoted to the public `CSILK_CAP_WAL_ASYNC_OPS` capability (`include/csilk/messaging/wal.h`), reusable by consensus / workflow layers.
- **Contrib lifecycle**: `csilk-contrib-meta` (`Owner` / `Tier` / `Review-By`) made a mandatory `check_tier_gates.sh` gate; T2 `test_ratio_floor` ratchet moves up only.
- **Test-density closeout**: the `mq` module `test/src` LOC ratio raised from 0.47 to **0.50** (new `test_mq_async` covering FNV-1a edge cases, WAL async batch write, truncated-frame recovery, handler-chain ordering, zero-length publish, and stats monotonicity).

See `CHANGELOG.md` for the commit-by-commit record.

---

## 3. Next LTS: Feature Convergence Plan

The structural convergence is done. What remains is **scope convergence**: the
optional surface (Workflow 8k LOC, DB 7.4k, MQ/Raft 6k) is several times larger
than the HTTP/1.1 core (2.9k), and several modules have very thin test coverage.

### Phase 0 — Close out the current convergence ✅ Done

- [x] Fill `CHANGELOG.md` / `CHANGELOG.zh-CN.md` for `1.3.0` and `Unreleased`.
- [x] Regenerate `cmake/abi_baseline_symbols.txt` (877 → 880); make `check_abi_compatibility.sh` bidirectional with `--update-baseline`; track build-variant-only exports in `cmake/abi_variant_symbols.txt`.
- [x] Introduce `cmake/modules.manifest` as the single source of truth; derive `install.cmake` enumerations from it; add `scripts/check_module_manifest.sh` + CI/tooling gates.
- [x] Refresh document versions and paths; add `scripts/check_docs_paths.py` (with `docs/legacy_paths.map`) to CI.
- [x] Remove residual duplicate `set()` calls and stale references.

### Phase 1 — Define a tiered module contract (core decision) ✅ Done

- [x] Split the modules into three declared tiers: **T1 Core** (`core`, always built, ABI-locked), **T2 Supported** (`supported`, in Stable, real tests required), **T3 Experimental** (`experimental`, HTTP/3 & WASM — opt-in, excluded from Stable and ABI promise).
- [x] Resolve the `CSILK_BUILD_FULL` semantic mismatch: renamed to `CSILK_BUILD_STABLE`; deprecated alias removed (SOVERSION 4 convergence). CI runs `core-minimal` + `stable` variants.
- [x] Record the tier for each module in `cmake/modules.manifest` and enforce it in `check_module_manifest.sh`.
- [x] Extend the manifest with four policy-threshold columns — `ext_runtime`, `api_budget`, `coupling_max`, `test_ratio_floor` — and enforce them in `check_tier_gates.sh` (actual vs. budget, with drift detection). This turns module governance from manual review into quantified gates and confirms the AI/observability include cycle is closed (`ai` and `observability` both measure 0 coupling).

### Phase 2 — Soft consolidation (no public API removal)

- [x] Fold the WAL helper directly into MQ (`src/modules/mq/mq_wal_async.{h,c}`) used by MQ / Raft / Workflow policy layers.
- [x] Unify `obs_registry`, `service_locator` and `tool_registry` onto one name→vtable extension registry (`src/base/ext_registry.c`).
- [x] Audit "overlapping" middleware groups and consolidate only genuine duplication. The three listed groups are complementary, not duplicates: `csrf` / `security_headers` / `waf` cover token validation / response headers / request rules; `metrics` / `request_id` / `otlp_trace` cover counters / UUID log correlation / W3C tracing; `auth` / `jwt` are a generic Bearer hook and a structured verifier respectively (`src/modules/middleware/auth.c:22-26`). Removing their public APIs would delete distinct functionality rather than duplication. Real shared code was unified instead: `csrf.c` and `otlp_trace.c` now use `csilk_crypto_fill_random()` instead of duplicating the entropy-source chain (and the weak `rand()` ID fallback was removed).
- [x] Set a minimum test-count and coverage gate per tier via `scripts/check_tier_gates.sh` and align global coverage gate to `74%` across `cmake/tooling.cmake` and `.github/workflows/coverage.yml`.

### Phase 3 — Hard consolidation (`SOVERSION 4`)

- [x] Pre-extraction decoupling & deprecation prep (`SOVERSION 3` compatible):
  - Added public opaque Plugin SPI (`include/csilk/core/plugin_spi.h`, `csilk_ctx_ref`/`unref`, `csilk_dispatch_try`, `csilk_json_replace_object`) so candidate extraction modules and T2 `supported` modules have **0** `src/internal/` header includes (`t2_allowed_internal = {}`).
- [x] Move `csv`, `vector`, `raft`, `grpc`, `permission`, `http3` (via zero-ABI `CSILK_CAP_H3_TRANSPORT_SPI` in `include/csilk/core/h3_spi.h`), `ai`, `workflow`, `mcp`, `wasm`, and legacy `python` wrappers out of the main build into standalone CMake packages under `contrib/`, reducing `libcsilk.so` `SOVERSION 4` baseline symbols (`845 → 613`, gate ceiling `<= 620`) and optional modules in `cmake/modules.manifest` (`12 → 3`).

### Phase 4 — Long-term guardrails

- [x] Keep all `AGENTS.md` module-boundary rules scripted (`check_sync_primitives.sh`, `check_abi_compatibility.sh`, `check_module_manifest.sh`, `check_tier_gates.sh`, `check_docs_paths.py`, `check_version_sync.sh`).
- [x] Enforce tightened `SOVERSION 4` baseline ceiling (`<= 620` symbols in `check_tier_gates.sh`, `613` frozen in `cmake/abi_baseline_symbols.txt`) and T1 Web Core ceiling (`<= 510` symbols, `505` current).
- [x] Classify in-repo `contrib/` packages into explicit lifecycle tiers (Active Web/Protocol: `http3`/`grpc`/`permission`; Maintenance AI/Agent/Consensus: `ai`/`workflow`/`mcp`/`vector`/`raft`; Experimental: `wasm`; Retired/Deprecated: `csv`/`python`), with `./contrib/build_all.sh --web-only` for Web-only extension verification.
- [x] Core `ldd` zero sqlite/curl (and Stable `ldd` zero curl), Core/Stable/Contrib CI checks, zero doc path or version drift.

---

## 4. Out of Scope

- **Windows multi-worker / Linux-only I/O**: Windows single-worker via libuv IOCP (`MSYS2 UCRT64` and `clang-cl` + `vcpkg`) is supported; multi-worker SO_REUSEPORT, `io_uring`, and `AF_XDP` on Windows are not planned.
- **Apple Clang / pure MSVC cl.exe**: unsupported (use Clang 19+ / `clang-cl` or GCC 13+ for C23 support).

---

## 5. Related Documents

- [ABI Report](ABI_REPORT.md) — opaque handle / 3-layer ABI architecture.
- [SOVERSION 4 Public Symbol Review](ABI_SYMBOL_REVIEW.md) — extraction inventory & baseline transition.
- `docs/zh-CN/architecture/csilk-codebase-deep-dive-report.md` — module deep dive.
- `SECURITY_ANALYSIS.md` — vulnerability audit snapshot.
- `README.md` — public feature and package inventory.
