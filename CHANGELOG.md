# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [2.0.3] - 2026-12-10

## [2.0.2] - 2026-12-09

### Added

- **Zero-downtime TLS reload, SNI routing & mTLS peer CN**: added 3 additive SOVERSION 5 public APIs — `csilk_server_reload_tls()`, `csilk_server_set_sni_cert()`, and `csilk_ctx_get_tls_peer_cn()` (`592` → `595` stable exports, backward-compatible under SOVERSION 5) — backed by `src/http/tls/tls_reload.c` and `tests/core/test_tls_hot_reload.c`.
- **Alpine Linux (musl) CI & Docker image**: added an Alpine musl CI job, root `Dockerfile` / `.dockerignore`, and portable PMU header guards in hardware profile tests.
- **8-worker HTTP/1.1 & TLS HTTP/2 end-to-end benchmarks**: upgraded `test_http1_e2e_bench` scaling runs and added `test_h2_e2e_bench` (TLS 1.3 + ALPN `h2`), updating `benchmarks/BENCHMARK_REPORT.md` (1.30M QPS HTTP/1.1 and 1.76M QPS HTTP/2 at 8 workers).
- **4 high-risk libFuzzer harnesses**: added `fuzz_multipart` (T1 Web Core) and `fuzz_waf`, `fuzz_jwt`, `fuzz_session` (T2 `CSILK_ENABLE_MIDDLEWARE`), along with seed corpora under `fuzz/corpus/fuzz_{multipart,waf,jwt,session}/`, enriched `fuzz/fuzz.dict` tokens, and CI `fuzz` job coverage.

### Changed

- **Multi-worker, HTTP/1.1 & HTTP/2 hot-path optimizations**: implemented physical-core-first worker pinning with uniform `SO_REUSEPORT` balancing (moving worker-0 affinity helpers into `server_worker.c`), cache-line-isolated 64-byte RCU reader slots and zero-hook fast-path, zero-malloc inline HTTP/1.1 response serialization (`<= 2048` B) with empty header-table skip, and batched multiplexed HTTP/2 + TLS writes without hot-path allocations.
- **Organization migration & cleanup**: migrated repository, pkg-config, vcpkg/Conan/Homebrew/`csilkskel`, and `cmod` URLs to the `csilk-dev` organization; removed remaining stale `io_uring` references and slimmed `pyproject.toml` runtime dependencies.

### Fixed

- **Windows TLS & MSVC `clang-cl` benchmark portability**: switched `test_tls_hot_reload` to portable temp directories and OpenSSL BIO I/O on Windows; ordered `<nghttp2/nghttp2.h>` after `platform.h` in benchmarks to fix MSVC `clang-cl` builds.

### Removed

- **Extracted 5 Maintenance `contrib/` packages into [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai)**: removed `contrib/{ai,vector,raft,workflow,mcp}`, `share/csilk/workflow_ui.html`, and `scripts/export_csilk_ai.sh` from the core repository after preserving full git history in `csilk-dev/csilk-ai` and switching the out-of-tree package smoke test to `contrib/permission`; `contrib/` now focuses on Active Web & Protocol extensions (`grpc`, `permission`, `http3`, `db-drivers`) and Experimental `wasm` with zero `libcsilk` SOVERSION 5 ABI impact.
- **Custom `io_uring` backend (`src/runtime/uring/`)**: removed `src/runtime/uring/` (11 files), `include/csilk/core/uring/uring_buf.h`, the `CSILK_USE_URING` CMake option (plus Conan `with_uring`), 8 uring-only tests, and `scripts/check_uring_equivalence.sh`, converging onto single-backend `libuv` with zero SOVERSION 5 ABI impact (`592` stable exports unchanged; `csilk_server_config_t.enable_uring_sqpoll` retained as a reserved no-op field). Linux users can continue using `UV_USE_IO_URING=1` via `libuv`.

## [2.0.1] - 2026-12-09

### Changed

- **SOVERSION 4 → 5 alignment & ABI ceiling tightening**: bumped shared-library `SOVERSION` from `"4"` to `"5"` in `cmake/targets.cmake` to reflect the breaking C1–C7 ABI changes introduced in `v2.0.0`; tightened `MAX_ABI_SYMBOLS` (`617` → `595`, 592 baseline exports) and `MAX_CORE_ABI_SYMBOLS` (`463` → `450`, 418 `nm` / 446 prefix-remainder); updated T2 frozen baseline headers and CI ABI gate labels.
- **`contrib/ai` migration to `cmod`**: migrated `contrib/ai` LLM providers (`openai`, `anthropic`, `ollama`) onto `quintin-lee/cmod` (`cmodel::cmodel_static`), removing duplicate `curl_common.h` and provider-specific boilerplate; bumped `contrib/` minimum `csilk` pins from `1.5.0` to `2.0.0`.
- **Documentation & security audit reconciliation**: synced `ROADMAP.md`, `README.md`, `README.zh-CN.md`, `python/README.md`, `AGENTS.md`, `CONTRIBUTING.md`, `docs/dev/{gates,sv5-consolidation}.md`, `docs/*/meta/ABI_*.md`, and `SECURITY_ANALYSIS.md` with `v2.0.1 / SOVERSION 5`.

### Fixed

- **Middleware & crypto hardening**: made `csilk_session_free()` idempotent with a double-free guard and repaired the session refcount / post-free log use-after-free; zeroized JWT signatures via `OPENSSL_cleanse()` and dropped the `internal.h` shim include.
- **`io_uring` lifecycle & MQ drain**: restored per-server `io_uring` loop allocation and synchronous queue drain on MQ publish under `CSILK_USE_URING=ON`.
- **Fuzzers, Windows & CI**: updated fuzz targets to match the renamed `csilk_ctx_*` API and Windows zeroize helpers; enabled `CSILK_ENABLE_OPENAPI=ON` in benchmark CI configure so example targets build cleanly.
- **`contrib/http3` path storage**: fixed stack-use-after-return in `_h3_make_path()` by initializing `ngtcp2_path_storage` via caller-supplied out-pointer so `ngtcp2_path.local/remote.addr` remain valid across `ngtcp2_conn_*` calls.

## [2.0.0] - 2026-12-08

> Theme: **Major API consolidation (C1–C7) & full Windows portability** — consolidates the Web Core and T2 public API surfaces, removes deprecated symbols, and extends full Core/Stable `ctest` + Python coverage to Windows (`MSYS2 UCRT64` and `clang-cl` + `vcpkg`).

### Breaking Changes — API consolidation (C1–C7)

- **C1 (Deprecated removals)**: removed `csilk_respond_jsonrpc_result` and `csilk_respond_jsonrpc_error` from `libcsilk-http` (migrate to `contrib/mcp` `csilk_mcp_jsonrpc_*` or `csilk_json_*` + `csilk_respond_ok`) and removed the legacy root forwarding shim.
- **C2 (Session API consolidation in `csilk_middleware`)**: converged two generations of session APIs onto the opaque `csilk_session_t` handle with `csilk_session_new(c, &opts)` / `csilk_session_free()` and `csilk_session_opts_t`; removed legacy `csilk_session_init*`, `csilk_session_start`, `csilk_session_destroy`, `csilk_session_get_ex`, and `csilk_session_set_{bind_client,ex,len,max}`.
- **C3 (Canonical `csilk_ctx_*` accessor prefix in `libcsilk-http`)**: unified 50 bare `csilk_get_*` (36) and `csilk_set_*` (14) request-context accessors to `csilk_ctx_get_*` and `csilk_ctx_set_*` (including `csilk_set_ex` → `csilk_ctx_set_ex`). See `docs/dev/sv5-mapping.md` for the full symbol table.
- **C4 (Crypto dispatch)**: retained the pluggable crypto/cipher VFTs (`Option A`) as the single dispatch path for `cipher.h` functions with zero export changes.
- **C6 (T1 Web Core scope trimming)**: removed `totp` (`-6` exports) and `secret` / `csilk_env_get` (`-9` exports) from T1 Web Core; internalized `bcrypt` (`-2` public exports, implementation retained internally); moved the `reflection` engine (`11` exports) out of T1 Web Core into T2 `csilk_openapi`.
- **C7 (T1/T2 middleware boundary unification)**: moved `metrics` (`6` exports) from T1 `csilk_app` into T2 `csilk_observability`, and moved `jwt` (`13` exports) from T1 `csilk_app` into T2 `csilk_middleware`.
- **ABI baseline convergence**: regenerated `cmake/abi_baseline_symbols.txt` (`611` → `592` stable symbols; T1 Web Core `457` → `418` `nm` exports).

### Added & Changed — Portability, I/O unification & QA gates

- **Full Windows single-worker support**: ported T1 Web Core and all 5 T2 optional modules to Windows (`MSYS2 UCRT64` + `clang-cl` + `vcpkg` MSVC ABI), including `test_compat.h` cross-platform test shims, Win32 DLL export rules, and active `windows-ucrt64` / `windows-clang-cl` CI jobs running full Core/Stable `ctest` and Python suites.
- **Unified I/O backend seams**: dropped `CSILK_USE_URING` special-casing from server, H3, and MQ layers and converged write-queue accounting and H3 UDP onto the unified `csilk_io_*` backend shape.
- **Three-variant gate & memory-isolated test runner**: added `scripts/verify_variants.sh` (Core-Only, Stable, `io_uring` + equivalence gate) and `scripts/run_tests.sh` (Linux cgroup v2 slice memory isolation), plus 60s per-test timeout budgets for stress tests.
- **RCU & middleware robustness**: added runtime assertions for `csilk_rcu_token_t` lifecycle and configurable middleware thunk pool with error-reporting variants (`csilk_app_use_mw_ex`).

## [1.6.0] - 2026-12-04

### Changed — Web Core convergence & module governance

- **Retired `contrib/csv` & enforced `contrib/` metadata**: removed the retired `csv` package and added a mandatory `csilk-contrib-meta` (`Owner` / `Tier` / `Review-By`) gate in `scripts/check_tier_gates.sh` alongside ratcheted T2 `test_ratio_floor` thresholds in `cmake/modules.manifest`.
- **T2 module API freeze (SOVERSION 4 convergence)**: added per-module frozen export baselines in `cmake/abi_t2/{db,mq,observability,middleware,openapi}_frozen_symbols.txt` plus a `--t2-frozen-check` / `--update-t2-baseline` gate in `scripts/check_tier_gates.sh` (wired into the CI lint job), pinning each T2 module's exact `csilk_*` symbol set so further API growth becomes a deliberate, reviewed change on top of the existing `api_budget` ceiling.
- **Contrib tier lifecycle codified**: added a "Contrib Package Lifecycle" section to `CONTRIBUTING.md` specifying per-tier API policy (Active in lockstep with Web Core; Maintenance = bugfix/SPI-compat only; Experimental opt-in; Deprecated removed at next major SOVERSION bump) and removed the deprecated `contrib/python` package (top-level `python/` ctypes bindings remain the supported path).
- **Extracted `csilk_middleware` T2 module (`CSILK_ENABLE_MIDDLEWARE`)**: moved optional middleware (`session`, `session_store`, `ratelimit`, `waf`, `csrf`, `auth`, `circuit_breaker`) out of Web Core into `src/modules/middleware/` and `include/csilk/middleware/{middleware,session_store}.h` (reducing T1 Core exported symbols from **505** to **457**).
- **Extracted `csilk_openapi` T2 module (`CSILK_ENABLE_OPENAPI`)**: moved OpenAPI 3.0 spec generation and Swagger UI serving out of Web Core into `src/modules/openapi/` and `include/csilk/openapi/openapi.h`, decoupled from `router_internal.h` via the `CSILK_CAP_OPENAPI_OPS` capability SPI in `include/csilk/core/plugin_spi.h`.
- **OTLP header & API convergence**: moved OTLP trace declarations out of `include/csilk/core/middleware.h` into `include/csilk/observability/otlp_trace.h` and internalized `csilk_otlp_exporter_export_json` / `csilk_otlp_export_span_json` (`observability` ABI **29** -> **27**).
- **Database driver convergence (`contrib/db-drivers`)**: kept SQLite3 + PostgreSQL built-in in `csilk_db`, extracted MySQL, Redis, and MongoDB drivers into the standalone `contrib/db-drivers/` package (`csilk/drivers/db_extra.h`), and added opaque prepared-statement SPI helpers (`csilk_stmt_alloc`, `csilk_stmt_get_handle`, `csilk_stmt_free`).
- **Async group-commit WAL SPI**: promoted the `mq_wal_async` writer and FNV-1a checksum helpers to the public `CSILK_CAP_WAL_ASYNC_OPS` capability SPI in `include/csilk/messaging/wal.h`.
- **SOVERSION 4 ABI baseline & ceilings**: refreshed `cmake/abi_baseline_symbols.txt` (**613** -> **611** symbols) and tightened `MAX_CORE_ABI_SYMBOLS` (**510** -> **460**) and `MAX_ABI_SYMBOLS` (**620** -> **613**).
- **Request-context TU split**: extracted the TLS body size-class pool and request/response body ownership helpers from `src/http/ctx/context.c` (949 -> 569 lines) into a new `src/http/ctx/ctx_body.c` translation unit, restoring headroom under the T1 960-line structural budget with no public-symbol change.

