# csilk Roadmap (v1.5.0 → v2.0)

> **Current version**: `1.5.0` | **SOVERSION**: `3` | **Status**: SOVERSION 3 pre-extraction convergence & guardrails released in v1.5.0; v2.0 (SOVERSION 4) planned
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
| Build layout | 4 layered Web Core libraries (`base`, `runtime`, `http`, `app`) + 12 optional domain modules |
| Module single source of truth | `cmake/modules.manifest` (parsed by `cmake/manifest.cmake`) |
| Default build | `CSILK_BUILD_STABLE=OFF` — T1 Web Core only, zero `sqlite3` / `libcurl` linkage |
| Stable / Experimental | `CSILK_BUILD_STABLE=ON` enables 10 T2 `supported` modules; `CSILK_BUILD_EXPERIMENTAL=ON` enables T3 `HTTP3` + `WASM` (`CSILK_BUILD_FULL` retained as deprecated alias) |
| Tests | Core-Only 160+, Stable 265+ (`ctest`, 100% pass; enforced per tier via `scripts/check_tier_gates.sh`) |
| ABI | SOVERSION 3, 845 stable exported symbols + 1 `TEST_OOM` variant hook (46 undeclared internals privatized, +11 public plugin SPI symbols added; see [Public Symbol Review](ABI_SYMBOL_REVIEW.md)) |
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

### v1.4.0 architectural convergence (released)

The `v1.4.0` release consolidates 26 commits after the `v1.3.0` tag, covering the structural convergence and subsequent hardening:

- Optional modules consolidated under `src/modules/`; public headers, tests and docs aligned.
- Workflow decoupled from `csilk_app` via `obs_registry`; `csilk.h` conditional module includes; legacy forwarding headers and compatibility target aliases removed.
- Per-server extension slots unified (`_csilk_server_set_ext` / `ensure_ext` / `register_teardown`).
- `curl_common.h`, `wal_common.*`, pointer registries unified; dead helpers dropped.
- `SOVERSION` bumped 2 → 3; CSV split into a standalone optional module.
- Real `inotify`-backed io_uring `fs_event`; TSan ABA fix in the logger free pool.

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
- [x] Resolve the `CSILK_BUILD_FULL` semantic mismatch: renamed to `CSILK_BUILD_STABLE` (with deprecated compat alias) + added `CSILK_BUILD_EXPERIMENTAL`, expanding CI to 3 variants (`core-minimal`, `stable`, `experimental`).
- [x] Record the tier for each module in `cmake/modules.manifest` and enforce it in `check_module_manifest.sh`.
- [x] Extend the manifest with four policy-threshold columns — `ext_runtime`, `api_budget`, `coupling_max`, `test_ratio_floor` — and enforce them in `check_tier_gates.sh` (actual vs. budget, with drift detection). This turns module governance from manual review into quantified gates and confirms the AI/observability include cycle is closed (`ai` and `observability` both measure 0 coupling).

### Phase 2 — Soft consolidation (no public API removal)

- [x] Collapse the WAL implementations into a single `_csilk_wal` primitive (`src/modules/common/wal.{h,c}`) used by MQ / Raft / Workflow policy layers.
- [x] Unify `obs_registry`, `service_locator` and `tool_registry` onto one name→vtable extension registry (`src/base/ext_registry.c`).
- [x] Audit "overlapping" middleware groups and consolidate only genuine duplication. The three listed groups are complementary, not duplicates: `csrf` / `security_headers` / `waf` cover token validation / response headers / request rules; `metrics` / `request_id` / `otlp_trace` cover counters / UUID log correlation / W3C tracing; `auth` / `jwt` are a generic Bearer hook and a structured verifier respectively (`src/app/middleware/auth.c:22-26`). Removing their public APIs would delete distinct functionality rather than duplication. Real shared code was unified instead: `csrf.c` and `otlp_trace.c` now use `csilk_crypto_fill_random()` instead of duplicating the entropy-source chain (and the weak `rand()` ID fallback was removed).
- [x] Set a minimum test-count and coverage gate per tier via `scripts/check_tier_gates.sh` and align global coverage gate to `74%` across `cmake/tooling.cmake` and `.github/workflows/coverage.yml`.

### Phase 3 — Hard consolidation (next major, SOVERSION 4)

- [x] Pre-extraction decoupling & deprecation prep (SOVERSION 3 compatible):
  - Added public opaque Plugin SPI (`include/csilk/core/plugin_spi.h`, `csilk_ctx_ref`/`unref`, `csilk_dispatch_try`) so candidate extraction modules (`ai`, `mcp`, `vector`, `workflow`, `wasm`, `mq/raft`) have **0** `src/internal/` header includes, enforced by `scripts/check_tier_gates.sh` (`csv`/`grpc`/`permission` also at 0; residual `db`/`mq`/`observability` host-SPI bridges locked by an allowlist).
  - Verified out-of-tree standalone builds and smoke runs against a Core-Only install prefix for `vector`, `ai`, `raft`, `workflow`, and `mcp` in `tests/cmake/test_package.cmake`.
  - Tightened `cmake/modules.manifest` policy thresholds to measured levels and added `CSILK_DEPRECATED` / Python `DeprecationWarning` notices for modules scheduled for SOVERSION 4 extraction/retirement.
- [ ] Move low-value-density domains out of the main repository into plugin repos that attach through `plugin_spi.h` / `ext_registry`: AI/Workflow/MCP/Vector, Raft consensus.
- [ ] Graduate or retire T3 and thin modules (HTTP/3, WASM, gRPC transcoding, CSV, permission): either real CI + real tests, or remove public headers and install targets.
- [ ] Target: public API from ~970 declarations down to ~400–500; Full build from 12 modules down to 5–6.

> **ABI window**: the SOVERSION 3 baseline is not yet shipped with a release. Any
> public-symbol removal is cheapest now; after SOVERSION 3 ships, hard
> consolidation requires SOVERSION 4.

### Phase 4 — Long-term guardrails

- [x] Keep all `AGENTS.md` module-boundary rules scripted (`check_sync_primitives.sh`, `check_abi_compatibility.sh`, `check_module_manifest.sh`, `check_tier_gates.sh`, `check_docs_paths.py`, `check_version_sync.sh` — including T2 `internal/` allowlist, `wasm` zero-`internal/`, `llhttp`/`nghttp2` lower-layer boundary, and T1/T2 single-file LOC ceilings 960 / 1100).
- [x] Freeze the exported symbol count (`<= 845` enforced in `check_tier_gates.sh` + bidirectional baseline check in `check_abi_compatibility.sh`): only additions with a committed baseline update.
- [ ] Definition of done: zero sqlite/curl in Core `ldd`, Core/Full/experimental CI green, zero doc path or version drift, public symbols only ever decrease.

---

## 4. Out of Scope

- **Windows**: requires IOCP (instead of io_uring), NDIS/WFP (instead of AF_XDP) and a pthread barrier shim. Not planned.
- **musl/Alpine**: untested.
- **Apple Clang / MSVC**: unsupported (missing C23 `constexpr` and POSIX APIs).

---

## 5. Related Documents

- [ABI Report](ABI_REPORT.md) — opaque handle / 3-layer ABI architecture.
- [SOVERSION 3 Public Symbol Review](ABI_SYMBOL_REVIEW.md) — extraction inventory & leak cleanup.
- `docs/zh-CN/architecture/csilk-codebase-deep-dive-report.md` — module deep dive.
- `SECURITY_ANALYSIS.md` — vulnerability audit snapshot.
- `README.md` — public feature and package inventory.
