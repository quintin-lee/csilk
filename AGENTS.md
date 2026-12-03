# Repository Guidelines — csilk

A lightweight HTTP web framework written in C23, delivering **P99 latency ≤ 5 ms under 10K QPS** on commodity hardware. Built on libuv (default) or io_uring (Linux-only opt-in), llhttp, nghttp2, and yyjson.

## Project Overview

- **Purpose**: Production-grade, embeddable HTTP framework for C services — web server, API gateway, proxy, and embedded service host. Designed for high concurrency (lock-free per-worker connection pool, ~200K QPS linear scaling on 16 cores), low memory footprint (< 2 MB RSS per 10K keep-alive connections), and hot-reloadable routers.
- **Language**: C23 (`CMAKE_C_STANDARD 23`). `static constexpr`, `nullptr`, and `bool` are built in — do not include `<stdbool.h>`.
- **Compilers**: GCC 13+ (coverage/Ubuntu target) or Clang 19+ (default CI/fuzzing). **Apple Clang and MSVC are not supported** (missing C23 `constexpr` and POSIX APIs).
- **Operating systems**: Linux (Ubuntu 24.04 primary CI). macOS is single-worker only (`pthread_barrier_t` is unavailable for multi-worker builds). Windows is not planned; musl/Alpine is untested.

## Architecture & Data Flow

### Request lifecycle

```
TCP/SSL accept → worker loop receives event (libuv/io_uring)
  → csilk_client_t allocated from per-worker lock-free pool
  → SSL read into arena-allocated buffer (zero-copy string views)
  → llhttp parser fills csilk_str_view_t for URL/headers/body
  → router trie lookup (AVX2/NEON SIMD accelerated, ~50 ns/lookup)
  → middleware chain executes in registration order:
      recovery → logger → auth/JWT → CORS → ratelimit → CSRF → waf → ...
  → handler invoked via csilk_next() callback chain
  → response built in arena; streaming via watermarked queues (backpressure at 64 KB high / 16 KB low)
  → connection returns to pool (keep-alive) or closed (generation-tagged recycle)
```

### Key structs

| Struct | Location | Role |
|---|---|---|
| `csilk_server_t` | `include/csilk/core/server/server.h` + opaque impl | Server state: workers, config, router epoch, loops |
| `csilk_ctx_t` | `include/csilk/core/ctx/context.h` + opaque impl | Per-request arena, headers, body views, storage, defer chain |
| `csilk_client_t` | `src/runtime/server/connection_state.c`, `src/http/server/connection_{close,io,pool,timer}.c` | Connection lifecycle: state machine (INIT→ACCEPTED→TLS→READING→PROCESSING→WRITING→STREAMING→CLOSING→CLOSED), generation tag, pending I/O counters |
| `csilk_router_t` | `include/csilk/core/router.h` + opaque impl | Segment-prefix trie with RCU/swappable readers |
| `csilk_app_t` | `include/csilk/app/app.h` | High-level app builder (hooks, groups, middleware registration) |
| `csilk_mq_t` | `include/csilk/messaging/mq.h` | Asynchronous thread-safe message queue with PubSub and WAL |
| `csilk_vector_db_t` | `contrib/vector/include/csilk/drivers/vector.h` | HNSW skip-graph vector index engine |
| `csilk_db_stmt_t` | `include/csilk/drivers/db.h` | Native prepared statement with typed parameter bindings |
| `csilk_migration_t` | `include/csilk/drivers/db/migration.h` | Flyway-style database migration engine with distributed locks |
| `csilk_ai_trace_t` | `contrib/ai/include/csilk/drivers/ai.h` | End-to-end AI latency, token throughput, and tool span tracing |
| `csilk_ai_react_loop_t` | `contrib/workflow/include/csilk/workflow/workflow.h` | Multi-step tool-calling ReAct agent execution loop |
| `csilk_ai_skill_t` | `contrib/workflow/include/csilk/drivers/ai/skill.h` | Agent Skill abstraction (L1/L2/L3 progressive disclosure); LOCAL via bounded fork/execvpe, REMOTE via `csilk_mq` |
| `csilk_tool_registry_t` | `contrib/ai/include/csilk/drivers/ai/tool_registry.h` | Centralized tool definition, schema generation & dispatch |
| `csilk_mcp_stdio_pool_t` | `contrib/mcp/include/csilk/protocols/mcp.h` | Reusable Model Context Protocol stdio client process pool |
| `csilk_secret_provider_t` | `include/csilk/core/secret.h` | Tiered cloud-native secret provider with circuit breakers |

### Concurrency model

- **Worker threads** (one per CPU core by default) each own a libuv/io_uring event loop.
- `wp->active_clients` is strictly single-thread-confined to the owning worker. Cross-worker operations must use `csilk_dispatch(ctx, cb, arg)`.
- Client recycling uses generation tags (`_csilk_client_recycle_dispatch_cb`); destruction verifies `client->generation == gen && client->state == CSILK_CONN_CLOSING` to prevent ABA/UAF.
- Teardown of `csilk_mq_t` and per-server optional subsystems (`session`, `ws_room`, `otlp_trace`, `h3`, etc.) runs via registered `_csilk_server_register_teardown()` LIFO hooks **after** all worker threads are joined.

### Arena allocation model

- Per-request arena (`csilk_ctx_t` owns it) with ~3 CPU instructions per allocation.
- `csilk_arena_alloc()` — zero-overhead, uninitialized. For zeroed memory use `csilk_arena_calloc()`.
- Multi-tier chunk free list: 4 KB / 16 KB / 64 KB tiers with a `max_total_bytes` cap.
- Reset cost ≤ 5 ns. Free-list flushed on worker exit via `_csilk_arena_flush_free_list()`.
- Heap objects bound to arena lifetime via `csilk_set_ex(c, key, ptr, destructor)`.

### Middleware chain & ordering