## [1.5.0] - 2026-12-02

> Theme: **SOVERSION 3 final convergence & out-of-tree SPI readiness** — 53 commits after `v1.4.0`. Introduces the public opaque Plugin SPI, zeroes out `src/internal/` dependencies across all extraction candidates and `wasm`, verifies out-of-tree module builds against a Core-Only prefix, splits oversized translation units, and locks structural/ABI guardrails ahead of v2.0 (SOVERSION 4). Grouped by theme; short hashes in parentheses.

### Added — public Plugin SPI & out-of-tree readiness

- **Public Plugin SPI**: added `include/csilk/core/plugin_spi.h` and 11 public SPI symbols (`csilk_server_{get,set}_ext`, `csilk_obs_register_{metrics,admin_stats,admin_monitor,route}`, `csilk_plugin_{register,get}_capability`, plus `csilk_ctx_{ref,unref}` and `csilk_dispatch_try` in `context.h`/`server.h`), growing the frozen SOVERSION 3 baseline cleanly from **834** to **845** exported symbols (`c028224d`, `7b0f6682`).
- **Out-of-tree package verification**: added standalone out-of-tree consumer builds and smoke tests in `tests/cmake/test_package.cmake` for `plugin_spi` plus the `vector`, `ai`, `raft`, `workflow`, and `mcp` modules compiled solely against an installed Core-Only prefix (`c19b1110`, `6ec9b761`, `3e8e3bc0`).

### Changed — layering, decoupling & translation-unit splits

- **Physical layer alignment & header boundaries**: aligned `src/{base,runtime,http,app}` with the 4-layer link graph; broke the runtime↔http circular dependency and decoupled `srv_internal.h` and `csilk_runtime` from `<llhttp.h>` and `<nghttp2/nghttp2.h>`; moved private internal declarations (`crypto_dispatch.h`, `src/internal/`) out of `include/csilk/` (`2a38eb35`, `2e023346`, `c09fd903`, `52011b96`).
- **Zero-`internal/` module decoupling**: eliminated all `src/internal/` includes across `ai`, `mcp`, `vector`, `workflow`, `wasm`, `mq/raft`, `csv`, `grpc`, and `permission`, and migrated the remaining `db`, `mq`, `observability`, and `wasm` hooks onto `plugin_spi.h` and `module_spi.h` (`0c3d7216`, `f92a822a`).
- **Translation-unit splits**: layered `sys_io.h` and split oversized files into focused units — `response_stream.c`, `server_spa.c`, `vector_hnsw_io.c`, `skill_{remote,exec}.c`, `raft_transport.c`, `ai_{monitor,context}.c`, `db_pool_lifecycle.c`, `db_query_param.c`, and `mysql_async.c` (`ce9f05f3`, `b801e532`, `28d1d329`, `cc3a0f96`, `1ea16048`, `da41ead4`, `da7f332c`).

### Changed — governance, budgets & v2.0 deprecation prep

- **v2.0 deprecation notices**: annotated candidate extraction/retirement C APIs and Python bindings (`ai`, `vector`, `mcp`, `workflow`, `raft`, `csv`, and `otlp_ai` helpers) with `CSILK_DEPRECATED` and `DeprecationWarning` ahead of SOVERSION 4 (`774a68b6`).
- **Automated architectural guardrails**: added `check-layer-deps` against the declared link graph (`57239fff`) and tightened `scripts/check_tier_gates.sh` with a `<= 845` ABI symbol ceiling, T1 (`<= 960`) and T2 (`<= 1100`) single-file LOC ceilings, `db.c` (`<= 400`) budget, zero non-log `CSILK_INTERNAL` leaks in public headers (`a2012179`), zero `llhttp`/`nghttp2` in lower layers (`d1eebeac`), zero `internal/` in candidates/`wasm`, and a strict allowlist for the 6 remaining T2 host-SPI bridge files (`7b2b75a4`).

### Fixed — CMake packaging & cross-platform CI

- **Shared library usage requirements**: propagated `PUBLIC` I/O backend targets and defines (`csilk::libuv` / `CSILK_USE_LIBUV` or `uring`, plus `Threads::Threads`) on `csilk::shared` and matched namespaced `csilk::uring` in package verification (`e9ccd3d8`, `d2aaedf0`).
- **macOS dylib resolution & portability**: switched macOS shared libraries from `INSTALL_NAME_DIR "@loader_path"` to `MACOSX_RPATH TRUE` + `INSTALL_NAME_DIR "@rpath"` (with `@loader_path` build/install rpaths) so out-of-tree consumers resolve `libcsilk.3.dylib` via `LC_RPATH`; switched `skill_remote.c` to POSIX `nanosleep` and added explicit `<time.h>` in `raft_transport.c` (`e4b370d7`, `d2aaedf0`).

### Compatibility notes

- Shared-library **`SOVERSION` remains `3`**; no baseline symbols were removed or modified (834 → **845** exported symbols via additive Plugin SPI entrypoints).
- Modules marked with `CSILK_DEPRECATED` / `DeprecationWarning` (`ai`, `vector`, `mcp`, `workflow`, `raft`, and `csilk_otlp_*_ai_trace`) remain supported in `v1.5.0`; `csv` and `contrib/python` were already removed in the subsequent SOVERSION 4 convergence cycle (see [Unreleased]), and the remaining maintenance-tier packages are scheduled for out-of-tree extraction or removal in `v2.0` (`SOVERSION 4`).

## [1.4.0] - 2026-11-29

> Theme: **architecture convergence release** — 26 commits after `v1.3.0`. Promotes the post-`v1.3.0` convergence work to an official release, freezes the SOVERSION 3 ABI baseline, adds per-tier CI gates, and hardens T2 database tests. Grouped by theme; short hashes in parentheses.

### Changed — architecture convergence

- **Layout consolidation**: optional modules isolated out of Web Core directories and consolidated under `src/modules/`; public headers, tests and docs aligned with the new layout; `csilk.h` conditionally includes optional module headers behind `CSILK_HAS_*` and the legacy per-module forwarding headers are removed, with only the root `include/csilk.h` -> `csilk/csilk.h` umbrella shim retained (`121529a5`, `6aad4872`, `0a4fcbee`, `95e7230e`).
- **Web Core decoupling**: workflow no longer links against `csilk_app` (routes register via `obs_registry`); WASM nodes unified; per-server extension slots for `session`, `ws_room`, `otlp`, `mcp`, `mq` and `h3` now go through `_csilk_server_set_ext()` / `ensure_ext()` / `register_teardown()`, with OTLP state init fixed (`0f73b3dd`, `51f1059e`).
- **Shared primitives**: thread-safe libcurl init + streaming line parser in `curl_common.h`, a common WAL primitive in `src/modules/common/wal.*`, a unified name-to-vtable registry (`ext_registry`) backing `obs_registry` / `service_locator` / `tool_registry`, unified workflow pointer registries, and MQ publish routed through runtime ops; dead helpers dropped (`c983b841`, `9a45b9e4`, `2d201345`).
- **SOVERSION 3 and module tiers**: shared-library `SOVERSION` bumped 2 -> **3**; CSV split into a standalone `csilk_csv` optional module; compatibility target aliases dropped; `cmake/modules.manifest` introduced as the single source of truth for optional modules, with `CSILK_BUILD_STABLE` / `CSILK_BUILD_EXPERIMENTAL` split and derived `install.cmake` enumerations (`ed390d56`, `6d047fb8`, `3c4300e6`).

### Changed — ABI governance

- **Frozen SOVERSION 3 baseline**: `cmake/abi_baseline_symbols.txt` now records **834** stable exported symbols (plus one `TEST_OOM`-only hook in `cmake/abi_variant_symbols.txt`); 46 previously undeclared exports were privatized (`a91ec3a2`, `346ee2a6`).
- **Bidirectional gate**: `scripts/check_abi_compatibility.sh` rejects both removed baseline symbols and unregistered new exports, and can regenerate the baseline via `--update-baseline` (`5cd05124`).

### Changed — build & CI

- **Manifest & docs gates**: `scripts/check_module_manifest.sh`, `scripts/check_docs_paths.py` (with `docs/legacy_paths.map`), Mermaid validation and version-sync checks wired into CI; roadmaps merged and stale source paths refreshed (`e2ce60ac`, `e0c3f880`, `3c4300e6`).
- **Per-tier coverage gates & 3-variant CI**: per-tier line-coverage thresholds (global >=74%, T1 core >=75%, T2 modules >=70%), three build variants, and hardened T2 tests (`9ae16bd1`).

### Fixed

- **MCP SSE stack-use-after-return**: `mcp_sse_get_handler()` no longer retains a stack-local event across the async response path, fixing the ASan `stack-use-after-return` in `test_mcp_sse_ext` (`cd2f97d3`).
- **HTTP/3 fail-closed**: experimental HTTP/3 now fails closed when the system OpenSSL lacks QUIC support (< 3.5), instead of failing at ngtcp2 configure time (`cd2f97d3`).
- **Database**: `csilk_db_tx_scope_begin()` uses a portable `BEGIN` for MySQL 8.0 compatibility; JSON columns are replaced in place (`ce57d62f`, `4ff49e08`).
- **io_uring / HTTP / logger**: real Linux `inotify`-backed `fs_event` closing related security gaps; ABI-baseline leak under `TEST_OOM` builds fixed and `close_after_write` deferred to a safe point; version-tagged free-pool slab indices fix the logger TSan ABA race (`4718daa5`, `1f95d8d4`, `2b44c3d2`).

### Tests

- Expanded DB coverage tests (`test_db_mysql`, `test_db_postgres`, `test_db_redis`, `test_db_abstraction`), raising **T2 db** line coverage from 61.52% to **72.37%** so all per-tier gates pass; Core-Only 161/161 and Full 264/264 `ctest` suites pass (`cd2f97d3`, `4ff49e08`).

### Docs

- Synced `AGENTS.md`, the ABI report / symbol review, security status, roadmaps and both changelogs with SOVERSION 3 and the tiered module model (`4ddcb6ea`, `346ee2a6`, `e0c3f880`, `5df26814`).

### Compatibility notes

- `SOVERSION` moves 2 -> 3; compatibility target aliases and legacy per-module forwarding headers are removed. **Downstream consumers must re-check `csilk::*` target names and relink.** The exported `csilk_*` symbol set is frozen at 834 stable symbols and `scripts/check_abi_compatibility.sh` is bidirectional.
- Because the SOVERSION change is a breaking ABI/layout change, this is a **minor** release (`1.4.0`), not a patch release.

## [1.3.0] - 2026-11-28

> Theme: **top-down feature convergence + bottom-up architecture hardening** (143 commits between `v1.2.0` and `v1.3.0`). This release shipped with shared-library `SOVERSION 2`; `SOVERSION 3` is introduced in `[Unreleased]`.

### Added

- **Real io_uring / HTTP/3 data plane**: HTTP/3 TLS 1.3 + QUIC handshake, control streams, and stream cleanup, plus UDP/QUIC end-to-end and dual-backend equivalence tests (`06addc58`, `07d614e2`).
- **Real WASM runtime**: `CSILK_ENABLE_WASM` unified with WAMR 2.4.4, WAMR instruction metering (fuel) and real WASI imports; the no-op shell was dropped (`5d85863a`, `15ce49eb`).
- **Reproducible microbenchmarks**: built-in runner plus v1.2.0 baseline data (`28393fd5`).

### Changed — feature convergence

- **Four-layer Web Core**: 11 Web Core targets consolidated into `csilk_base` / `csilk_runtime` / `csilk_http` / `csilk_app` (short-lived compat aliases), with optional domains switched to `CSILK_ENABLE_*` / `CSILK_BUILD_FULL` (`ce3562b4`, `d218d90e`, `e0b07eca`).
- **Runtime-registry decoupling**: `obs_registry` collector registration replaces `__attribute__((weak))` / `#ifdef` probes, so Web Core and observability no longer reference optional modules upward; `response.c` decoupled from HTTP/3 via a transport ops table; OTLP exporter detached from `csilk_grpc` (`147f6248`, `75f46700`, `7796831f`, `edfdd84a`).
- **Deduplicated subsystems**: 12 fragmented JSON sources merged into 4 cohesive units; fixed + sliding rate limiters unified in `ratelimit.c`; `xdp_waf` replaced by unified `csilk_waf_filter_*`; workflow WAL and session-store helpers deduplicated; `metrics` / `session` / `OTLP` / `ws_room` process-wide statics converged to lazily-initialized per-instance state (`11ae9a90`, `569ccc0c`, `d8e2bc07`, `4ae86fdb`, `6d03180e`, `9ca64489`, and related).
- **Shared helpers**: `curl_common.h` (response cap + SSRF validation), `csilk_compile_setup` / `csilk_add_plugin` CMake templates, unified arena TLS chunk macros (`b71b39bd`, `842aab48`, `d53b404c`, `46880235`).

