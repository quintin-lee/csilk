# Repository Guidelines — csilk

A lightweight HTTP web framework written in C23, delivering **P99 latency ≤ 5 ms under 10K QPS** on commodity hardware. Built on libuv (default) or io_uring (Linux-only opt-in), llhttp, nghttp2, and yyjson.

## Toolchain

- C23 (`CMAKE_C_STANDARD 23`). `nullptr`/`bool`/`static constexpr` are built in — do not include `<stdbool.h>`.
- GCC 13+ (coverage/Ubuntu target) or Clang 19+ (default CI/fuzzing). Apple Clang and MSVC are not supported.
- Linux primary CI. macOS and Windows (MSYS2 UCRT64 and `clang-cl` + `vcpkg` MSVC ABI, libuv IOCP) single-worker only.

## Build & test (always via `ctest`, never `make test` or direct executables)

```bash
cmake -B build_core -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON            # Core-Only
cmake -B build_full -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
     -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON -DENABLE_OOM_TEST=ON             # all T2 modules
cmake --build build_full -j$(nproc)
ctest --test-dir build -E test_integration --timeout 30 --output-on-failure            # unit
ctest --test-dir build -R test_integration --output-on-failure                         # integration
```

- Configure once per variant — do not re-configure an existing build dir.
- Memory-isolated runs (caps a runaway test so it cannot freeze the host): `scripts/run_tests.sh --mem 8G -- [ctest args]` — cgroup v2 slice isolation on Linux; details: CONTRIBUTING.md → Isolated (memory-capped) test runs.
- Changes touching `cmake/`, `src/{base,runtime,http,app}/`, or `include/` must compile and pass `ctest` in **both** Core-Only and Stable builds, plus `contrib/build_all.sh` when SPI contracts change. Any change to I/O backend seams (`csilk_io_*` surface, `sys_io_backend.h`) must additionally pass `scripts/verify_variants.sh` (builds+tests the `CSILK_USE_URING=ON` variant and runs the libuv↔io_uring equivalence gate).
- Test timeout budgets: `test_timeout` 10s; `test_multi_worker`/`test_mq_concurrent` 30s; `test_ws_concurrent`/`test_sse_concurrent` 15s; `test_cmake_package_target_split` 180s; stress family (`test_rcu_lifecycle_stress`, `test_hot_reload_stress`/`test_hot_reload_10k_stress`, `test_core_concurrency_stress`, `test_lfqueue_stress`, `test_uring_stale_stress`) 60s (per-test ctest properties — they take precedence over a global `--timeout`).

## Sanitizers, io_uring, fuzzing (full recipes: CONTRIBUTING.md → Sanitizers / io_uring backends / Fuzzing)

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DUSE_ASAN=ON -DENABLE_OOM_TEST=ON
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DUSE_TSAN=ON -DENABLE_OOM_TEST=ON   # TSAN and ASAN are mutually exclusive
cmake -B build -S . -DCMAKE_C_COMPILER=gcc -DCMAKE_BUILD_TYPE=Debug -DUSE_COVERAGE=ON -DENABLE_OOM_TEST=OFF # coverage needs gcc
# io_uring: (a) -DCSILK_USE_URING=ON native loop, or (b) Release build + UV_USE_IO_URING=1 ctest (libuv→io_uring)
# fuzz: clang-19 + -DUSE_ASAN=ON -DUSE_FUZZER=ON, run ./fuzz_<name> -max_total_time=120 -dict=fuzz/fuzz.dict fuzz/corpus/<name>
```

- Benchmark/profiling builds must use `-DCSILK_ENABLE_NATIVE_ARCH=ON`.

## Hard prohibitions

- No raw `pthread_*`/`<pthread.h>` under `src/`, and no raw `uv_*` in cross-backend code (`scripts/check_sync_primitives.sh` fails CI on any match). Use `csilk_io_*`, `csilk_thread_*`, `csilk_barrier_*` (heap-allocated barriers).
- Never use `csilk_arena_alloc()` when zero-initialized memory is required — use `csilk_arena_calloc()`.
- Never call `client_destroy()` from a non-owner worker — enqueue via `csilk_dispatch()`; verify `client->generation == gen && client->state == CSILK_CONN_CLOSING` before recycling.
- Never include `messaging/mq_internal.h` transitively through `src/internal/internal.h` — explicit includes only where needed.
- Never assert bcrypt/hash equality without a `#ifdef TEST_OOM` guard (tests use `/dev/urandom` salts by default).