Middleware is a linked function list executed in registration order. Each receives `csilk_ctx_t *c` and calls `csilk_next(c)` to delegate. A middleware that sends a response directly must NOT call `csilk_next()`. The recovery middleware wraps the entire chain in a `csilk_panic()` → deferred-cleanup (LIFO) → 500 path. Common ordering:

```c
csilk_app_t *app = csilk_app_new();
csilk_use(app, csilk_recovery_middleware());     // outermost: catches panics
csilk_use(app, csilk_logger_middleware());
csilk_use(app, csilk_jwt_middleware(secret));
csilk_use(app, csilk_cors_middleware(...));
csilk_use(app, csilk_ratelimit_middleware(...));
csilk_use(app, csilk_csrf_middleware(...));
csilk_use(app, csilk_waf_middleware(...));
// handler-specific middleware here
csilk_get(app, "/api/echo", echo_handler);
```

### Router & RCU

The router is a segment-prefix trie. Swaps are serialized under `server->config_mutex`, ensuring strictly monotonic `global_epoch` advancement. Readers (`csilk_server_router_acquire` / `release`) are 100% wait-free — no lock is held during lookup. EBR grace periods ensure concurrent readers finish before retired trie nodes are freed.

### Streaming backpressure

`csilk_response_write()`, `csilk_sse_send()`, and `csilk_ws_send()` enforce per-connection watermarks:

- Return `0` → high watermark (`write_high_water_mark`, default 64 KB) reached: pause the producer, resume on `csilk_on_drain()`.
- Return `-1` → queue overflow or error.

## Module Layout & Dependencies

Web Core consists of 4 always-built layered libraries (`csilk_base`, `csilk_runtime`, `csilk_http`, `csilk_app`) with zero SQLite3/libcurl linkage. Optional domain modules (`CSILK_ENABLE_*`, enabled together by `-DCSILK_BUILD_STABLE=ON`) depend strictly downward and must not reference Web Core upward; integrations register through runtime registries (`obs_registry.h` / `ext_registry.h`) instead of `#ifdef` upward calls. Extracted packages live under `contrib/` and attach via `plugin_spi.h` / `h3_spi.h`.

### Dependency graph

Arrows point from dependent → dependency (`A ──→ B` means A links against B).

```
# Web Core (T1 core — always built; 4 physical layer libraries)
app           ──→ { http, runtime, base }
http          ──→ { runtime, base, llhttp, nghttp2, openssl, zlib }
runtime       ──→ { base, openssl, yaml, {libuv|liburing}, threads, m }
base          ──→ { yyjson, openssl, threads, {libuv|liburing}, m }

# Optional domain modules (T2 "supported"; OFF by default, ON via CSILK_BUILD_STABLE=ON)
observability  ──→ { app, http, runtime, base, threads }
middleware     ──→ { app, http, runtime, base, threads }
openapi        ──→ { app, http, runtime, base, threads }
mq             ──→ { http, runtime, base, {libuv} }
db             ──→ { http, runtime, base, sqlite3, optional pq/mysql/hiredis/mongoc }
umbrella       ──→ { Web Core + all enabled CSILK_ENABLE_* modules }

# Standalone contrib/ packages (built against an installed csilk + plugin_spi.h / h3_spi.h)
vector        ──→ { csilk::base, csilk::runtime, curl, m }
raft          ──→ { csilk::base, csilk::runtime, threads, m }
grpc          ──→ { csilk::base, csilk::runtime, csilk::http }
permission    ──→ { csilk::base, csilk::runtime, csilk::http }
http3         ──→ { csilk::base, csilk::runtime, csilk::http, ngtcp2, nghttp3, openssl }
ai            ──→ { csilk::base, csilk::runtime, csilk::http, curl }
workflow      ──→ { csilk::http, csilk::app, csilk_ai, csilk_vector, csilk_raft, yaml }
mcp           ──→ { csilk::http, csilk::app, csilk_ai, csilk_workflow, curl }
wasm          ──→ { csilk::base, csilk::runtime, csilk::app, optional WAMR }
db-drivers    ──→ bundled optional DB driver package (see contrib/db-drivers/README.md)
```

### Module manifest (single source of truth)

`cmake/modules.manifest` enumerates the 4 Web Core layers (`core`) and the 5 optional domain modules (`supported`) as 12 pipe-separated columns: option, target, alias, `.pc`, `CSILK_HAS_*` guard, umbrella header, source list, `tier`, then four policy thresholds — `ext_runtime` (`none|curl|db|ngtcp2|wamr|mixed`), `api_budget` (max exported `csilk_*` symbols), `coupling_max` (max distinct optional modules included), and `test_ratio_floor` (min tests/src LOC ratio). `cmake/manifest.cmake` parses it into CMake lists; `cmake/install.cmake` derives generated `.pc` files and `CSILK_HAS_*` CFLAGS from it; `scripts/check_tier_gates.sh` measures actual values against the thresholds (core layers use `n/a|0|0|0.00` and are exempt). These are enforced budgets, not snapshots — raising one requires an intentional, reviewed change. Adding/removing a module means editing the manifest first, then running `scripts/check_module_manifest.sh` and `scripts/check_tier_gates.sh`.

Optional-module options in `cmake/options.cmake`: `CSILK_ENABLE_DB`, `CSILK_ENABLE_MQ`, `CSILK_ENABLE_OBSERVABILITY`, `CSILK_ENABLE_MIDDLEWARE`, `CSILK_ENABLE_OPENAPI`. `CSILK_BUILD_FULL` is a deprecated alias for `CSILK_BUILD_STABLE`.

### Key directories