### Removed — simulated stubs and fake drivers

- Simulated `dpdk_pmd`, the embedded `llama.cpp` driver, and the `CSILK_ENABLE_EXPERIMENTAL_STUBS` toggle (`fc443ff0`).
- Residual `af_xdp`, `wasm/wasi`, and `h3_listener` stubs plus 4 empty backward-compat source files (`84ccebfe`, `0f5f5462`).
- 8 hollow `src/plugins/*.so` wrappers and the unattached `af_xdp` bypass module, replaced by CMake optional modules (`7ab18e5e`, `a28ed76b`).
- Weak core stubs that hijacked `csilk_ws_send` on macOS (`8aba45f7`).
- **Fail-closed discipline**: optional native integrations now return `-1` / `nullptr` with `errno = ENOTSUP` when their runtime is unavailable, instead of exposing a simulated path that looks functional.

> Note: the capabilities listed above were recorded as "Added" under `[1.2.0]`; they are no longer provided as of `v1.3.0` and must not be relied upon.

### Fixed

- **Config/input validation**: hardened YAML nesting depth, timeouts, and `base_url` validation (`5063cc9e`).
- **Concurrency & lifecycle**: RCU teardown token lifetime, middleware locking, non-blocking SPA fallback, atomic `client->state`, parameterized Redis commands (`7c4a73f2`, `27d9de69`, `d8e2bc07`, and related).
- **CI / packaging**: libuv linkage for macOS and io_uring builds, manylinux wheels, Doxygen Pages, benchmark-job resilience (`254e5184`, `bab261b7`, `e9d2b4d3`, and related).

### Tests

- Added dual-backend I/O equivalence, HTTP/3 UDP/QUIC E2E, and RCU/TLS-chunk boundary regressions; Core-Only and Full `ctest` suites pass 100%.

## [1.2.0] - 2026-11-22

### Added

- **Modular shared-library plugin architecture** (`include/csilk/core/plugin.h`, `include/csilk/core/service_locator.h`, `src/core/plugin/loader.c`, `CSILK_BUILD_PLUGIN_*` options): runtime `dlopen()` loader enforcing `CSILK_PLUGIN_ABI_VERSION`, safe path validation, server-scoped plugin/service registries, `CSILK_PLUGIN_PATHS` auto-loading in `csilk_app_new()`, and standalone shared plugins for `ai`, `mq`, `db`, `vector`, `workflow`, `protocol`, `wasm`, and `bypass`.
- **Linux seccomp & namespace micro-sandbox** (`CSILK_ENABLE_SECCOMP_SANDBOX`, `src/workflow/skill.c`) for local Agent Skill execution.
- **HTTP/3 data plane & `io_uring` zero-copy enhancements**: HTTP/3 flow control and 0-RTT support, `io_uring` registered fixed buffers, direct FD table, and `recvmsg_multishot` UDP receive.
- **Drivers & bindings**: embedded `llama.cpp` native AI driver binding (`src/drivers/ai/llama.c`), HNSW zero-copy mmap snapshot cold start, MCP WebSocket transport, `csilk_db_pool_acquire_timeout()`, and `csilk_db_query_async()`.

### Changed

- Moved app, permission, and WASM middleware registries out of process-global tables to per-instance contexts, localized vector driver vtables (`milvus_driver`, `qdrant_driver`), disabled IPO under sanitizers/coverage (`cmake/targets.cmake`), and added the `Modular Plugins` job to CI.

### Fixed

- **SSE close & server shutdown handle drain** (`src/middleware/sse.c`, `src/core/server/`): removed premature `CSILK_CONN_CLOSING` pre-marking in `csilk_sse_close()` so `on_close()` tears down connection timers cleanly, and drained pending MQ and leftover client handles before `csilk_server_free()` returns.
- **Security & stability hardening across all modules**: fixed rejected TCP handle lifetime in `io_uring`, connection refcounting and async leases (including Python asyncio tokens), HTTP/2 body-size limits, Raft transport rebind and WAL compaction atomicity, bcrypt/session/WAF/JWT/OTLP bounds, MySQL/Redis/HNSW/stmt/llama/workflow/MCP guards, and all ASan/TSan/`clang-tidy` findings.

### Tests

- Added `test_plugin` (`tests/core/test_plugin.c`) verifying plugin ABI checks, path-traversal rejection, `CSILK_PLUGIN_PATHS` autoload, concurrent service locator access, and all 8 real plugin shared libraries.

## [1.1.1] - 2026-11-18

### Added

- **HTTP/3 (QUIC) transport layer** (`-DCSILK_ENABLE_HTTP3=ON`, default OFF): a real ngtcp2/nghttp3 QUIC engine with a new `csilk_io_*` UDP abstraction (libuv inline + io_uring backends). `csilk_h3_transport_new` now does TLS 1.3 + QUIC handshake and streams HTTP/3 frames; the build fails closed when ngtcp2 is unavailable.

### Changed

- **JWT HS256 signatures are compared in constant time** — the middleware no longer leaks a timing side-channel from the signature comparison.
- **Secret provider invocations now run outside the global lock** with a bounded 60 s result cache, so a slow Vault/HTTP provider no longer stalls every other thread that reads a secret.
- **Sliding rate limiter uses 64-bit saturated counters**, removing the 32-bit wraparound that silently reset budgets under high QPS.
- **Circuit breaker HALF_OPEN state admits a single probe**, preventing a storm of recovery attempts from flooding a flapping dependency.
- **Session store serializes Redis I/O and surfaces I/O errors** instead of silently dropping updates.

### Fixed

- **Redis storage driver** (`src/drivers/db/redis_storage.c`): user-supplied keys/values are now passed as RESP arguments instead of being interpolated into a format string, closing a command-injection / out-of-bounds read when a value contains `%` or a delimiter.
- **DB connection-pool teardown** (`src/drivers/db/db.c`): the pool is freed through a captured driver pointer, removing a use-after-free that could fire when a driver’s `disconnect` mutated its own vtable.
- **MongoDB query OOM path** (`src/drivers/db/mongodb.c`): out-of-memory allocations are now detected and cleanly unwound instead of writing through a NULL pointer.
- **HNSW index loading** (`src/drivers/vector/vector_hnsw.c`): crafted `.hnsw` files are rejected when the entry point or a node id is out of range, preventing out-of-bounds reads during search.
- **DB transaction scopes** (`src/drivers/db/tx_scope.c`): savepoint names are validated as SQL-safe identifiers, blocking SQL injection; oversized or invalid names fail fast and leave the scope in a known (inactive) state.
- **MVCC cache grace window widened to +3** and the SPA fallback is now locked, removing two data-race / use-after-free paths.
- **Several sanitizer findings** (vector test leak, secret double-unlock, OTLP stack-local trace id, COW snapshot use-after-free, session `max` data race).

### Tests

- Full suite 266/266 green across H3-ON/OFF; CI matrix (ubuntu/macos × Debug/Release + ASAN/TSAN/Fuzz/ARM64) passing.

## [1.1.0] - 2026-11-16

### Added

- **WASM WAMR real runtime** (`src/core/plugin/wasm_vm.c`, `cmake/dependencies.cmake`): optional WAMR 2.4.4 interpreter via `-DCSILK_ENABLE_WAMR=ON`. `csilk_wasm_plugin_exec` now executes real bytecode and extracts the return value from WAMR's linear memory (i32 offset convention). WASI host-imports (`fd_write`, `clock_time_get`) replace the previous constant stubs.
- **AF_XDP kernel bypass** (`src/core/io/af_xdp.c`): real `socket(AF_XDP)` + UMEM/ring initialization on Linux ≥ 5.3. `io_perf_probe.c` now probes `/sys/class/net/<if>/xsk` + `xsk_socket_get_features()` instead of `geteuid()==0`.
- **HTTP/3 architecture groundwork** (`cmake/dependencies.cmake`, `src/protocols/h3_internal.h`): ngtcp2/nghttp3 FetchContent + QUIC transport vtable definitions behind `-DCSILK_ENABLE_HTTP3=ON` (default OFF; full implementation deferred to v1.2).
- **`csilk_session_set_ex()` / `csilk_session_set_len()` / `csilk_session_get_ex()`** (`include/csilk/core/middleware.h`): session value storage with optional cleanup callback and explicit byte-length for binary data.
- **`CSILK_WF_CLUSTER_MAX_BINDINGS`** (`cmake/options.cmake`): parametric workflow↔Raft binding limit (default 128, was hard-coded 32).

### Changed

- **Session store** (`src/middleware/session.c`): global singly-linked list O(n) → 1024-bucket sharded hash table with LRU eviction cap. `csilk_session_get` is now O(1) amortised.
- **OTLP trace buffer** (`src/middleware/otlp_trace.c`): fixed 2048-span global ring → per-worker 1024-span buffer with configurable sampling degradation on overflow (default 1/1000).
- **`CSILK_ENABLE_EXPERIMENTAL_STUBS` default flipped to OFF** (`cmake/options.cmake`): AF_XDP/DPDK/HTTP/3 stubs are fail-closed by default, honouring the 1.0.0 LTS stability commitment. Build with `-DCSILK_ENABLE_EXPERIMENTAL_STUBS=ON` to re-enable simulated rings.
- **`CSILK_ENABLE_WAMR` forces `CSILK_ENABLE_EXPERIMENTAL_STUBS=OFF`**: when WAMR is active the stub VM is irrelevant.
- **WAMR 64-bit safety** (`src/core/plugin/wasm_vm.c`): `uintptr_t` for WAMR module/instance IDs (was `uint32_t`).
- **HNSW doc_id + MVCC cache leak fix** (`src/drivers/vector/hnsw.c`, `src/core/cache/`): two LSAN-detected leaks fixed.
- **Python ctypes mirror sync** (`python/`): `CsilkAiConfig` now includes the new driver field.
- **AI node driver injectable** (`src/workflow/wf_ai_react_loop.c`): driver pointer is a parameter, improving testability.

### Fixed

- **CWE-330**: `csilk_crypto_generate_nonce` now aborts on total entropy failure instead of falling back to a deterministic counter (which would defeat AEAD nonce-misuse resistance).
- **CWE-20**: `csilk_ws_handshake` rejects `Sec-WebSocket-Key` > 255 bytes before SHA-1 computation, preventing input truncation.
- **CWE-400**: gzip middleware caps expansion ratio at 10:1; incompressible payloads skip compression instead of inflating memory.
- **CWE-116**: `csilk_url_decode` normalises invalid `%XX` to `%25` (WAF-bypass defence). Heap buffer used when input contains `%` to avoid in-place overwrite. +3 slack added to all in-tree callers.
- **Redis AUTH format-string injection** (`src/drivers/db/redis.c`): switched to `redisCommandArgv`.
- **`csilK_` typo** (`src/protocols/websocket.c`): `csilk_ws_handshake` was misspelled `csilK_ws_handshake`, breaking 4 test link targets.
- **WAMR exception info** (`src/core/plugin/wasm_vm.c`): `csilk_wasm_plugin_exec` now reports `wasm_runtime_get_exception()` details on trap.

### Tests

- New coverage: `test_wasm_real`, `fuzz_wasm`, `test_af_xdp` (fail-closed), `test_otlp_trace` (cross-module span chaining + backpressure), `test_wf_cluster_sm` (snapshot recovery + idempotent replay), `test_vector_hnsw` (1000×128 recall > 95 %), `test_ratelimit` (distributed Redis mock), `fuzz_h3` + conditional compile test skeleton.
- GCovr 80 % line-coverage gate added to local + CI (`--fail-under-line`).
- 265/265 unit tests + 2/2 integration tests passing.

## [1.0.0] - 2026-11-15

### 1.0.0 LTS Highlights

- **First Long-Term Support release.** The public C API (opaque handles), the shared-library ABI (`libcsilk.so.1` via `SOVERSION "1"`), and the request/response lifecycle are now considered stable. SemVer applies from this point forward: breaking ABI or public-API changes require a major bump.
- **TLS/HTTPS** (`src/core/http/tls.c`): production OpenSSL integration — `SSL_CTX` creation, per-client memory-BIO encrypted I/O, ALPN (`h2`/`http/1.1`), certificate-chain / CA / peer-verification loading, and TLS 1.2 minimum. End-to-end handshake coverage via `tests/core/test_https.c` (live csilk TLS server + OpenSSL client).
- **Security middleware suite** is mature and shipped: JWT, CSRF, WAF (incl. eBPF XDP dynamic WAF + OTLP APM ring), circuit-breaker, rate-limiting, session, and tiered secret provider.
- **Core HTTP/1.1 + HTTP/2, WebSocket, SSE, MQ/Raft, vector DB, and AI drivers** carry full unit + integration + sanitizer (ASAN/TSAN) + fuzz coverage, with the CI matrix green across ubuntu/macos × Debug/Release.

