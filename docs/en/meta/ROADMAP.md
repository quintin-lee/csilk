# csilk Roadmap (v1.3.0 → next LTS)

> **Current version**: `1.3.0` | **SOVERSION**: `3` | **Status**: post-v1.3.0 architecture convergence complete; next LTS in planning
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
| Default build | `CSILK_BUILD_FULL=OFF` — Web Core only, zero `sqlite3` / `libcurl` linkage |
| Full build | 10 of 12 modules; `HTTP3` and `WASM` stay `optin` (external runtimes) |
| Tests | Core-Only 161/161, Full 264/264 (`ctest`, 100% pass) |
| ABI | SOVERSION 3, 880 stable exported symbols + 1 `TEST_OOM` variant hook |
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

### v1.3.0 post-release convergence (Unreleased)

13 commits after the `v1.3.0` tag completed the structural convergence:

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

### Phase 1 — Define a tiered module contract (core decision)

- [ ] Split the 12 modules into three declared tiers: **T1 Core** (always built, ABI-locked), **T2 Supported** (in Full, real tests required), **T3 External-runtime** (HTTP/3, WASM — opt-in, excluded from the default Full build and ABI promise).
- [ ] Resolve the `CSILK_BUILD_FULL` semantic mismatch: either make it truly enable all 12 modules (with CI coverage for ngtcp2/WAMR), or rename it and add an explicit experimental variant.
- [ ] Record the tier for each module in `cmake/modules.manifest` and enforce it in `check_module_manifest.sh`.

### Phase 2 — Soft consolidation (no public API removal)

- [ ] Collapse the five WAL implementations into a single `csilk_wal` primitive used by MQ / Raft / Workflow policy layers.
- [ ] Unify `obs_registry`, `service_locator` and `tool_registry` into one name→vtable extension registry.
- [ ] Deduplicate overlapping middleware (`csrf` / `security_headers` / `waf`, `metrics` / `request_id` / `otlp_trace`, `auth` / `jwt`).
- [ ] Set a minimum test-count and coverage gate per tier (the current global `--fail-under-line 72/74` hides grpc/perm/csv/reflection thin spots).

### Phase 3 — Hard consolidation (next major, SOVERSION 4)

- [ ] Move low-value-density domains out of the main repository into plugin repos that attach through `obs_registry`: Workflow/ReAct, Raft consensus, HNSW/vector.
- [ ] Graduate or retire T3 and thin modules (HTTP/3, WASM, gRPC transcoding, CSV, permission): either real CI + real tests, or remove public headers and install targets.
- [ ] Target: public API from ~970 declarations down to ~400–500; Full build from 12 modules down to 5–6.

> **ABI window**: the SOVERSION 3 baseline is not yet shipped with a release. Any
> public-symbol removal is cheapest now; after SOVERSION 3 ships, hard
> consolidation requires SOVERSION 4.

### Phase 4 — Long-term guardrails

- [ ] Keep all `AGENTS.md` module-boundary rules scripted (`check_sync_primitives.sh`, `check_abi_compatibility.sh`, `check_module_manifest.sh`, `check_docs_paths.py`, `check_version_sync.sh`).
- [ ] Freeze the exported symbol count: only additions with a committed baseline update.
- [ ] Definition of done: zero sqlite/curl in Core `ldd`, Core/Full/experimental CI green, zero doc path or version drift, public symbols only ever decrease.

---

## 4. Out of Scope

- **Windows**: requires IOCP (instead of io_uring), NDIS/WFP (instead of AF_XDP) and a pthread barrier shim. Not planned.
- **musl/Alpine**: untested.
- **Apple Clang / MSVC**: unsupported (missing C23 `constexpr` and POSIX APIs).

---

## 5. Related Documents

- [ABI Report](ABI_REPORT.md) — opaque handle / 3-layer ABI architecture.
- `docs/zh-CN/architecture/csilk-codebase-deep-dive-report.md` — module deep dive.
- `SECURITY_ANALYSIS.md` — vulnerability audit snapshot.
- `README.md` — public feature and package inventory.