| Path | Purpose |
|---|---|
| `src/base/` | `csilk_base` layer: arena, bounded buffer, KV store, header_map, url, ssrf, ext_registry, logger, JSON (`json/`), crypto (`crypto/`), reflection (`reflection/`) |
| `src/runtime/` | `csilk_runtime` layer: YAML config & secret provider (`config/`), router trie & SIMD (`router/`), server RCU/driver/conn state (`server/`), plugin loader (`plugin/`), optional `io_uring` loop (`uring/`), `ctx_defer.c` |
| `src/http/` | `csilk_http` layer: worker/connection/server lifecycle & H3 transport SPI (`server/`), request context/query/recovery/response (`ctx/`), HTTP/1.1 (`h1/`), HTTP/2 (`h2/`), TLS (`tls/`), WebSocket (`ws/`) |
| `src/app/` | `csilk_app` layer: high-level app API, groups, routes, and core middleware (`middleware/`: cors, gzip, jwt, logger, metrics, multipart, request_id, security_headers, sse, static, validate) |
| `src/internal/` | Internal-only headers (`ctx_internal`, `srv_internal`, `srv_impl`, `obs_registry`, `ext_registry`, `json_ops`, `gzip_internal`, `pool_stats`) not exposed in `include/` |
| `src/testing/` | Test-only support helpers (`test_utils.c`), excluded from production libraries |
| `src/modules/db/` | *(Optional `CSILK_ENABLE_DB`)* SQLite, MySQL, PostgreSQL, Redis, MongoDB drivers, prepared statements, savepoint scope, migrations |
| `src/modules/mq/` | *(Optional `CSILK_ENABLE_MQ`)* MQ core/pubsub/async WAL (`mq_wal_async.c`) |
| `src/modules/observability/` | *(Optional `CSILK_ENABLE_OBSERVABILITY`)* OTLP exporter/trace, CPU flame graph (`flamegraph.c`), Admin/APM dashboard (`admin.c`) |
| `src/modules/middleware/` | *(Optional `CSILK_ENABLE_MIDDLEWARE`)* auth, circuit breaker, csrf, ratelimit, session/session_store, waf |
| `src/modules/openapi/` | *(Optional `CSILK_ENABLE_OPENAPI`)* OpenAPI 3.0 generation (`openapi_gen.c`) and Swagger UI serving (`swagger_serve.c`) |
| `contrib/` | Standalone packages: `ai`, `db-drivers`, `grpc`, `http3`, `mcp`, `permission`, `raft`, `vector`, `wasm`, `workflow`, and deprecated `python` wrappers; see [`contrib/README.md`](contrib/README.md) |
| `include/csilk/` | Public headers mirroring src/ layout (opaque handles only); root `include/csilk.h` → `include/csilk/csilk.h` umbrella shim |
| `fuzz/` | libFuzzer harnesses: fuzz_test, fuzz_url, fuzz_yaml, fuzz_headers, fuzz_h2, fuzz_websocket, fuzz_sql_rewrite + corpus + dict |
| `tests/` | Unit, integration, stress, and property-based tests (Web Core under `core/`, `app/`, `middleware/`, `protocols/`, `crypto/`, `security/`, `reflection/`; optional modules under `modules/`) |
| `python/` | CFFI/ctypes bindings + setup.py + Python unit tests |
| `examples/` | Example apps: basic, database, websocket, middleware, advanced |
| `cmake/` | CMake modules: targets, sources, tests, options, dependencies, tooling, install, examples |
| `docs/` | English (`en/`) and Chinese (`zh-CN/`) docs, superpowers guide, doxy headers |
| `share/` | Swagger UI assets, embedded APM dashboard HTML |

## Development Workflow

### Configure & build

```bash
# Minimal Core-Only configure (Release, default CSILK_BUILD_STABLE=OFF, zero SQLite/CURL)
cmake -B build_core -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON

# Stable Debug build with clang (enables all 5 T2 supported modules + OOM tests)
cmake -B build_full -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON -DENABLE_OOM_TEST=ON

# Build all targets (libraries + tests + examples)
cmake --build build_full -j$(nproc)

# Native host CPU tuning (-march=native) for benchmarks/profiling
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_ENABLE_NATIVE_ARCH=ON
```

- **Configure once per variant**: each sanitizer/backend combination needs its own `-B build_*` directory. Do not re-run configure on an existing build dir — it mutates state.
- **Two-variant verification**: any change touching `cmake/`, `src/base/`, `src/runtime/`, `src/http/`, `src/app/`, or `include/csilk/` **must** compile cleanly and pass `ctest` in both Core-Only (`-DCSILK_BUILD_STABLE=OFF`) and Stable (`-DCSILK_BUILD_STABLE=ON`) builds, plus `contrib/build_all.sh` when SPI contracts change.

### Test

```bash
# Unit tests only (excludes integration families)
ctest --test-dir build -E test_integration --timeout 30 --output-on-failure

# Single test
ctest --test-dir build -R test_bcrypt --timeout 10 --output-on-failure

# Integration tests
ctest --test-dir build -R test_integration --output-on-failure
```

- **Always run tests via `ctest`** — never `make test` and never invoke test executables directly.
- **Timeout-sensitive tests** (configured in `CMakeLists.txt`): `test_timeout` 10s; `test_multi_worker` and `test_mq_concurrent` 30s; `test_ws_concurrent` and `test_sse_concurrent` 15s; `test_cmake_package_target_split` 180s. Pass explicit `--timeout` budgets on CTest invocations.
- **OOM/deterministic tests**: wrap hash-equality assertions in `#ifdef TEST_OOM`; enable with `-DENABLE_OOM_TEST=ON`.
- Test groups in `cmake/tests.cmake`: core, app, middleware, optional middleware module, protocols, OpenAPI, security, DB/data, reflection, messaging, observability, and the integration family (`test_integration`, `test_sse_integration`, `test_session_integration`, `test_middleware_chain_integration`, `test_openapi_integration`, `test_admin_integration`).

### Sanitizers & instrumented builds