### Known Limitations (1.0.0)

- **Experimental/simulated stubs remain enabled by default** (`-DCSILK_ENABLE_EXPERIMENTAL_STUBS=ON`, the default): AF_XDP and DPDK in-memory ring simulations, the fuel-only WASM stub VM, the HTTP/3 UDP-listener skeleton, and the io-perf probe. These are **not part of the 1.0.0 stability commitment**. Build with `-DCSILK_ENABLE_EXPERIMENTAL_STUBS=OFF` for fail-closed stubs.
- **HTTP/3 is a partial skeleton** (`src/protocols/h3.c`): RFC 9000 QUIC varint and RFC 9114 frame codecs plus Alt-Svc injection are real utilities, but the QUIC transport / TLS 1.3 handshake / QPACK / stream multiplexing are deferred to **v1.1+** (ngtcp2/nghttp3 integration).
- **TLS minimum protocol is 1.2** (kept for backward compatibility; not forced to 1.3). Enforce 1.3 in deployments where required.

### Changed

- Coverage hardening and several correctness fixes landed across 0.7.0 → 0.9.0 (see those entries): `csilk_mq_get_stats` null-path contract fix, Ollama SSRF guard leak fix, hot-reload stress-test real-`.so` path, Milvus/Qdrant mock hardening, MVCC RCU TSAN suppression, and workflow tool-registry / monitor-broadcast coverage.

## [0.9.0] - 2026-11-14

## [0.8.0] - 2026-11-14

## [0.7.0] - 2026-11-13

### Added
- **Native Anthropic Messages API (Claude) Driver** (`csilk/drivers/ai.h`, `src/drivers/ai/anthropic.c`):
  - Native driver for Anthropic Messages API (`POST /v1/messages`) registered under both `"anthropic"` and `"claude"` aliases.
  - Full Anthropic JSON schema compatibility: top-level `system` prompt extraction, `messages` array, and `tools` with `input_schema`.
  - SSE streaming support (`stream = true`), streamed `tool_use` delta reassembly, reasoning/thinking content extraction (CoT) into `res->reasoning_content`, and input/output token usage tracking.
- **Ollama Driver Streaming & Tool Calling Parity** (`src/drivers/ai/ollama.c`):
  - Added NDJSON streaming line parser driving `on_chunk` callbacks in real time.
  - Added function tool definitions serialization and `tool_calls` response parsing for both streaming and non-streaming modes.
- **Full-Stack MCP Server Endpoints & SSE Transport** (`csilk/protocols/mcp.h`, `src/protocols/mcp/mcp_server.c`):
  - Added `resources/list` and `resources/read` supporting static text and dynamic callbacks (`csilk_mcp_server_register_resource`).
  - Added `prompts/list` and `prompts/get` supporting parameterized templates (`csilk_mcp_server_register_prompt`).
  - Implemented `ping` endpoint returning empty result `{}`.
  - Added bidirectional MCP SSE transport (`GET <prefix>/sse`) emitting standard MCP `endpoint` events.
- **Raft WAL Distributed Command Replication** (`src/workflow/wf_cluster_sm.c`, `include/csilk/app/workflow_dsl.h`):
  - Implemented `csilk_wf_cluster_bind_raft()` and `csilk_wf_cluster_replicate_cmd()`: binary command frames (`cmd_type` + payload) are directly replicated into Raft leader logs via `csilk_raft_append_log()`.
- **Clustered Skill Worker Heartbeats & Failover** (`csilk/drivers/ai/skill.h`, `src/workflow/skill.c`):
  - Added `csilk_ai_skill_worker_heartbeat()` to track worker health timestamps for clustered multi-node routing and failover resilience.

### Changed & Refactored
- **Decoupled MCP from Database Layer** (`cmake/sources.cmake`, `cmake/targets.cmake`):
  - Moved `src/protocols/mcp/*.c` from `CSILK_DB_SOURCES` to `CSILK_PROTOCOLS_SOURCES`, restoring MCP files to the protocol subsystem.
  - Removed `CURL::libcurl` and `csilk_ai` from `csilk_db`'s link interface, ensuring `libcsilk-db.so` is completely decoupled from network and AI dependencies.
- **ABI Opaque Transition (Phase C)** (`cmake/options.cmake`):
  - Added `CSILK_DEPRECATE_CTX_TYPES` option to prepare compiler deprecation warnings for direct internal context struct access.

### Fixed
- **Shutdown Write Drain & LSan Zero-Suppression** (`src/core/server/connection_pool.c`, `cmake/.lsan-suppressions`):
  - Freed in-flight `primary_write_req.data` buffers when recycling connections in `reset_hot_state()`, eliminating memory leaks when writes are interrupted by server shutdown.
  - Completely cleared `leak:csilk_client_write` and `leak:_csilk_send_data_owned` from `cmake/.lsan-suppressions`.
- **Anthropic Streaming Memory Cleanup** (`src/drivers/ai/anthropic.c`):
  - Prevented unused response buffer allocations in SSE streaming mode.

## [0.6.2] - 2026-11-12

### Added
- **Embedded APM Dashboard Route** (`csilk/middleware/otlp_trace.h`, `src/middleware/otlp_trace.c`):
  - Connected `csilk_otlp_serve_apm_ui()` and exported `csilk_otlp_apm_ui_handler()` to serve the embedded `share/csilk/apm_ui.html` real-time OpenTelemetry trace explorer.
- **Real Database Container Test Matrix in CI** (`.github/workflows/ci.yml`, `tests/drivers/db/`):
  - Added live service containers for PostgreSQL, MySQL, Redis, and MongoDB in GitHub Actions.
  - Added real connection, DDL, DML, prepared statement, and migration tests in `test_db_postgres.c`, `test_db_mysql.c`, `test_db_redis.c`, and `test_mongodb.c`.

### Fixed
- **ASAN Instrumentation & Core Memory Safety Hardening** (`cmake/targets.cmake`, `src/core/`, `src/drivers/db/redis.c`):
  - Ensured ASAN flags propagate cleanly to all internal OBJECT libraries and package consumer smoke tests.
  - Fixed RCU hot-reload manager lifecycle to eliminate graceful-shutdown memory and handle leaks.
  - Fixed potential buffer overflow in HTTP/1.1 101 Switching Protocols response serialization.
  - Added format string protection for Redis command construction and fixed double-free / UAF paths.
  - Preserved MongoDB collection handle lifetime throughout cursor iteration in `mongoc_client_command`.
- **CMake Export Package Target Split Test Parallelization** (`tests/cmake/test_package.cmake`, `CMakeLists.txt`):
  - Passed `--parallel` to `cmake --build` invocations in `test_package.cmake` and increased test timeout to 180s to prevent cold-build timeouts during full test suite execution.
- **CSRF Token Security & PRNG Fail-Closed** (`src/middleware/csrf.c`, `tests/middleware/test_csrf_ext.c`):
  - Added `Secure` flag (`secure = 1`) to the CSRF double-submit cookie to require HTTPS transport (CWE-1004).
  - Ensured `csilk_csrf_generate_token()` fails closed with an error when `/dev/urandom` cannot be opened or read, preventing fallback to weak PRNG (CWE-330).
- **JSON Borrowed View Mutation Prevention** (`src/core/json/json_mutate.c`, `tests/core/test_json_mutate.c`):
  - Prevented illegal `csilk_json_set_string()` mutations on borrowed immutable document views (`!json_is_owner(v)`), avoiding disconnected mutable copy creation and memory leaks.

## [0.6.1] - 2026-11-12

### Added
- **Remote Agent Skill Worker Execution & Result Collection** (`csilk/drivers/ai/skill.h`, `src/workflow/skill.c`):
  - Added `csilk_ai_skill_worker_register()` / `csilk_ai_skill_worker_unregister()` subscribing to `csilk.skill.invoke` over `csilk_mq` and executing either bounded `csilk_skill_exec_local()` or the skill's L3 loader.
  - Wired `csilk_ai_skill_invoke_remote()` to await correlated `csilk.skill.result` replies by `idem` key with bounded timeouts and an idempotent replay cache.
- **MCP Client Live Tool Discovery & Dispatch** (`csilk/protocols/mcp.h`, `src/protocols/mcp/mcp_client.c`):
  - Replaced the `"imported_mcp_tool"` placeholder with real JSON-RPC 2.0 `initialize` + `tools/list` + `tools/call` transport over stdio subprocesses and HTTP POST/SSE endpoints.
  - Added `csilk_mcp_client_call_tool()` and `csilk_mcp_client_import_to_registry()` to bridge remote MCP tool schemas directly into `csilk_ai_tool_registry_t`.
- **MySQL Native Prepared Statements & Migration Support** (`src/drivers/db/mysql.c`, `src/drivers/db/migration/`):
  - Implemented `MYSQL_STMT` / `MYSQL_BIND` native prepared statement lifecycle (`stmt_prepare`, typed `stmt_bind_*`, `stmt_execute`, `stmt_query_json`, `stmt_close`), `in_transaction`, and `last_error`.
  - Updated `migration_engine.c` and `migration_lock.c` with MySQL DDL/upsert/table-discovery dialect support so migrations run across SQLite, PostgreSQL, and MySQL.
- **Documentation**:
  - Added `docs/en/meta/ROADMAP.md` and `docs/zh-CN/meta/ROADMAP.md` covering the `v0.6.0 → v1.0.0 LTS` evolution plan.

### Fixed
- **Multi-Worker Graceful Teardown Leak** (`src/core/server/server_lifecycle.c`, `src/core/server/server_worker.c`):
  - Increased post-stop loop drain iterations on worker threads and force-destroyed any leftover `wp->active_clients` entries after loop exit, eliminating retained connection/arena leaks in `test_multi_worker` under GCC ASAN.

## [0.6.0] - 2026-11-12

### Added
- **Agent Skill Abstraction (Anthropic Agent Skills semantics)** (`csilk/drivers/ai/skill.h`, `src/workflow/skill.c`):
  - Progressive-disclosure capability bundle: `csilk_ai_skill_t` / `csilk_skill_meta_t` (L1 kebab-case name[64] + description[1024]), L2 `SKILL.md` instructions, and L3 bundled resources; `csilk_ai_skill_new` / `csilk_ai_skill_free` / `csilk_ai_skill_validate` / `csilk_ai_skill_load`.
  - Injected as a single discoverable `use_skill` trigger tool through the workflow's tool-discovery hook (`csilk_ai_skill_register` + `csilk_wf_set_tool_discovery`); `csilk_ai_skill_run_use_skill` is the programmatic equivalent.
  - Bounded local L3 executor (`csilk_skill_exec_local` + `csilk_skill_exec_cfg_t`): fork/execvpe child with working-directory path-traversal guard, non-inheriting minimal environment, stdout capture cap, and SIGKILL on wall-clock timeout.
  - Remote offload to a cluster worker over `csilk_mq` (`csilk_ai_skill_invoke_remote`; `csilk.skill.invoke` / `csilk.skill.result` topics, idempotent replay + timeout-based failover).
- **RESTful Response Envelopes & Strict Pagination Query Helpers** (`csilk/core/response.h`):
  - Standardized success response helpers (`csilk_respond_ok`, `csilk_respond_ok_null`) generating `{"code":0,"message":"ok","data":...}` with automatic JSON ownership transfer.
  - Hybrid error response helpers (`csilk_respond_fail`, `csilk_respond_bad_request`, `csilk_respond_unauthorized`, `csilk_respond_forbidden`, `csilk_respond_not_found`, `csilk_respond_conflict`) producing `{"code":<biz_code>,"message":"<msg>"}` with explicit HTTP status codes, default status text fallbacks, and an Arena stack-buffer zero-heap fast path.
  - Robust integer query parser and pagination helper (`csilk_parse_pagination`) with `strtoll` bounds checking, overflow protection, and boundary clamping.
  - Standardized pagination responses (`csilk_respond_page` with OpenAPI default `"items"` key, and `csilk_respond_page_ex` supporting custom collection keys like `"list"`).
- **Flyway-Style Database Schema Migration Engine** (`csilk/drivers/db/migration.h`):
  - Discover and sort versioned SQL scripts following `V<num>__<name>.sql` naming conventions.
  - Distributed concurrency lock table (`schema_migration_lock`) with lease timeouts to prevent multi-instance migration races.
  - CRLF-normalized SHA-256 checksum calculation for tamper detection and schema validation.
  - Transactional migration application with auto-baseline support for legacy databases without dropping existing data.
  - Full PostgreSQL driver support with native prepared statements (`PQprepare`, `PQexecPrepared`, parameter translation from `?` to `$N`) for reliable distributed lock acquisition and statement execution.