## Coding standards

- Naming: public `csilk_*`; internal helpers `_csilk_*`; struct tags `csilk_*_t` (opaque externally); constants `CSILK_*`; tests `test_*`.
- Functions return `int`: `0` success, negative errno-style on failure; callers MUST check. `csilk_panic(ctx)` unwinds LIFO defers; `csilk_abort(c, status, body)` short-circuits the chain.
- All `#include`s at the top of the file; all file-scope `static` declarations in the top block before the first function definition.
- Hot path: request parsing/routing/response stays on `c->arena` + zero-copy `csilk_str_view_t`; no per-request heap churn.
- `wp->active_clients` is worker-confined; cross-worker only via `csilk_dispatch()`.
- Middleware runs in registration order; a middleware that sends a response itself must NOT call `csilk_next()`.
- TLS 1.3 mandatory in production; OpenSSL ≥ 1.1.1.
- Run the `format` target before committing; new public `csilk_*` symbols require regenerating `cmake/abi_baseline_symbols.txt` (`check_abi_compatibility.sh --update-baseline`).

## Module layout (deep-dive: docs/dev/architecture.md)

- T1 Web Core (always built, zero SQLite/libcurl): `base → runtime → http → app`.
- T2 optional modules (OFF by default; ON via `CSILK_BUILD_STABLE=ON`): `db`, `mq`, `observability`, `middleware`, `openapi`. `CSILK_BUILD_FULL` is a deprecated alias.
- `contrib/` packages build against installed csilk via `plugin_spi.h` / `h3_spi.h`; core must never reference them upward — register through `ext_registry.h` / `obs_registry.h`.
- `cmake/modules.manifest` is the module-set SSOT (options, `.pc`, guards, budget thresholds): edit it first, then run `check_module_manifest.sh` + `check_tier_gates.sh`.
- Optional subsystems on `csilk_server_t` attach via `_csilk_server_set_ext()` / `_csilk_server_register_teardown()` (LIFO, ≤16 slots).

## Gates & governance (details: docs/dev/gates.md)

- Export whitelist `cmake/libcsilk.map` (only `csilk_*`); frozen baseline `cmake/abi_baseline_symbols.txt` (SOVERSION 4); T2 per-module frozen baselines in `cmake/abi_t2/` enforced **bidirectionally** by `check_tier_gates.sh --t2-frozen-check`.
- No stubs/fake drivers; missing optional runtimes fail closed with `ENOTSUP`/`-1`.
- Version SSOT: `cmake/options.cmake`; bump only via `scripts/tag-release.sh`; verify `./scripts/check_version_sync.sh`.
- Full pre-commit gate list: CONTRIBUTING.md → Pre-commit gates.

## Git & commits

```
type(scope): 🎯 subject
```

Types: feat ✨ · fix 🐛 · docs 📝 · style 🎨 · refactor ♻️ · test ✅ · build 📦 · ci 👷 · chore 🧹. One emoji after the colon; lowercase imperative subject. Split multi-concern work into focused commits. Never `--amend` published history; never push without explicit user instruction.

## Reference index

| When you touch… | Read first |
|---|---|
| request lifecycle, worker/arena model, router RCU, middleware ordering, backpressure, module graph, key dirs | `docs/dev/architecture.md` |
| ABI baseline, T2 freeze/ratchet, tier policies, security & hot-path rules, test categories, coverage thresholds | `docs/dev/gates.md` |
| build variants, sanitizer runtime flags, io_uring, fuzz, Python bindings, versioning, CI jobs, pre-commit gates | `CONTRIBUTING.md` |
| public API | `include/csilk/` (opaque handles) + umbrella `include/csilk/csilk.h` |
| module list / budgets | `cmake/modules.manifest` |

## Maintaining this file

- This file is the slim operational core; deep-dive content lives in `docs/dev/*.md` (loaded on demand, not gitignored — only `docs/html|latex|assets|analysis` are ignored).
- If content from a reference doc proves needed in most tasks, promote it back into the matching section here; if a section here is rarely relevant, sink it to the matching `docs/dev/` doc (or `CONTRIBUTING.md` for human workflow recipes), leaving a pointer line.
- After moving content, re-run `python3 scripts/check_docs_paths.py` and commit with the `docs(governance)` convention.