```bash
# ASAN (address + leak, Linux only; mutually exclusive with TSAN)
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DUSE_ASAN=ON -DENABLE_OOM_TEST=ON -DCSILK_BUILD_SHARED=ON

# TSAN (data-race detection; mutually exclusive with ASAN)
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DUSE_TSAN=ON -DENABLE_OOM_TEST=ON

# Coverage (requires gcc; TEST_OOM must be OFF)
cmake -B build -S . -DCMAKE_C_COMPILER=gcc -DCMAKE_BUILD_TYPE=Debug \
  -DUSE_COVERAGE=ON -DENABLE_OOM_TEST=OFF
```

Runtime flags to mirror CI (suppression files live under `cmake/`):

```bash
# ASAN
ASAN_OPTIONS="detect_leaks=1:symbolize=1:abort_on_error=1" \
LSAN_OPTIONS="suppressions=$PWD/cmake/.lsan-suppressions" \
  ctest --test-dir build -E test_integration --output-on-failure

# TSAN
TSAN_OPTIONS="halt_on_error=1:print_suppressions=0:suppressions=$PWD/cmake/.tsan-suppressions" \
  ctest --test-dir build -E test_integration --output-on-failure

# Coverage post-run
gcovr -r build --filter src/   # excludes flamegraph.c, redis_storage.c, workflow_debug.c
```

### io_uring backends (Linux)

The CI job exercises both modes:

```bash
# (a) Native io_uring event loop
cmake -B build_uring -S . -DCMAKE_BUILD_TYPE=Debug -DCSILK_USE_URING=ON
cmake --build build_uring -j$(nproc)
ctest --test-dir build_uring --timeout 30 --output-on-failure

# (b) libuv backend delegating to io_uring via environment variable
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON
UV_USE_IO_URING=1 ctest --test-dir build --output-on-failure
```

### Benchmarking & profiling

- **Native CPU tuning**: benchmark and profiling builds must use `-DCSILK_ENABLE_NATIVE_ARCH=ON` (appends `-march=native`).
- **Flame graphs**: `src/modules/observability/flamegraph.c` provides backtrace sampling; it is excluded from coverage by `.gcovr`.
- **Run benchmarks**: `scripts/run_benchmarks.sh`; compare against prior results with `scripts/compare_benchmarks.py`.

### Fuzzing

- **Build**: Core harnesses (`fuzz_test fuzz_yaml fuzz_url fuzz_headers fuzz_h2 fuzz_websocket`) build in Core-Only mode; `fuzz_sql_rewrite` requires `-DCSILK_BUILD_STABLE=ON` (or `CSILK_ENABLE_DB`) plus `clang-19` + ASAN. `fuzz_raft_rpc`, `fuzz_mcp`, `fuzz_h3`, and `fuzz_wasm` live under their `contrib/` packages.

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang-19 \
  -DUSE_ASAN=ON -DUSE_FUZZER=ON