- **Native Prepared Statements & Typed Bindings** (`csilk/drivers/db.h`):
  - Added unified `csilk_stmt_t` interface for prepared statements with typed bindings (`csilk_stmt_bind_int`, `csilk_stmt_bind_int64`, `csilk_stmt_bind_double`, `csilk_stmt_bind_string`, `csilk_stmt_bind_blob`, `csilk_stmt_bind_null`).
  - Implemented native prepared statement support for both SQLite (`sqlite3_stmt`) and PostgreSQL (`PQprepare`/`PQexecPrepared`).
- **Nested Transaction Scope & Savepoint Guard** (`csilk/drivers/db.h`):
  - Added `csilk_tx_scope_begin`, `csilk_tx_scope_commit`, `csilk_tx_scope_rollback` supporting arbitrary transaction nesting via automatic savepoints (`SAVEPOINT svp_N` / `RELEASE SAVEPOINT svp_N`).
- **Autonomous Tool-Calling ReAct Agent Loop** (`csilk/app/workflow.h`, `csilk/drivers/ai/tool_registry.h`):
  - Native tool-calling ReAct agent execution loop (`csilk_ai_react_loop_*`) with budget controls (`max_iterations`, `timeout_ms`, `token_budget`, `tool_budget`).
  - Centralized tool registry (`csilk_tool_registry_*`) with JSON-schema generation and automatic dispatch.
- **End-to-End AI Tracing & Observability** (`csilk/drivers/ai.h`):
  - Unified tracing container (`csilk_ai_trace_t`) capturing end-to-end latency, prompt/completion/total token usage, throughput (tokens/sec), cost accounting, and nested tool execution spans.
- **MCP Stdio Client Process Pool** (`csilk/protocols/mcp.h`):
  - Reusable stdio process pool (`csilk_mcp_stdio_pool_*`) for Model Context Protocol servers with process recycling, request pipelining, and graceful TTL idle reclamation.
- **Tiered Cloud-Native Secret Provider** (`csilk/core/secret.h`):
  - Multi-tiered secret resolution chain (Environment -> Memory/Vault -> Fallback) with TTL caching and circuit breakers.
- **RFC 4180 CSV Parsing & Escaping Engine** (`csilk/util/csv.h`):
  - High-performance, RFC 4180-compliant CSV parser and serializer supporting quoted fields, escaped quotes, BOM headers, and streaming records.
- **AsyncOp & Stream Lifetime Model**: Introduced reference-counted asynchronous operation lifecycle (`csilk_async_op_t`) with generation tag and request sequence validation against ABA, and asynchronous timer cleanup on event loop to prevent timer Use-After-Free.
- **HTTP/2 Trailer Support & Exactly-Once Dispatch**: Hardened nghttp2 callback pipeline to strictly distinguish initial request `HEADERS` from trailing `HEADERS` (Trailers), enforce exactly-once application dispatch, handle `RST_STREAM` before dispatch cleanly, and separate passive frame lookups (`csilk_h2_get_stream`) from active stream allocation (`csilk_h2_get_or_create_stream`).
- **HTTP/2 Zero-Copy Header Materialization**: Implemented `map_set_view` allowing zero-copy string views directly into nghttp2 memory buffers during request header ingestion, and single-pass header counting and `nghttp2_nv` response encoding.
- **HTTP/2 Stream Pool Deterministic Reset**: Formalized stream recycling contract with zero-syscall reuse, chunk arena preservation across stream lifecycles, and deterministic struct field resets.
- **Formalized Worker Ownership**: Worker threads own mutable connection and stream state; cross-worker unrefs dispatch back to owning worker event loop; lazy Message Queue initialization uses lock-free Double-Checked Locking (DCLP) with acquire/release memory barriers.
- **Modular CMake Target DAG & Package Export**: Established `csilk_base` as foundation, fully exported `yyjson`, bundled `llhttp`, and `nghttp2` targets, and normalized `pkg-config` `.pc` templates with `-D_GNU_SOURCE`.


### Performance & Memory
- **Per-Request Context Memory Reduction**: Compacted `csilk_ctx_t` layout with 16-bucket chained hash map and compact 4-slot embedded read buffers, reducing per-context memory footprint and improving 0-header throughput by +62.6% (11.35 M req/s).
- **HTTP/2 Stream Allocation Scaling**: High-performance per-connection adaptive hash table delivering 4.47 M stream-cycles/sec pool throughput, 26.2 ns lookup latency for 10 concurrent streams, and 62.8 ns lookup latency for 10,000 concurrent streams.

### Fixed
- **Zero-Parameter Query Binding** (`src/drivers/db/db.c`): Fixed `_csilk_db_run_param_stmt_query` so that parameterless queries (no bind values) now succeed — `bind_ok` is initialized true and the bind loop is guarded against NULL parameter lists — instead of always reporting failure. Added `test_ai_skill` (Agent Skill) and hardened `test_db_pool_concurrent` (absolute temp path, `atomic_fetch_add`, `SQLITE_BUSY` retry backoff).
- **PostgreSQL Prepared Statement Parameter Mapping**: Fixed missing driver implementation of `stmt_prepare` in PostgreSQL driver by implementing automated parameter placeholder rewriting (`?` -> `$N`), explicit SQL statement naming, `PQprepare`/`PQexecPrepared` execution pipeline, and typed parameter serialization.
- **gzip Test Dispatch Weak Symbol Crash**: Removed invalid `response_sent` tracking in `test_gzip` — `_csilk_send_response` is weak and not always invoked directly by gzip middleware.
- **macOS ASAN Test Stability**: Eliminated invalid `mock_client_marker` in `test_gzip` to eliminate exit-time AddressSanitizer crashes on macOS runners.
- **macOS CI Timing Hardening**: Relaxed microsecond timing assertions in `test_ai_trace` and related suites to prevent false CI failures caused by VM scheduling jitter on macOS.
- **Clang-Format 18 CI Alignment**: Formatted all recently added C sources and headers to strictly pass `clang-format-18` verification in GitHub Actions.
- **Connection UAF on Graceful Shutdown (CWE-416)**: In `close_active_clients()`, snapshot `client->next` before calling `csilk_io_close()` to prevent Use-After-Free when the close callback fires synchronously and modifies the active client linked list.

- **Data Race on Client State Read (CWE-362)**: Restructured `_csilk_client_check_recycle()` to only read `client->state` on the owning worker thread. Non-owner threads now dispatch recycle tasks exclusively, eliminating a TSAN-flagged data race on the non-atomic state field.
- **C23 `<stdbool.h>` Compliance**: Removed 4 unnecessary `#include <stdbool.h>` directives from `connection_state.c`, `mvcc_cache.c`, `json.h`, and `mvcc_cache.h`. C23 provides `bool`/`true`/`false` as built-in keywords.
- **Clang-Tidy SPA Fallback Memory**: Replaced heap allocation in `spa_fallback_handler` with arena-managed memory allocation, resolving static analyzer warnings.
- **Rate Limit Table Saturation Fail-Open**: `get_or_create_ip_entry` now returns `NULL` (instead of a shared hash slot) when the 65,536-slot IP table saturates, and `_csilk_rate_limit_local` fails open for it — preventing unrelated IPs from being counted against each other.
- **Exact Retry-After Header**: The local rate limiter no longer emits a hardcoded `Retry-After: 60`; it now reports the actual seconds remaining in the current window (floor 1s). The distributed path keeps the full window as a conservative value since the storage `incr` does not return a TTL.
- **gzip ASAN-Safe Async Coverage Test**: Replaced a raw thread-pool test that kept worker threads alive past `main()` (crashing ASAN's exit-time teardown) with a synchronous drive of the real `_csilk_gzip_work_cb`/`_csilk_gzip_after_work_cb` callbacks via `src/core/internal/gzip_internal.h`; the mock client is no longer a single-byte stack char.

### Test Coverage
- **Total tests**: 227 registered CTest cases (~230 source files), all 225 non-integration unit tests passing locally and in CI.
- **Line coverage**: 69% (12,609/18,281 lines).
- **bounded_buf.c**: 42% → **100%** (new exhaustive `test_bounded_buf`).
- **websocket.c**: 40% → **85%** (new unit edge cases + `test_ws_integration` real-TCP round-trip).
- **gzip.c**: 30% → **68%** (rewritten `test_gzip` covering skip branches + ASAN-safe async path).
- **ratelimit.c**: fail-open saturation branch now covered by a test that truly fills the 65,536-slot table.

## [0.5.3] - 2026-08-26

### Security Fixes

**Critical:**
- **Auth Pipeline Execution (CWE-285)**: Added missing `csilk_next(c)` when authentication succeeded in `csilk_auth_middleware`, preventing request pipeline starvation.
- **Session Key Zeroing (CWE-665)**: Corrected sensitive key zeroing timing to avoid clearing the session key prior to cache retrieval.
- **SQL Injection Defense (CWE-89)**: Added `csilk_db_exec_param()` with parameter escaping across all database drivers.
- **JWT Algorithm Confusion (CWE-327)**: Forced decoding and validation of the JWT header `alg` field against expected server algorithm, preventing `alg: "none"` and RSA/HMAC confusion attacks.
- **WebSocket Frame Integer Overflow (CWE-190, CWE-122)**: Added 64-bit frame payload length validation with 64 MB maximum threshold (`CSILK_WS_MAX_FRAME_PAYLOAD`) and integer overflow prevention.
- **AI Driver Double Free (CWE-415)**: Eliminated duplicate `csilk_json_free()` in `openai.c` error path on invalid URL schemes.

**High:**
- **Base64URL Table Initialization (CWE-20)**: Initialized all 256 entries in `b64_rev_table` to prevent invalid ASCII bytes from decoding as 0 (`'A'`).
- **Open Redirect Protection (CWE-601)**: Hardened `csilk_redirect` against scheme-relative `//` and case-insensitive pseudo-protocol bypasses (`javascript:`, `data:`, `vbscript:`).
- **CSRF Constant-Time Compare (CWE-208, CWE-352)**: Used `CRYPTO_memcmp()` for constant-time CSRF token comparison and set `http_only = 0` so frontend SPA can read the Double Submit cookie.
- **Multipart Binary Upload Safety (CWE-125)**: Replaced `strstr()` with binary-safe `_csilk_memmem()` to support uploads containing `\0` null bytes without boundary truncation.
- **HTTP Response Header CRLF Injection (CWE-113)**: Sanitized header keys and values in `map_set` and `map_add` by stripping `\r` and `\n` to prevent HTTP response splitting.
- **MQ WAL Frame Length Validation (CWE-190, CWE-122)**: Added strict bounds checking (`MQ_WAL_MAX_TOPIC_LEN` 64 KB, `MQ_WAL_MAX_PAYLOAD_LEN` 64 MB) during WAL recovery.

**Medium & Low:**
- **Cookie SameSite Attribute Support (CWE-352)**: Added `csilk_set_cookie_ex()` supporting `SameSite=Strict`, `Lax`, and `None`.
- **WAF Request Body Malicious Pattern Inspection (CWE-693)**: Added inspection of POST JSON and form request bodies for SQLi, XSS, and path traversal patterns.
- **MQ WAL Task Allocation OOM Guard (CWE-476)**: Added NULL checks on `strdup` and `malloc` in `_mq_append_wal()`.
- **Static File Range Header Memory Mutation (CWE-704)**: Removed in-place `*dash = '\0'` mutation of `Range` request header.
- **Static File Traversal Separator Robustness (CWE-22)**: Added support for Windows backslash `\` path separators in `contains_path_traversal()`.
- **gRPC Gateway Dynamic Payload Sizing (CWE-400)**: Replaced fixed 4KB stack buffer with arena-allocated dynamic buffers.
- **URL Percent Decoding Signedness (CWE-20)**: Added explicit `(unsigned char)` casts in `isxdigit()` within `csilk_url_decode()`.
- **Nonce Generation Bit-Shift Bound (CWE-330)**: Bound bit-shift widths to within 32 bits during pseudo-random fallback.
- **Blowfish Endianness Portability**: Explicitly extracted bytes via shift operations in Blowfish `fo()`.

### Added
- **OpenAI Streaming Driver Upgrade** (`src/drivers/ai/openai.c`): Full SSE streaming support (`stream = 1`) with real-time token dispatch (`on_chunk`), streamed `delta.tool_calls` dynamic reassembly across chunks (matching `index`, concatenating chunk arguments, support for pure tool calls and mixed modes), and stream token usage capture (`stream_options: {"include_usage": true}`).
- **Public Cipher API**: Added `csilk_symmetric_encrypt/decrypt` (AES-256-GCM), `csilk_rsa_generate_keypair`, `csilk_rsa_encrypt/decrypt`, `csilk_rsa_sign/verify` in `<csilk/core/cipher.h>` — standalone operations without request context.
- **Public HTTP/2 API** (`csilk/http/h2.h`): Promoted from internal `src/core/http/h2.h` to public `include/csilk/http/h2.h`; now includes `csilk_h2_init_session`, `csilk_h2_process_data`, `csilk_h2_get_or_create_stream`, `csilk_h2_free_streams`, `csilk_h2_remove_stream`, `csilk_h2_send_response`, `csilk_h2_submit_push`.
- **Public Flame Graph API** (`csilk/util/flamegraph.h`): Promoted from internal `src/util/flamegraph.h` to public `include/csilk/util/flamegraph.h`; now includes `csilk_flamegraph_start`, `csilk_flamegraph_stop`, `csilk_flamegraph_is_running`.

### Changed
- **Crypto module refactoring**: Split 711-line `src/crypto/crypto.c` into `crypto.c` (primitives: SHA-256, HMAC, UUID, RNG, nonce, ~297 lines) and `src/crypto/cipher_dispatch.c` (cipher dispatch: AES/RSA/JWT, ~350 lines). Moved `src/crypto/url.c` to `src/core/primitives/url.c` (HTTP parsing utility, not cryptography).
- **Include directory alignment**: All public headers now mirror the src/ module layout. Internal-only headers (`header_map.h`, `query.h`, `lfqueue.h`) remain in `src/` only.
- **Test count**: 211 → 213 (added cipher public API tests: 5 test functions).

### Fixed
- **clang-tidy**: Zero warnings on all changed files. to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.5.2] - 2026-08-23

### Fixed
- **JWT middleware NULL-key path**: `csilk_jwt_middleware(c, NULL)` no longer silently returns without sending a response. Now sends HTTP 500 `Internal Server Error` and aborts the handler chain, matching the behavior of other middlewares (ratelimit, csrf). Added `test_jwt_middleware_null_key` test case.
- **ASAN memory leaks**: Fixed heap leaks in `test_hot_reload_null` (missing `csilk_router_free`), `test_uring_fs` (use-after-free from premature `csilk_io_loop_close`), and `csilk_io_fs_sendfile` segfault on NULL request.
- **Clang build compatibility**: Added forward declarations for test functions defined after `main()` — GCC tolerates this but Clang rejects it.

### Added
- **SSE integration test** (`test_sse_integration`): 7 test cases covering SSE init, send, close, and header validation via live HTTP server.
- **MCP stdio test** (`test_mcp_stdio`): 5 test cases covering JSON-RPC initialize, tools/list, tools/call, unknown method, and missing params via forked child process.
- **Session integration test** (`test_session_integration`): 7 test cases for session start/get/set lifecycle.
- **Admin integration test** (`test_admin_integration`): 11 test cases covering `/admin/stats`, `/admin/`, `/admin/topology`, and 404 paths.
- **Middleware chain integration test** (`test_middleware_chain_integration`): 6 test cases verifying middleware execution order.
- **OpenAPI integration test** (`test_openapi_integration`): 5 test cases for OpenAPI JSON and Swagger UI endpoints.
- **ctx_json unit tests** (`test_ctx_json`): 10 test cases for `csilk_bind_json`, `csilk_bind_json_err`, `csilk_get_cookie`, `csilk_bind_reflect`.
- **JSON mutate edge-case tests**: Added null-idoc and null-mdoc guard cases to `test_json_mutate`.
- **Request ID readiness handler tests**: Added null-safety tests for `csilk_ready_check_handler`.

### Changed
- **Refactored server_lifecycle.c**: Extracted RCU management into `server_rcu.c` (569 lines) and driver injection into `server_driver.c` (59 lines).
- **Added .gcovr config**: Excludes non-testable files (`flamegraph.c`, `redis_storage.c`, `workflow_debug.c`, `uring_vector.c`) from coverage reports.

### Test Coverage
- **Total tests**: 213 (211 unit + 2 integration families)
- **Line coverage**: 66% (11,765/17,773 lines)
- **sse.c**: 22% → 77% (SSE integration test)
- **hot_reload.c**: 5% → 66% (dynamic library reload test)

## [0.5.1] - 2026-08-22

### Added
- **Formal Client Lifetime Verification & Owner Confinement**: Formally verified client lifecycle state machine across 100,000 reuse iterations, proving `client_destroy` executes strictly on the owning worker loop, non-owner threads enqueue generation-tagged recycle tasks (`_csilk_client_recycle_dispatch_cb`), and pending I/O / reference counters never underflow.
- **RCU / EBR Formal Verification & 512-Reader Scaling**: Added formal RCU lifecycle stress suite with 512 concurrent readers (static 256 + dynamic overflow slots) and 10,000 short-lived threads, proving zero dynamic slot leaks, safe TID reuse, and lock-free/wait-free read paths. Serialized router swaps under `config_mutex` for monotonic epoch progression.
- **HTTP/2 Stream Multiplexing Formal Lifecycle**: Formally verified stream multiplexing lifecycle (`stream_new`, `h2_stream_map` lookup/eviction with 16 inline buckets, `free_list` recycling, RST_STREAM, GOAWAY, and async completions) guaranteeing stream callbacks never access recycled contexts.
- **PMU-Guided Micro-Optimizations**: Micro-optimized critical paths (`client_ref`/`client_unref`, `pending_io_inc`/`pending_io_dec`, RCU nesting depth tracking, `g_dispatch_tls_registered` branch caching, and HeaderMap fast bitmask short-circuit), reducing core cycle footprint without compromising correctness.
- **Wait-Free MPSC Queue Hardening**: Added null-safety guards in `csilk_lfq_dequeue()` and automatic worker pool queue initialization, ensuring robust multi-producer dispatching across arbitrary thread topologies.
- **Ordered Teardown Sequence**: Enforced clean teardown order (`server_stop` -> drain active clients -> drain timers -> drain dispatch queues -> join workers -> stop hot reload -> EBR grace period -> destroy router -> close event loop -> free pools). Deferred MQ teardown past worker thread join to prevent async crashes on worker exit.

### Fixed
- **Dispatch Async Cleanup & Loop Draining**: Safely closed `wp->dispatch_async` and drained pending event loop handles during `csilk_server_free()`, preventing dangling handles in default libuv event loop.

## [0.5.0] - 2026-08-22

### Added
- **Hot-Reload Mutual Exclusion & Secure Temp Files**: Added `csilk_mutex_t reload_mutex` in `hot_reload_ctx_t` ensuring filesystem watcher debounce and manual `csilk_dev_hot_reload_trigger()` never race or concurrently mutate reload state. Enforced secure `mkstemp(0600)` with immediate failure reporting, and implemented complete OOM rollback (`dlclose`, `unlink`, `csilk_router_free`).
- **Adaptive io_uring Queue Sizing & Resource Fallback**: Replaced hardcoded 4096-entry ring initialization with adaptive fallback (1024 -> 512 -> 256 -> 128 -> 64) and proportional pool capacity, eliminating `-ENOMEM` errors on constrained container / VM environments (`RLIMIT_MEMLOCK`).
- **6-Tier Unified Memory Ownership Taxonomy**: Defined comprehensive 6-tier memory ownership model (`csilk_ownership_t`: `BORROWED`, `ARENA`, `OWNED`/`HEAP`, `TRANSFER`, `POOL`, `TLS_CACHE`) and stringifier `csilk_ownership_str()` in `<csilk/core/types.h>`. Standardized capacity-aware buffer cleanup and pool reclamation in `_csilk_ctx_cleanup()`, and unified response body memory replacement guards (`_csilk_free_response_body_if_needed()`).
- **3-Tier ABI Architecture & Strict Opaque Encapsulation**: Enforced strict `Public API → Opaque Handle → Internal Implementation` architecture across all 52 public headers under `include/`:
  - Converted `csilk_router_t` into a strictly opaque handle in `<csilk/core/router.h>`, moving `struct csilk_router_s` and trie node structures into `src/core/primitives/router_internal.h`.
  - Decoupled OpenSSL from public headers: `<csilk/core/hash.h>` now defines `csilk_sha1_ctx` and `csilk_sha256_ctx` as 64-bit aligned opaque memory buffers (128 bytes), verified at compile-time via `_Static_assert`.
  - Decoupled Backend I/O handles: removed `csilk/core/sys_io.h` from `<csilk/core/context.h>` and relocated `csilk_get_work_req` to `src/core/ctx/ctx_internal.h`.
- **Asynchronous Context Safety & Generation Tracking**: Added active reference counters (`_csilk_ctx_async_ref_incr` / `_csilk_ctx_async_ref_decr`), monotonically increasing request sequence numbers (`request_seq`), and UUID v4 request tags (`request_id`) to ensure async worker/DB/MQ callbacks cannot touch recycled contexts or cause use-after-free on keep-alive connections.
- **Connection Lifecycle State Machine**: Implemented explicit 9-state connection lifecycle (`csilk_conn_state_t`: `INIT`, `ACCEPTED`, `TLS`, `READING`, `PROCESSING`, `WRITING`, `STREAMING`, `CLOSING`, `CLOSED`) with invariant transition checks (`csilk_conn_set_state`, `csilk_conn_get_state`, `csilk_conn_state_str`), preventing use-after-free, double close, double free, and async write/streaming race conditions.
- **I/O & Sync Abstraction Layer**: Standardized unified, cross-backend `csilk_io_*`, `csilk_thread_*` (`csilk_thread_create`, `csilk_thread_join`, `csilk_thread_self`, `csilk_thread_setaffinity`), and `csilk_barrier_*` (`csilk_barrier_init`, `csilk_barrier_wait`, `csilk_barrier_destroy`) APIs in `<csilk/core/sys_io.h>` and `<csilk/core/sync.h>`.

- **Streaming Backpressure & Watermark Flow Control**: Implemented per-connection outbound queue backpressure across HTTP/1.1 chunked streaming (`csilk_response_write`), SSE (`csilk_sse_send`), and WebSocket (`csilk_ws_send`). Added configurable high water marks (`write_high_water_mark`, default 64KB), low water marks (`write_low_water_mark`, default 16KB), maximum buffer limits (`max_write_buffer_size`, default 16MB), and asynchronous drain callback registration (`csilk_on_drain` / `csilk_set_write_watermarks`).
- **Context Storage Destructor Support**: Added `csilk_set_ex()` with `csilk_destructor_t` callback for RAII cleanup of heap values when context arenas reset. JWT middleware now automatically binds `csilk_json_free` to `jwt_payload`.
- **Typed Zero-Copy Views**: Added `csilk_view_t` (`const char* data; size_t len;`) with explicit borrowed view accessors (`csilk_get_query_view`, `csilk_get_param_view`, `csilk_get_header_view`, `csilk_get_body_view`) distinguishing zero-copy parser buffers from owned NUL-terminated arena strings.
- **JWT Validation Policies & Options**: Added `csilk_jwt_flags_t` (`CSILK_JWT_REQUIRE_EXP`, `CSILK_JWT_REQUIRE_NBF`, `CSILK_JWT_REQUIRE_IAT`), `csilk_jwt_options_t` (algorithm, flags, clock skew leeway), `csilk_jwt_verify_options()`, and `csilk_jwt_middleware_options()` for strict JWT claim enforcement.
- **Arena Calloc & Multi-Tier TLS Caching**: Added `csilk_arena_calloc()` for zero-initialized arena allocations, 3-tier thread-local chunk free lists (4KB, 16KB, 64KB) with `max_total_bytes` constraint, and worker thread exit cleanup (`csilk_arena_flush_free_list`).

- **Crypto driver extensibility**: `csilk_crypto_driver_t` now supports `sha1` (20-byte digest) and `bcrypt_hash` (password hashing) callbacks with internal dispatch wrappers `_csilk_sha1()` and `_csilk_bcrypt_hash()` — drivers can replace the built-in software implementations.
- **`csilk_cond_broadcast()`**: New function in `<csilk/core/sync.h>` for broadcasting all waiters on a condition variable. Bridges the gap between `pthread_cond_broadcast` and libuv (which has no broadcast primitive).
- **Crypto module tests**: Comprehensive property-based tests for SHA-256, HMAC-SHA256, Base64/Base64URL roundtrip, `csilk_crypto_fill_random`, `csilk_crypto_generate_nonce`, and `csilk_url_decode` edge cases in `tests/crypto/test_crypto.c`.

### Changed
- **OpenSSL-Backed Cryptographic Primitives**: Replaced hand-rolled SHA-256 (`csilk_sha256_*`), HMAC-SHA256 (`csilk_hmac_sha256`), and SHA-1 (`csilk_sha1_*`) implementations with system OpenSSL primitives, and re-engineered `bcrypt` to use OpenSSL `RAND_bytes()` / `RAND_priv_bytes()`, constant-time `CRYPTO_memcmp()`, secure memory zeroization via `OPENSSL_cleanse()`, and re-entrant thread-safe cipher state.
- **Portable Release Binary Defaults**: Changed Release build default to portable binaries (without `-march=native`), preventing `SIGILL` crashes on older CPUs, Docker containers, and CI artifacts. Host-native CPU instruction set tuning is now explicitly opt-in via `-DCSILK_ENABLE_NATIVE_ARCH=ON` (enabled automatically in benchmark scripts and CI benchmark workflows).

- **Server Core Pure Abstraction**: Eliminated all direct `uv_*` references from `src/core/server/` (`connection.c`, `server_lifecycle.c`, `server_shutdown.c`, `server_worker.c`), replacing them with `csilk_io_*` and `csilk_thread_*`/`csilk_barrier_*`.


- **io_uring Architecture Streamlining**: Eliminated parallel duplicate server state machines (`uring_server.c`, `uring_connection.c`, `uring_event_loop.c`), consolidated the driver under `src/core/uring/uring_io.c`, and unified single-track server lifecycle execution across backends.
- **Router Prefix Trie Architecture & Rollback**: Aligned router documentation to reflect segment-based prefix trie architecture and fixed wildcard parameter backtracking on method mismatch or handler failure.
- **Handler Chain Boundary Safety**: Added explicit `handler_count` check in `csilk_next()` to guard against corrupted or unterminated handler arrays.
- **Thread Confinement & Dispatch**: Explicitly documented worker-local `active_clients` confinement; cross-thread work must use `csilk_dispatch()`.
- **Barrier lifecycle**: `uv_barrier_t` in `src/core/server/server_lifecycle.c` is now heap-allocated (`calloc`) to prevent use-after-free when worker threads outlive the stack-local barrier. `uv_barrier_init` return value is now checked.
- **Threading abstraction**: `src/core/uring/uring_thread_pool.c` replaced raw `pthread_mutex_t`/`pthread_cond_t` with `csilk_mutex_t`/`csilk_cond_t` from `<csilk/core/sync.h>` for cross-backend consistency.
- **Header hygiene**: Removed `messaging/mq_internal.h` transitively included via `include/csilk/core/internal.h`. Files needing `_csilk_mq_new`/`_csilk_mq_free` now include `messaging/mq_internal.h` explicitly.
- **Code cleanup**: Standardized `nullptr` → `NULL` across 1200+ occurrences for C23 consistency. Fixed `-Wcomment` (connection.c), `-Wformat` (qdrant.c, workflow_dsl.c), and `-Wformat` (session.c strdup null check).

### Fixed
- **Owned Event Loop Cleanup in csilk_server_free**: Added `csilk_io_loop_close` and memory release for `server->loop` when `server->loop_owned` is true, eliminating io_uring file descriptor leaks across rapid server instantiations.
- **Multi-Worker Sendfile & Hook Synchronization**: Synchronized multi-worker sendfile operations using `CSILK_HOOK_SERVER_START` and added timeout / retry policies preventing deadlocks during multi-worker socket binding.
- **io_uring Backend Cancellation & Listen Socket Safety**: Fixed `csilk_io_timer_stop()` using targeted `io_uring_prep_cancel64` with pointer and generation tagging instead of broad cancellation, preventing timer stops from inadvertently cancelling server listening socket SQEs.
- **io_uring Async & Signal Poll Notification Reliability**: Added `read() > 0` validation for `URING_OP_POLL_ASYNC` and `URING_OP_POLL_SIGNAL` before firing callbacks to prevent spurious executions.
- **Dual-Backend Build & Field Isolation**: Isolated io_uring-specific handle fields (`generation`, `fd`) in `src/core/server/connection.c` under `#ifdef CSILK_USE_URING`, and introduced portable `reject_connection()` helper ensuring clean compilation and 100% test pass rate across both libuv and io_uring backends.
- **Router Match Debug Logging Safety**: Added defensive null check for `mh` in `csilk_router_match_ctx()` log statement, eliminating `clang-analyzer-core.NullDereference` during `clang-tidy` checks.
- **Multi-Worker Startup Barrier Deadlock**: Eliminated infinite hangs and deadlocks during multi-worker initialization when worker allocations (`worker_data_t`) or thread creations (`csilk_thread_create`) fail midway, compensating the barrier count for unspawned workers and performing clean graceful aborts.
- **Dynamic TCP Read Buffers**: Expanded `read_buffers` dynamically (doubling initial 16 slots) to prevent data dropping when a request requires >16 TCP reads.
- **Atomic Max Connections**: Converted `max_connections` check to atomic CAS reservation (`_csilk_server_try_acquire_connection`) and rollback to eliminate high-concurrency TOCTOU race conditions.
- **JWT Memory Leak**: Bound automatic destructor via `csilk_set_ex()` to free cJSON payload heap allocations on context reset.
- **uv_barrier_t UAF**: Fixed use-after-free in multi-worker server startup where a stack-allocated `uv_barrier_t` was destroyed by the main thread while worker threads still held its address. Barrier is now heap-allocated and freed after all workers join.
- **internal.h MQ leak**: Removed `#include "messaging/mq_internal.h"` from `include/csilk/core/internal.h` to stop transitively exposing MQ internals (e.g., `csilk_mq_t`) to every file including the umbrella header.



## [0.4.0] - 2026-08-13

### Changed
- **Directory structure reorganization**: Moved `base64.c`, `sha1.c`, `url.c`, `uuid.c`, `crypto.c` (formerly `utils.c`) from `src/core/server/` into new `src/crypto/` module; moved `bcrypt.c` and `blowfish_sboxes.h` into `src/crypto/` (merged `src/security/`); moved `admin.c` from `src/core/config/` to `src/app/`; reorganized tests from `tests/data/` into `tests/security/` and `tests/drivers/db/`; removed redundant `include/csilk/core/admin.h` re-export wrapper; removed `CSILK_DATA_SOURCES` CMake variable (inlined into `CSILK_DRIVER_SOURCES`).

### Added
- **Embedded SIMD Vector Index Engine**: 32-byte aligned AVX2 SIMD distance kernels (`csilk_simd_vector_cosine`, `csilk_simd_vector_l2`, `csilk_simd_vector_dot`) and multi-layer HNSW skip-graph index engine (`csilk_hnsw_index_t`) supporting $O(\log N)$ ANN vector similarity search (`csilk_vector_db_new_embedded`).
- **eBPF XDP Dynamic WAF & OTLP APM Dashboard**: BPF-Map hot-reloading dynamic WAF rule engine (`csilk_xdp_waf_add_ip_rule`), W3C trace context middleware with 2048-span ring buffer (`csilk_otlp_tracer_start_span`), and single-page embedded Web APM Dashboard (`share/csilk/apm_ui.html`, `/admin/apm`).

### Security
- **Sensitive buffer zeroing**: Zero sensitive buffers after use in csrf, jwt, session, and websocket modules to prevent data leakage.
- **JWT integer overflow guards**: Add overflow protection to base64 length calculations in JWT parsing.

### Fixed
- **bcrypt verify failure on empty passwords**: Fixed three bugs in the bcrypt implementation that caused `csilk_bcrypt_verify` to always return -1 for empty passwords: (1) `CSILK_BCRYPT_CIPHER_OUT` was 23 instead of 24 — 24 bytes encode to 32 base64 chars, but verify read only 31, dropping the last byte; (2) `datal`/`datar` were not zero-initialized before the Eksblowfish P-array keying loop (Step 2), causing salt to XOR against stack garbage for empty passwords; (3) `pwd_buf` was not `memset`-zeroed before `memcpy`, leaving uninitialized memory when `len == 0`. Updated `CSILK_BCRYPT_HASH_LEN` from 61 to 62 to match the corrected hash format (`$2a$XX$` + 22 salt + 32 checksum + NUL).
- **clang-tidy false positive**: Suppress `clang-analyzer-core.uninitialized.Assign` on `XL ^= p[i]` in `blowfish_encipher` — the analyzer cannot trace through the array-pointer parameter; the code is correct.
- **Compile warnings**: Fix `-Wcomment` (invalid `/*` inside block comment in connection.c), `-Wformat` in qdrant.c (use `%lld` for `int64_t`) and workflow_dsl.c (remove dead NULL arg from snprintf), apply clang-format to bcrypt signatures in crypto.h and crypto_dispatch.h.
- **Python wheel bundling**: Remove nested `csilk/` subdirectory path in `setup.py`; add `if(NOT DEFINED)` guards in CMakeLists.txt so `-D` values from setuptools are preserved.
- **macOS rpath**: Set `@loader_path` on shared library rpath for delocate-wheel compatibility.
- **Route macro safety**: Wrap route macros in `do { } while(0)` for safe use in control flow statements.
- **CI compatibility**: Bump upload/download-artifact to v6 for Node 24 support, skip FlameGraph upload when no samples collected, fix benchmark-results upload path.
- **macOS compatibility**: Add portable `explicit_bzero` shim for macOS builds.

### Changed
- **Include guards modernized**: Replace `#ifndef`/`#define` include guards with `#pragma once` across all 38 public headers.
- **API documentation**: Add Doxygen documentation to undocumented public API functions in middleware, server, and group headers.
- **tag-release.sh**: Extend to cover all version locations — `src/` `.c` `@version`, `python/csilk/_version.py`, `cmake/ports/csilk/vcpkg.json`, `vX.Y.Z+` doc headers, `| Version: X.Y.Z` metadata, ASCII diagram versions, and `version: X.Y.Z` code-block references.

## [0.3.0] - 2026-06-27

### Added
- **io_uring backend (Linux-only, optional)**: Full event loop, accept, read, write, and timer implementation using `CSILK_USE_URING=ON` at build time. Square-submission-polling (SQPOLL) with automatic fallback. Per-worker thread pools with lock-free dispatch queue. All 122 tests pass.
- **Documentation**: Updated all docs (architecture, build guide, test guide, deployment, performance tuning, troubleshooting, design) with comprehensive io_uring backend coverage.
- **Zero-copy HTTP Parsing** — Integrated C23-style string views (`csilk_str_view_t`) for HTTP headers, URLs, and bodies, referencing network receive buffers directly to eliminate heap malloc/free churn.
- **Deep struct freeing** — Added `csilk_struct_free_reflect` to recursively free nested struct pointers inside the reflection engine.
- **Static cyclic reference detection** — Added compile/startup-time DFS graph cycle-finding algorithm to validate registered reflection types and prevent recursion stack overflows.
- **Fuzz testing in CI**: Re-enabled fuzz testing job (clang-19 expected available on Ubuntu 24.04 by June 2026).
- **Extended test coverage**: WAF (4→9), Session (5→8), Recovery (1→4), CSRF (3→7), Workflow Lifecycle (1→3).
- **Zero-copy chunked write**: `_csilk_send_data_owned()` eliminates double-allocation/copy in chunked transfer encoding path.
- **ABI opaque type conversion**: Moved internal struct definitions (`csilk_ctx_s`, `csilk_server_s`) from `include/csilk/core/` to `src/core/`. All non-framework code now accesses context state exclusively through the public accessor API.
- **Deferred cleanup API** (`csilk_ctx_defer` / `csilk_ctx_defer_free`): Panic-safe resource management. When `csilk_panic()` sets `panicked=1`, deferred callbacks run in LIFO order to release heap allocations, file descriptors, and mutex locks before the recovery middleware sends a 500 response.
- **SIMD-accelerated router**: AVX2 path matching on x86_64 and ARM NEON on aarch64. CMake auto-detection with `-mavx2` flag.
- **Lock-free per-worker connection pool**: Replaced mutex-based pool with per-worker lock-free pool for multi-core scaling.
- **macOS 14 ARM64 CI support**: Re-enabled macOS in CI matrix with `fdatasync`→`fsync` and `SOCK_NONBLOCK` fallback.
- **Real-time CPU flame graph**: Backtrace sampling and flame graph rendering in admin dashboard.
- **TypeScript/Python SDK generation**: Auto-generate API clients from OpenAPI spec.
- **Dynamic AI tool discovery**: MCP-like tool discovery API for agentic workflows.
- **Constant-time JWT signature comparison**: Replaced `strcmp` with constant-time comparison.
- **Python scaffold tool**: Rewrote `csilkskel` from C to interactive Python tool.
- **Hot reload support**: `csilk_server_set_router` for runtime router replacement.
- **HTTP/2 Phase 1 — Session scaffolding**: TLS ALPN negotiation (`h2` vs
  `http/1.1`), nghttp2 session initialisation, `csilk_h2.h` public API with
  `csilk_h2_init_session`, `csilk_h2_process_data`, `csilk_h2_get_or_create_stream`,
  `csilk_h2_free_streams`, and `send_callback` for frame serialisation.
- **HTTP/2 Phase 2 — Request dispatch and response**: Extracted
  `_csilk_dispatch_request` for unified routing across HTTP/1.1 and HTTP/2.
  Implemented nghttp2 callbacks (`on_header_callback` for pseudo-header + regular
  header parsing, `on_frame_recv_callback` for dispatch on END_STREAM,
  `on_data_chunk_recv_callback` for body accumulation, `on_stream_close_callback`
  for context cleanup). Added `csilk_h2_send_response` with
  `body_read_callback` data provider for streaming response bodies.
- **`test_h2` test suite**: Registered in `cmake/tests.cmake`.
- **C23 language standard**: Upgraded from C11 to C23 (`CMAKE_C_STANDARD 23`).
  Converted `#define` constants to `static constexpr` for type-safe compile-time
  values. Removed 6 `#include <stdbool.h>` lines (now a C23 keyword).
- **Form URL-encoded Parser**: Added `csilk_parse_form_urlencoded()` and `csilk_get_form_field()` for `application/x-www-form-urlencoded` body parsing (P5-1).
- **Session Support**: Cookie-based in-memory session management with `csilk_session_init/start/set/get/destroy` API (P5-2).
- **HTTP Range Requests**: Static file middleware now supports `Range` header with 206 Partial Content responses (P5-3).
- **Request Validation Middleware**: `csilk_validate()` with REQUIRED/INT/STRING/EMAIL flags and min/max range validation (P5-4).
- **Connection Object Pool**: Reuses `csilk_client_t` objects via free list to reduce allocation overhead (P3-5).
- **URL Decoding**: Implemented `csilk_url_decode()` for percent-decoding query parameters.
- **SHA1/Base64 Known-Answer Tests**: 14 test cases covering RFC 3174 and RFC 4648 vectors.
- **WebSocket Integration Test**: Verified 101 Switching Protocols + `Sec-WebSocket-Accept` header.
- **Streaming Response Integration Test**: Verified chunked encoding with `csilk_response_write/end`.
- **Redirect Tests**: Enhanced with `csilk_redirect_simple`, 301/302/307 status codes, null-safety edge cases.

### Changed
- **Atomic builtins standardization** — Replaced all legacy compiler-dependent GCC `__sync_*` atomics with standard C11 `<stdatomic.h>` APIs.
- **Multi-worker loop safety** — Removed hardcoded `uv_default_loop()` reference, dynamically resolving the active worker thread's event loop to prevent multi-worker data races.
- **HTTPS read path optimization** — SSL read buffers are now allocated from the connection arena instead of the stack, keeping decrypted data safe for zero-copy string views.
- **Arena safety**: Added overflow guards and zero-size sentinel handling in `csilk_arena_alloc`.
- **Middleware middleware**: Added WAF (Web Application Firewall) to 15 built-in middleware.
- **Admin storage limit test**: Fixed `test_admin` storage overflow to store non-null values.
- **`_csilk_trigger_hooks`**: Made non-static and declared in `server_internal.h`
  so the H2 module can fire lifecycle hooks.
- **`pool_put`**: Now calls `csilk_h2_free_streams` to clean up any H2 stream
  contexts before returning the client to the free pool.
- **Version bumped**: 0.2.5 → 0.3.0 across all 18 version references.
- **Constants migrated**: `CSILK_DEFAULT_*` (5), `CSILK_MAX_PARAMS`,
  `CSILK_MAX_STORAGE`, `CSILK_MAX_CHILDREN`, `MAX_REG_STRUCTS`, `MAX_IP_ENTRIES`,
  `WINDOW_SIZE` converted to `static constexpr` and moved to appropriate headers.
- **Connection Pool**: Pool size of 32 clients; pool drained in `csilk_server_free`.
- **Streaming Response**: `csilk_response_write/end` now sets `is_async` flag to prevent double-write; chunked headers respect client `Connection: close` header.
- **Static Middleware**: Added `Accept-Ranges: bytes` header on all static responses.
- **Streaming Cleanup**: Terminal chunk write callback closes connection instead of leaving cleanup to timer (fixes use-after-free).
- **Header Location**: `context_internal.h` moved from `src/core/` to `include/`; `src/core` include path removed from CMakeLists.txt.
- **Doxygen Documentation**: Completed full Doxygen comments across all 37 source/header files with `@brief`, `@param`, `@return`, `@note` annotations.

### Fixed
- **io_uring SQE starvation**: `csilk_client_write` could silently drop responses when the io_uring Submission Queue ring was full. Added retry loop with backoff.
- **Stale keep_alive in on_write_done**: llhttp 9.3.1 clears `F_CONNECTION_CLOSE` after `on_message_complete` returns, causing `llhttp_should_keep_alive()` in write-completion callbacks to return the wrong value. Cached the decision in `client->keep_alive` when it's computed in `_csilk_send_response`.
- **Zero-copy form body parsing**: Fixed `csilk_parse_form_urlencoded` to use explicit body length (`csilk_arena_strndup` instead of `csilk_arena_strdup`) when zero-copy HTTP body references llhttp's TCP buffer which is not null-terminated at the body boundary.
- **ASan leaks**: Resolved memory leaks in new tests and Doxyfile generation.
- **macOS compatibility**: `fdatasync` → `fsync`, `SOCK_NONBLOCK` handling.
- **CI ASan suppression**: Added suppression for macOS false positives.
- **Arena TLS free list leak**: Added `csilk_arena_flush_free_list()` called on server free to prevent ASAN-detected leaks when server runs on a non-main thread.
- **MQ realloc overflow**: Added integer overflow guards and NULL checks in monitor array, global middleware array, and per-topic handler array growth paths.
- **SQL injection in `csilk_db_query_param_json`**: Added standard SQL single-quote doubling escaping.
- **HTTP parser memory leaks**: `on_url` max URL exceeded, `on_header_value` max size exceeded / buffer grow failure now free `current_url`, `current_header_field`, and `current_header_value`.
- **app.c server leak on error**: `csilk_server_new(NULL)` succeeds when `csilk_router_new()` fails; added `csilk_server_free()` in failure path.
- **hot_reload.c resource leak**: `dlclose`/`FreeLibrary` not called when `dlsym`/`GetProcAddress` or init function fails.
- **WAF null context segfault**: `csilk_waf_middleware(nullptr)` crashed on unblocked path calling `csilk_next(nullptr)`.
- **4 const-qualifier warnings**: `bounded_buf.c` return type and `static.c` C23 `strchr` overload.
- **GCC builtin atomics**: `perm.c` `__sync_val_compare_and_swap` → C11 `atomic_compare_exchange_strong`.
- Fixed `csilk_parse_form_urlencoded` Content-Type check logic (strict `application/x-www-form-urlencoded` check).
- Fixed memory leak in static middleware: `body_is_managed = 1` for full file buffer ensures cleanup.
- Fixed `csilk_ctx_cleanup` + timer interaction in streaming response lifecycle.
- Fixed 3 `csilK_` typos in server.c (pool_get/pool_put parameter types) and session.c (typedef).

## [0.2.5] - 2026-05-29

### Fixed
- **Client pool data race in multi-worker mode**: `pool_get`/`pool_put` accessed
  `client_pool` and `client_pool_count` without synchronization. In multi-worker
  mode, `on_new_connection` runs on any event loop thread, causing two threads
  to acquire the same client object. This triggered a libuv assertion crash:
  `uv_accept: Assertion 'server->loop == client->loop' failed`.
  Added `pool_mutex` to protect all pool operations.

## [0.2.4] - 2026-05-28

### Added
- **Redis Database Driver**: New `src/drivers/redis.c` driver using hiredis.
  Supports connection pooling with password auth and DB index selection.
  Maps Redis reply types to tabular results: GET→1-row, HGETALL→field/value
  pairs, KEYS/LRANGE→N-row flat arrays. Transactions via MULTI/EXEC/DISCARD.

## [0.2.3] - 2026-05-28

### Added
- **Unified Admin Dashboard**: Web-based real-time monitoring dashboard at `/admin` with
  HTTP metrics, workflow execution graphs, MQ queue status, DB pool telemetry, AI model
  call tracking, and process metrics. Serves `admin_ui.html` SPA with WebSocket live events.
- **MongoDB Database Driver**: New `src/drivers/mongodb.c` driver using libmongoc.
  Supports connection pooling and unified DB query interface.
- **MQ Message Status Monitoring**: Real-time MQ events, depth tracking, and JSON stats
  endpoint for admin dashboard integration.
- **Global AI Telemetry**: `src/ai/ai.c` now tracks model calls, token counts, and latency
  for admin dashboard consumption.
- **Global DB Telemetry**: `src/data/db.c` tracks pool size, active connections, and
  query latency across all database drivers.

### Fixed
- **test_workflow_monitor SEGFAULT**: Fixed heap-buffer-overflow caused by
  `calloc(1, 1024)` — `csilk_ctx_t` is 2944 bytes, allocated buffer was too
  small. Under ASan this triggered a SEGFAULT on every CI run.
- **scaffold `csilk_perm_auto_middleware_passthrough`**: Replaced with
  existing `csilk_perm_auto_middleware` — the former never existed,
  causing compile failure in core API + perm mode.
- **MQ recovery regression**: Fixed message queue recovery after connection drop.
- **Admin struct privacy**: Resolved incomplete type for `csilk_ctx_t` in admin module.
- **Mermaid syntax**: Fixed workflow Mermaid visualization for version 10+ quoting.
- **test_timeout flakiness**: Fixed port conflict by adding server readiness sync.

### Changed
- **Header relocation**: `workflow_wal.h` moved from `src/app/` to
  `include/csilk/app/` to keep all headers under `include/`.
- **Admin scaffold**: `csilkskel` now includes admin dashboard setup by default.
- **Version bumped**: 0.2.1 → 0.2.3

## [0.2.2] - 2026-05-27

### Added
- **Symmetric/Asymmetric Cipher Driver**: New `csilk_cipher_driver_t` interface
  with AES-256-GCM encrypt/decrypt, RSA-2048 key generation, RSA-OAEP
  encrypt/decrypt, and RSA-PSS sign/verify. Includes a default OpenSSL EVP
  implementation (`src/crypto/cipher.c`). Pluggable via
  `csilk_server_set_cipher_driver()` — pass NULL to restore defaults.
- **Cipher Tests**: 8 test cases covering symmetric roundtrip, wrong tag
  rejection, bad key rejection, asymmetric roundtrip, sign/verify, custom
  driver plugin, custom keygen, and NULL context fallback.

### Changed
- **`csilk_ctx_t`**: Added `cipher_driver` field for per-request cipher access.
- **Project structure**: Added `src/crypto/` and `include/csilk/drivers/cipher.h`.

## [0.2.1] - 2026-05-25

### Added
- **Form URL-encoded Parser**: Added `csilk_parse_form_urlencoded()` and `csilk_get_form_field()` for `application/x-www-form-urlencoded` body parsing (P5-1).
- **Session Support**: Cookie-based in-memory session management with `csilk_session_init/start/set/get/destroy` API (P5-2).
- **HTTP Range Requests**: Static file middleware now supports `Range` header with 206 Partial Content responses (P5-3).
- **Request Validation Middleware**: `csilk_validate()` with REQUIRED/INT/STRING/EMAIL flags and min/max range validation (P5-4).
- **Connection Object Pool**: Reuses `csilk_client_t` objects via free list to reduce allocation overhead (P3-5).
- **URL Decoding**: Implemented `csilk_url_decode()` for percent-decoding query parameters.
- **SHA1/Base64 Known-Answer Tests**: 14 test cases covering RFC 3174 and RFC 4648 vectors.
- **WebSocket Integration Test**: Verified 101 Switching Protocols + `Sec-WebSocket-Accept` header.
- **Streaming Response Integration Test**: Verified chunked encoding with `csilk_response_write/end`.
- **Redirect Tests**: Enhanced with `csilk_redirect_simple`, 301/302/307 status codes, null-safety edge cases.

### Changed
- **Connection Pool**: Pool size of 32 clients; pool drained in `csilk_server_free`.
- **Streaming Response**: `csilk_response_write/end` now sets `is_async` flag to prevent double-write; chunked headers respect client `Connection: close` header.
- **Static Middleware**: Added `Accept-Ranges: bytes` header on all static responses.
- **Streaming Cleanup**: Terminal chunk write callback closes connection instead of leaving cleanup to timer (fixes use-after-free).
- **Header Location**: `context_internal.h` moved from `src/core/` to `include/`; `src/core` include path removed from CMakeLists.txt.
- **Doxygen Documentation**: Completed full Doxygen comments across all 37 source/header files with `@brief`, `@param`, `@return`, `@note` annotations.

### Fixed
- Fixed `csilk_parse_form_urlencoded` Content-Type check logic (strict `application/x-www-form-urlencoded` check).
- Fixed memory leak in static middleware: `body_is_managed = 1` for full file buffer ensures cleanup.
- Fixed `csilk_ctx_cleanup` + timer interaction in streaming response lifecycle.
- Fixed 3 `csilK_` typos in server.c (pool_get/pool_put parameter types) and session.c (typedef).

## [0.2.0] - 2026-05-23

## [0.1.0] - 2026-05-15

### Added
- Initial release with core routing, middleware, and server implementation.
- Support for JSON (cJSON), WebSocket, and YAML configuration.
- Built-in middleware: Logger, Recovery, Auth, CORS, CSRF, Rate Limiting, Static Files.
- Comprehensive Doxygen documentation.