cmake --build build --target fuzz_test fuzz_yaml fuzz_url fuzz_headers fuzz_h2 fuzz_websocket fuzz_sql_rewrite
```

- **Run**: `./fuzz_test -max_total_time=120 -dict=fuzz/fuzz.dict fuzz/corpus/fuzz_test` (and likewise for other harnesses).
- **Add corpus**: seed corpora live in `fuzz/corpus/<name>/`; dictionary at `fuzz/fuzz.dict`.

### Lint, format & pre-commit gates

```bash
cmake --build build_full --target check-format             # dry-run; fails on mismatch
cmake --build build_full --target format                   # apply clang-format in-place
cmake --build build_full --target tidy                     # clang-tidy (WarningsAsErrors)
bash ./scripts/check_sync_primitives.sh                    # ban raw pthread_* in src/
bash ./scripts/check_abi_compatibility.sh build_full/libcsilk.so  # SOVERSION 4 symbol gate
./scripts/check_version_sync.sh                            # CMake version ↔ git tag
python3 scripts/check_mermaid.py .                         # validate Mermaid blocks
```

`clang-format` is applied (via `cmake/format.cmake`, `GLOB_RECURSE`) to `src/**`, `include/**`, `tests/**`, and `examples/**`. `.clang-format` enforces LLVM base, 4-space indentation, 100-column limit, `PointerAlignment: Left`, `BreakBeforeBraces: Linux`, `InsertBraces: true`, and `AlwaysBreakAfterReturnType: AllDefinitions`. Run `format` before committing — every modified or new C/H file must match.

Before committing, also run `check-format`, `check_sync_primitives.sh`, `check_abi_compatibility.sh build_full/libcsilk.so`, `cmake --build build_full --target check-layer-deps`, `check_module_manifest.sh`, `check_tier_gates.sh`, `check_docs_paths.py`, `check_version_sync.sh`, and `check_mermaid.py`, and confirm `ldd build_core/libcsilk.so` has zero `sqlite`/`curl` dependencies. When adding a public `csilk_*` symbol, regenerate the frozen baseline with `bash ./scripts/check_abi_compatibility.sh --update-baseline build_full/libcsilk.so` and commit the diff with the API change. When a source file moves, run `python3 scripts/check_docs_paths.py --fix` to rewrite documentation references (explicit mappings live in `docs/legacy_paths.map`).

### Version management

- **Single source of truth**: the version lives in `cmake/options.cmake` (`CSILK_VERSION_MAJOR/MINOR/PATCH`). NEVER edit version strings in other files directly.
- **Bump**: run `scripts/tag-release.sh <new-version>` — it updates all 18 locations across `src/`, `python/`, `cmake/`, docs, and ASCII diagrams.
- **Verify**: `./scripts/check_version_sync.sh` (or `--expected <ver>` for release validation).

### Python bindings

- **Build the full shared lib first**: `cmake --build build_full --target csilk_shared` (the bindings map full optional C symbols).
- **Run the CI scripts**: export `LIBCSILK_PATH=$PWD/build_full/libcsilk.so` and `PYTHONPATH=$PWD/python`, then run `test_csilk.py`, `test_abi_layout.py` (with `CSILK_ABI_PROBE_BIN="$PWD/build_full/test_python_abi" CSILK_REQUIRE_ABI_PROBE=1`), `test_middleware_bindings.py`, `test_test_context_compat.py`, and `test_asyncio_support.py` under `python/tests/`.
- **Package**: `python/setup.py` drives PyPI wheel generation.

### Git & commit convention

```
type(scope): 🎯 subject
```

Types with emojis: `feat ✨`, `fix 🐛`, `docs 📝`, `style 🎨`, `refactor ♻️`, `test ✅`, `build 📦`, `ci 👷`, `chore 🧹`. The emoji goes **after** the colon, one per commit; the subject is lowercase imperative mood.

- Split multi-concern work into focused logical commits.
- Never `--amend` published history and never push without explicit user instruction.

## Coding Standards

### Naming

- **Public functions**: `csilk_` prefix, snake_case — e.g., `csilk_response_write`, `csilk_sse_send`, `csilk_dispatch`.
- **Internal helpers**: `_csilk_` prefix — e.g., `_csilk_send_response`, `_csilk_next_handler`.
- **Struct tags**: `csilk_*_t` — e.g., `csilk_ctx_t`, `csilk_server_t`. External users see opaque handles; concrete `struct csilk_*_s` layouts live in `src/` internals.
- **Constants**: `CSILK_` prefix, SCREAMING_SNAKE — e.g., `CSILK_BCRYPT_HASH_LEN`, `CSILK_MAX_PARAMS`.
- **Tests**: `test_*` prefix — e.g., `test_router`, `test_hot_reload_stress`.

### Error handling

- Functions return `int`: `0` on success, negative errno-style codes on failure.
- Out-of-memory paths return `-1` (or a specific errno macro). Callers MUST check return values.
- `csilk_panic(ctx)` unwinds via deferred callbacks (LIFO) registered with `csilk_ctx_defer()`; after a panic the recovery middleware sends HTTP 500.
- Response errors use `csilk_abort(c, status, body)` to short-circuit the handler chain.

### Declaration placement

- **All `#include` directives** must appear at the top of the file, before any function definition or global variable declaration. Conditional includes (`#ifdef HAS_X` → `#include <x.h>`) are allowed only within the top include block, before the first function body.
- **All global/file-scope `static` declarations** (including `static _Thread_local`, `static _Atomic`, and `static const` tables/arrays) must go in the top declaration block — after includes and typedefs but **before** the first function definition (including `static inline` functions). Do not sprinkle static variables between or after function bodies.
- **Exception**: an `#include` inside a top-level `#ifdef` guard that protects an entire function group (e.g. `#ifdef CSILK_HAS_NGTCP2 … #endif` wrapping multiple function bodies) is permissible when the guarded functions use types from that header; move the include into the top block if no guarded function exists.

**Rationale**: consistent placement enables fast IDE/clangd navigation, surfaces the file's global state for review, prevents ODR issues from late declarations, and keeps diffs clean (new globals appear at the top).

### Async & threading

- **Never include `<pthread.h>` or call raw `pthread_*`** anywhere in `src/`, and **never call raw `uv_*`** directly in cross-backend code. Use `csilk_io_*`, `csilk_thread_*` (`csilk_thread_create`/`join`/`self`/`setaffinity`), `csilk_barrier_*` (`csilk_barrier_init`/`wait`/`destroy`), and `csilk_mutex_t`/`csilk_cond_t` from `<csilk/core/sys_io.h>` and `<csilk/core/sync.h>`.
- `wp->active_clients` is strictly single-thread-confined; cross-worker operations must use `csilk_dispatch(ctx, cb, arg)`.
- `uv_barrier_t` (and `csilk_barrier_t` underneath) must be heap-allocated — never stack-allocated when shared across threads.
- Before destroying a recycled client, verify `client->generation == gen && client->state == CSILK_CONN_CLOSING`.
- Server teardown order: drain active clients → drain timers → drain `wp->dispatch_async` queues → join workers → stop hot-reload → EBR grace period → run registered `_csilk_server_register_teardown()` LIFO callbacks (e.g. `mq`, `h3`, `session`, `ws_room`, `otlp_trace`) → destroy router → close event loop → free pools.

### Arena & context patterns

- Prefer `csilk_arena_alloc()` (uninitialized, fastest) and `csilk_arena_calloc()` (zeroed) over `malloc`/`free`.
- For heap objects that outlive the request arena, use `csilk_set_ex(c, key, ptr, destructor)` for RAII cleanup on arena reset.
- String views (`csilk_view_t`: `const char *data; size_t len;`) distinguish zero-copy parser buffers from arena NUL-terminated strings.

### Router

- Segments can be static, parameterized (`:id`), or wildcard (`*`).
- Router swaps are serialized under `config_mutex`; readers are lock-free.
- Wildcard parameters are backtracked on method mismatch or handler failure.

### TLS / HTTPS

- TLS 1.3 is mandatory in production. OpenSSL must be ≥ 1.1.1.
- SSL read buffers are arena-allocated so decrypted data stays valid for zero-copy views.

### Hot reload

- `csilk_dev_hot_reload_trigger()` swaps the router at runtime without a restart.
- Temp library copies use `mkstemp(0600)`; on OOM, roll back all of `new_router`, `new_handle`, and `tmp_path`.

### Hard prohibitions

- No raw `pthread_*` or `<pthread.h>` under `src/`; no raw `uv_*` in cross-backend code (`scripts/check_sync_primitives.sh` fails CI on any match).
- Never use `csilk_arena_alloc()` when zero-initialized memory is required — use `csilk_arena_calloc()`.
- Never call `client_destroy()` from a non-owner worker thread — enqueue a recycling task via `csilk_dispatch()`.
- Never include `messaging/mq_internal.h` transitively through `src/internal/internal.h` — add explicit includes only where needed.
- Never assert bcrypt/hash equality without a `#ifdef TEST_OOM` guard (tests use `/dev/urandom` salts by default).

## Governance & Constraints

### Module boundaries

- **Zero-bloat Web Core**: `CSILK_BUILD_STABLE` defaults to `OFF`. The 4 layered core targets must build standalone with zero `SQLite3` or `libcurl` linkage (`ldd build_core/libcsilk.so | grep -qiE "sqlite|curl"` must return non-zero). `SQLite3::SQLite3` and `CURL::libcurl` must never be pulled into Web Core, and Web Core must not contain simulated production stubs.
- **Strict downward dependency**: Web Core files (`src/base/`, `src/runtime/`, `src/http/`, `src/app/`) must not call optional-module symbols (`db`, `mq`, `observability`) unconditionally — register hooks/callbacks at runtime via `obs_registry.h` / `ext_registry.h` instead of `#ifdef` upward references.
- **Extensible server teardown**: per-server optional or stateful subsystems (`session`, `ws_room`, `otlp_trace`, `h3_state` via `h3_spi.h`, `mq`, etc.) must use `_csilk_server_set_ext()` / `_csilk_server_ensure_ext()` / `_csilk_server_register_teardown()` (executed LIFO on shutdown, max 16 slots in `srv_internal.h`) rather than hardcoding subsystem fields or teardown calls in `server_lifecycle.c`.

### ABI & public API (SOVERSION 4)

- **Export whitelist**: `cmake/libcsilk.map` restricts dynamic exports strictly to `csilk_*` (`global: csilk_*; local: *;`). Never invent non-`csilk_` public symbols; internal cross-TU symbols must use `_csilk_` and stay `static` whenever single-TU.
- **Opaque handle encapsulation**: `include/csilk/` headers expose only opaque pointer typedefs (`csilk_*_t`); concrete `struct csilk_*_s` layouts live in `src/`, and internal headers under `src/internal/` must never leak into public headers.
- **ABI baseline gate**: `bash ./scripts/check_abi_compatibility.sh build_full/libcsilk.so` checks exports against `cmake/abi_baseline_symbols.txt` (SOVERSION 4). Never remove or break existing baseline symbols within a major SOVERSION; intentionally adding/removing exported API in Stable mode requires regenerating `cmake/abi_baseline_symbols.txt` (commit the diff with the API change).
- **Python struct layout parity**: any edit to public structs mirrored by `ctypes` in `python/csilk/` must also update `tests/core/test_python_abi.c` and pass `test_abi_layout.py` with `CSILK_REQUIRE_ABI_PROBE=1`.

### Honest implementation & fail-closed

- **No fake drivers or stub toggles**: simulated `dpdk_pmd`, fake eBPF `xdp_waf`, simulated `llama.c`, dead `quic_vtable`, dead `csilk_h3_listener_*`, `af_xdp` simulation rings (`sim_fr_*`/`sim_cr_*`), `wasm` simulated execution/fuel stubs, fake WASI stdout stubs, and `CSILK_ENABLE_EXPERIMENTAL_STUBS` have been removed. Every public driver/middleware entrypoint must represent real functionality (`session_store` uses a real TTL in-memory hash table; `io_uring` `csilk_io_fs_event_*` uses Linux `inotify`) or explicitly report capability absence.
- **Fail closed on absent runtimes**: optional native integrations (WASM via `CSILK_ENABLE_WASM` + WAMR, HTTP/3 via `CSILK_HAS_NGTCP2`/`nghttp3`, optional MySQL/PG/Redis/MongoDB DB drivers) must set `errno = ENOTSUP` (or the OS socket errno) and return `-1` / `nullptr` when unconfigured or unavailable. AF_XDP/DPDK bypass and `HAS_WAMR` no longer exist.
- **No parallel duplicate subsystems**: place shared WAL durability, scan, and async group-commit helpers in `src/modules/mq/mq_wal_async.h`/`.c` (used by MQ, Raft, and Workflow); outbound `libcurl` init/streaming helpers in `contrib/ai/src/common/curl_common.h`; keep the unified name→vtable extension registry in `src/internal/ext_registry.h` / `src/base/ext_registry.c` (backing `obs_registry`, `service_locator`, and `tool_registry`); keep both fixed and sliding rate-limiters in `src/modules/middleware/ratelimit.c`; unify `session_store.c` local/MQ in-memory tables; keep one umbrella header `include/csilk/csilk.h` (with `CSILK_HAS_*` guards) plus its single root forwarding shim `include/csilk.h`; and keep dynamic WAF rules/filtering (`csilk_waf_filter_*`) unified in `src/modules/middleware/waf.c`. All other legacy per-module forwarding headers were removed in SOVERSION 3.

### Per-server isolation, security & hot path

- **Per-server isolation over global singletons**: bind mutable runtime state (sessions, WS rooms, OTLP tracer, H3/MQ/MCP state) to `csilk_server_t` or explicit handles so multiple servers in one process stay isolated and reentrant.
- **No bloated static `.bss` tables**: large hash/override tables (`ip_table`/`key_table` in `ratelimit.c`, `s_test_overrides`/`s_secret_cache` in `secret.c`) must be lazily heap-allocated on first use via `csilk_once` and cleaned up on exit (`atexit`), not statically reserved in `.bss`.
- **Input, path & SSRF validation**: reject `..` path traversal, NUL/control characters, and non-HTTP(S) URI schemes across static file serving, `.so` plugin loading (`loader.c`), and outbound HTTP drivers (`ssrf.c`).
- **Hot-path allocation discipline**: keep request parsing, header indexing, routing, and response serialization on `c->arena` + zero-copy `csilk_str_view_t`; avoid per-request heap `malloc`/`free` churn on the hot path.
- **Toolchain & static-analysis compliance**: new code must build cleanly under both GCC 13+ and Clang 19+ and pass `tidy` (`.clang-tidy` enforces `WarningsAsErrors: '*'`). Prefer `enum` constants over C23 `constexpr` when cross-compiler header compatibility requires it.

### CMake, packaging & workspace hygiene

- **Guard optional CTest properties**: always wrap `set_tests_properties(<name> ...)` for optional tests inside `if(TEST <name>)` in `CMakeLists.txt`.
- **Drift-free test registration**: prefer single-list `foreach` loops for uniform test directories in `cmake/tests.cmake`; when using `ZIP_LISTS` for mixed directories, maintain exact 1-to-1 list parity.
- **Package contract synchronization**: any added/removed module must stay synchronized across `cmake/targets.cmake`, `cmake/install.cmake` (`CSILK_INSTALL_TARGETS`, `.pc` variables), `cmake/csilk-config.cmake.in` (`csilk::<mod>`, `csilk::<mod>_shared`, `csilk::shared`), and `tests/cmake/test_package.cmake`.
- **Workspace hygiene**: never leave temporary test outputs (`*.db`, `*.yaml`, `*.wal`) or redundant `build_*` trees tracked or littered across the repository root.

## Reference

### Important files

| Path | Role |
|---|---|
| `CMakeLists.txt` | Top-level orchestrator; pulls in `cmake/*.cmake` modules |
| `cmake/modules.manifest` | Single source of truth for the module set (parsed by `cmake/manifest.cmake`, enforced by `scripts/check_module_manifest.sh`) |
| `cmake/manifest.cmake` | Parses `modules.manifest` into parallel `CSILK_MANIFEST_*` CMake lists |
| `cmake/abi_variant_symbols.txt` | Build-variant-only exports (e.g. `TEST_OOM` hooks) exempt from the frozen ABI baseline |
| `scripts/check_module_manifest.sh` | Validates all derived module sites and tier defaults against `cmake/modules.manifest` |
| `scripts/check_tier_gates.sh` | Enforces per-tier minimum test counts (T2 ≥ 2), line-coverage gates (Global ≥ 74%, T1 ≥ 75%, T2 ≥ 70%), the manifest's four metadata thresholds, and structural file budgets (`sys_io.h` ≤ 750 lines / ≤ 20 static inline, `db.c` ≤ 900 lines) |
| `scripts/check_layer_deps.py` | Verifies real symbol dependencies match declared CMake links and that the link graph is acyclic |
| `scripts/check_docs_paths.py` | CI gate scanning Markdown for stale `src/` / `include/` references; `--fix` applies `docs/legacy_paths.map` |
| `docs/legacy_paths.map` | Explicit legacy→current source path overrides for the docs path gate |
| `cmake/options.cmake` | Single source of truth for version (`CSILK_VERSION_MAJOR/MINOR/PATCH`) and build options |
| `cmake/targets.cmake` | All library/executable target definitions + alias setup |
| `cmake/sources.cmake` | Source file lists per modular target |
| `cmake/tests.cmake` | Test executable registration + per-module grouping |
| `cmake/tooling.cmake` | clang-format, clang-tidy, doxygen, coverage targets |
| `cmake/install.cmake` | `make install` rules, CMake package config, pkg-config `.pc` files, CPack |
| `cmake/format.cmake` | clang-format file-glob and apply logic |
| `cmake/.lsan-suppressions` | Leak-suppress rules used by CI ASAN runs |
| `cmake/.tsan-suppressions` | Race-suppress rules used by CI TSAN runs |
| `.clang-tidy` | Suppressed false positives (blowfish uninitialized assign) |
| `.clang-format` | Formatter config applied project-wide |
| `.gcovr` | Coverage report exclusions |
| `include/csilk.h` | Root umbrella forwarding shim (the only retained legacy forwarding header); includes `csilk/csilk.h` |
| `include/csilk/version.h.in` | Version string header template |
| `src/runtime/server/connection_state.c`, `src/http/server/connection_{close,io,pool,timer}.c` | Core connection state machine; handles pool, lifecycle, generation tags, I/O |
| `src/http/server/server_lifecycle.c` | Server startup, RCU router swap, driver injection, teardown hook registry |
| `src/http/server/server_shutdown.c` | Ordered teardown path |
| `src/app/middleware/jwt.c` | JWT HS256 middleware + validation policies |
| `src/modules/middleware/waf.c` | Dynamic WAF filter (`csilk_waf_filter_*`) + pattern/IP rules |
| `src/modules/db/` | Database abstraction + SQLite/MySQL/PQ/Redis/Mongo drivers |
| `contrib/vector/src/vector_hnsw.c` | HNSW skip-graph index with AVX2 SIMD distance kernels |
| `src/base/reflection/reflect.c` | Reflection marshal/unmarshal for struct↔JSON binding |
| `cmake/libcsilk.map` | Linker version script enforcing pure `csilk_*` symbol exports |
| `cmake/abi_baseline_symbols.txt` | Full-build exported symbol baseline (SOVERSION 4) |
| `scripts/check_abi_compatibility.sh` | Automated ABI export whitelist & baseline checker |
| `scripts/check_sync_primitives.sh` | Enforces `csilk/core/sync.h` usage (bans raw `pthread_*` in `src/`) |
| `scripts/check_version_sync.sh` | Verifies CMake version matches git tag; `--expected <ver>` for release validation |
| `scripts/csilkskel` | Interactive project scaffold generator (C API + CMake + test skeleton) |
| `scripts/tag-release.sh` | Bumps version across all 18 locations |
| `scripts/profile.sh` | CPU profiler harness (perf, flamegraph) |
| `scripts/run_benchmarks.sh` | Benchmark runner; compares against prior results via `compare_benchmarks.py` |
| `scripts/generate-sdk.py` | TypeScript/Python SDK generator from OpenAPI spec (`--url` or `--file`, `--lang typescript\|python\|both`) |
| `scripts/setup_bench_tools.sh` | Benchmark toolchain installer |
| `contrib/build_all.sh` | Builds all standalone `contrib/` packages against an install prefix |
| `fuzz/fuzz.dict` | libFuzzer dictionary for fuzz_test and fuzz_headers harnesses |
| `fuzz/corpus/` | Seed corpora for each fuzzer |
| `share/csilk/apm_ui.html` | Embedded single-page Web APM dashboard served at `/admin/apm` |
| `share/swagger-ui/` | Swagger UI assets served at `/swagger` |
| `docs/en/`, `docs/zh-CN/` | English / Chinese documentation (getting-started, architecture, design, performance-tuning, troubleshooting, user-manual, contributing) |

### Runtime & tooling preferences

- **CMake** ≥ 3.24 recommended (`LINK_GROUP:RESCAN` support; 3.11+ fallback works for sequential linking); no other build backend is supported.
- **ccache** is auto-detected and used as the compiler launcher if available.
- **Web Core system dependencies**: `libyaml-dev`, `libssl-dev` (≥ 1.1.1), `zlib1g-dev`, `libuv1-dev` (or `liburing` via FetchContent).
- **Optional module dependencies**: `libsqlite3-dev` (`CSILK_ENABLE_DB`), `libcurl4-openssl-dev` (≥ 7.80.0, for `contrib/` AI/vector/MCP packages), plus optional `libpq-dev`, `libmysqlclient-dev`, `hiredis`, `libmongoc` per DB driver.
- **Auto-fetched** via FetchContent: `yyjson`, plus `liburing` (when `CSILK_USE_URING=ON`) and fallback `llhttp`/`nghttp2`/`ngtcp2`/`nghttp3`/`wamr` when not found on the system.
- **Compiler**: Clang 19+ is the default; GCC 13+ is used for coverage jobs. Apple Clang and MSVC are rejected.
- **Shared libs**: `.so` on Linux (SOVERSION 4), `.dylib` on macOS. Always built alongside `.a` when `CSILK_BUILD_SHARED=ON`.
- **pkg-config**: `pkg-config --cflags --libs csilk` works after install (reflecting enabled modules).

### Testing & QA

#### Test categories

| Category | Filter | Timeout | Notes |
|---|---|---|---|
| Unit (core, app, middleware, protocols, security, drivers, reflection, messaging) | `-E test_integration` | 10s–60s | Core property tests (crypto, bcrypt, UUID) use `/dev/urandom` salts — assert-hash tests are `#ifdef TEST_OOM`-guarded |
| Integration | `-R test_integration` | 30s | Live HTTP server fixture; also SSE, session, middleware-chain, OpenAPI, admin |
| Stress | `test_*_stress` | 30–60s | Multi-worker, RCU reader storm, hot-reload ramp |
| Package smoke | `-R test_cmake_package_target_split` | 180s | Installs the build tree into a temp prefix and compiles an external `find_package(csilk)` consumer |
| Fuzz | `fuzz_*` | Manual (CI: 30–120s) | 6 Core harnesses + `fuzz_sql_rewrite`; `fuzz_raft_rpc`, `fuzz_mcp`, `fuzz_h3`, `fuzz_wasm` under `contrib/`; corpus in `fuzz/corpus/`; dict at `fuzz/fuzz.dict` |

#### Coverage

Built with `-DCSILK_BUILD_STABLE=ON -DUSE_COVERAGE=ON -DENABLE_OOM_TEST=OFF` under gcc (ASAN/TSAN incompatible). `.github/workflows/coverage.yml` enforces `--fail-under-line 74` via `gcovr` plus per-tier gates via `scripts/check_tier_gates.sh`, excluding `flamegraph.c`, `redis_storage.c`, and `workflow_debug.c`.

#### CI matrix (`.github/workflows/ci.yml`)

- **test**: ubuntu-24.04 + macos × Debug + Release (`-DCSILK_BUILD_STABLE=ON`); ASAN on Linux Debug; Python bindings on Release/Linux Debug.
- **lint**: `check-format`, `check_version_sync.sh`, `check_sync_primitives.sh`, `check_abi_compatibility.sh` (SOVERSION 4, bidirectional), `check-layer-deps` (`check_layer_deps.py`), `check_module_manifest.sh`, `check_tier_gates.sh`, `check_docs_paths.py`, `check_mermaid.py`, `tidy`.
- **fuzz**: clang + ASAN + libFuzzer (`-DCSILK_BUILD_STABLE=ON`); core harnesses + `fuzz_sql_rewrite` with corpus replay.
- **arm64**: cross-compile via `aarch64-linux-gnu-gcc` (`-DCSILK_BUILD_STABLE=ON`).
- **io_uring**: libuv + `UV_USE_IO_URING=1` and native `CSILK_USE_URING=ON` (`-DCSILK_BUILD_STABLE=ON`).
- **tsan**: separate TSAN job with `halt_on_error=1` (`-DCSILK_BUILD_STABLE=ON`).
- **examples**: builds examples and smoke-tests `example_server` and `example_app`.
- **db_integration**: tests SQLite, PostgreSQL, MySQL, Redis, and MongoDB drivers against live service containers.
- **core-minimal**: builds `-DCSILK_BUILD_STABLE=OFF -DCSILK_BUILD_SHARED=ON`, asserts zero SQLite/CURL in `ldd build_core/libcsilk.so`, runs Core unit tests.
- **contrib**: builds and tests the standalone `contrib/` packages (see `contrib/README.md`) static & shared.
- **coverage**: gcc + gcovr job (`.github/workflows/coverage.yml`).
- **release**: version bump + tag + PyPI wheel + GitHub release.
