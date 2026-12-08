# Contributing to csilk

Thank you for your interest in contributing to csilk! We welcome all contributions, from bug reports and documentation improvements to new features and performance optimizations.

## Table of Contents

- [Prerequisites](#prerequisites)
- [Getting Started](#getting-started)
- [Code Architecture Overview](#code-architecture-overview)
- [Coding Standards](#coding-standards)
- [Testing Guide](#testing-guide)
- [Debugging Guide](#debugging-guide)
- [Build, Test & Release Cookbook](#build-test--release-cookbook)
- [CI/CD Pipeline](#cicd-pipeline)
- [Pull Request Process](#pull-request-process)
- [Contrib Package Lifecycle](#contrib-package-lifecycle)
- [Bug Reports](#bug-reports)
- [License](#license)

## Prerequisites

**Required dependencies:**

| Dependency | Ubuntu/Debian | macOS (Homebrew) | Windows (MSYS2 UCRT64) |
|---|---|---|---|
| C23 compiler (gcc/clang) | `build-essential` | Xcode CLT | `mingw-w64-ucrt-x86_64-clang` |
| CMake >= 3.11 | `cmake` | `cmake` | `mingw-w64-ucrt-x86_64-cmake` (`ninja`) |
| libuv >= 1.48 | fetched automatically | fetched automatically | `mingw-w64-ucrt-x86_64-libuv` |
| llhttp >= 9.4 | `libllhttp-dev` or fetched | fetched automatically | fetched automatically |
| cJSON >= 1.7 | fetched automatically | fetched automatically | fetched automatically |
| libyaml | `libyaml-dev` | `libyaml` | `mingw-w64-ucrt-x86_64-libyaml` |
| zlib | `zlib1g-dev` | `zlib` | `mingw-w64-ucrt-x86_64-zlib` |
| OpenSSL | `libssl-dev` | `openssl` | `mingw-w64-ucrt-x86_64-openssl` |
| SQLite3 | `libsqlite3-dev` | `sqlite3` | `mingw-w64-ucrt-x86_64-sqlite3` |
| libcurl | `libcurl4-openssl-dev` | `curl` | `mingw-w64-ucrt-x86_64-curl` |
| pthreads | `libpthread-stubs0-dev` | (system) | (included in UCRT64) |

**Optional dependencies:**

| Dependency | Ubuntu/Debian | Feature |
|---|---|---|
| `clang-format` | `clang-format` | Code formatting |
| `clang-tidy` | `clang-tidy` | Static analysis |
| `gcovr` | `pip install gcovr` | Coverage reports |
| `doxygen` | `doxygen` | API docs generation |
| `python3` | `python3` | Mermaid validation |
| libmongoc + libbson | `libmongoc-dev libbson-dev` | MongoDB driver |
| hiredis | `libhiredis-dev` | Redis driver |
| libpq | `libpq-dev` | PostgreSQL driver |
| libmysqlclient | `default-libmysqlclient-dev` | MySQL driver |

**One-liner for Ubuntu:**
```bash
sudo apt-get install -y cmake clang clang-format clang-tidy libyaml-dev \
  zlib1g-dev libcurl4-openssl-dev libpq-dev libmongoc-dev libbson-dev \
  libhiredis-dev libssl-dev libsqlite3-dev doxygen python3
```

**Windows (MSYS2 UCRT64 shell):**
```bash
pacman -S --needed mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-libuv \
  mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-zlib mingw-w64-ucrt-x86_64-libyaml \
  mingw-w64-ucrt-x86_64-sqlite3 mingw-w64-ucrt-x86_64-postgresql mingw-w64-ucrt-x86_64-nghttp2 \
  mingw-w64-ucrt-x86_64-curl mingw-w64-ucrt-x86_64-python
cmake -B build_full -S . -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Release \
  -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON
cmake --build build_full -j$(nproc)
ctest --test-dir build_full -E 'test_integration|test_cmake_package_target_split' --output-on-failure
```

**Windows (`clang-cl` + `vcpkg`, MSVC ABI):**
```powershell
vcpkg install libuv openssl zlib libyaml sqlite3 nghttp2 curl --triplet x64-windows
cmake -B build_full -S . -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON
cmake --build build_full
ctest --test-dir build_full -E 'test_integration|test_cmake_package_target_split' --output-on-failure
```

## Getting Started

1. **Fork the repository** on GitHub.
2. **Clone your fork** locally:
   ```bash
   git clone https://github.com/yourusername/csilk.git
   cd csilk
   ```
3. **Build the project** and run tests to ensure everything is working:
   ```bash
   mkdir build && cd build
   cmake -DCMAKE_BUILD_TYPE=Debug -DUSE_ASAN=ON ..
   make -j$(nproc)
   ctest --output-on-failure
   ```
4. **Optional: Enable all features**:
   ```bash
   cmake -DCMAKE_BUILD_TYPE=Debug -DUSE_ASAN=ON -DENABLE_OOM_TEST=ON -DUSE_FUZZER=ON ..
   ```

## Code Architecture Overview

```
csilk/
├── include/csilk/     # Public API (installed)
│   ├── csilk.h        # Top-level framework API
│   ├── app/           # app.h, admin.h, workflow.h, workflow_wal.h
│   ├── core/          # Core API: server, router, context, middleware, ...
│   ├── drivers/       # DB/AI/crypto/perm/vector driver interfaces
│   ├── messaging/     # Message Queue API
│   ├── protocols/     # WebSocket, SSE
│   ├── reflection/    # Runtime reflection
│   └── test/          # Test helpers
├── src/               # Implementation (not installed)
│   ├── core/          # Engine: server, router, context, arena, config, http, uring, ...
│   │   └── internal/  # Private server headers (srv_impl.h, srv_internal.h)
│   ├── app/           # High-level API: app, admin dashboard, workflow engine
│   ├── middleware/    # Built-in middleware (15 modules)
│   ├── protocols/     # WebSocket, Swagger
│   ├── drivers/       # Non-DB drivers: ai, cipher, perm, vector
│   ├── app/           # High-level API: app, admin dashboard, workflow engine
│   ├── crypto/        # base64, sha1, url, uuid, crypto, bcrypt
│   ├── data/          # DB drivers (SQLite/MySQL/PG/Mongo/Redis)
│   ├── ai/            # AI engine
│   ├── messaging/     # Message Queue (MQ)
│   ├── reflection/    # Runtime type reflection
│   ├── util/          # Internal utilities
│   └── workflow/      # Workflow engine
├── tests/             # 120+ unit/integration tests (mirrors src/)
├── examples/          # Example apps (basic/ advanced/ ai/ database/ middleware/ websocket/)
├── python/            # Python bindings
├── share/             # Runtime assets (admin UI, Swagger UI)
├── docs/              # Documentation (architecture.md, user-manual)
├── scripts/           # Utility scripts (Mermaid validation)
├── cmake/             # CMake modules (sources, tests)
└── fuzz/              # Fuzz targets
```

### Module map (src ↔ include)

csilk separates **public** headers (`include/csilk/`, installed) from
**internal** implementation (`src/`, never installed). A `src/` module's
public API does not always sit in a same-named `include/csilk/` directory;
the table maps each implementation module to where its public surface lives:

| `src/` module | Public headers (`include/csilk/`) | Notes |
|---|---|---|
| app | `app/`, `app/admin.h`, `app/workflow.h`, `app/workflow_wal.h` | |
| core | `core/` | |
| middleware | `core/middleware.h` | middleware API is part of core |
| protocols | `protocols/` | |
| drivers (ai/cipher/perm/vector) | `drivers/` | |
| data (DB drivers) | `drivers/db.h` | DB drivers share the `drivers/` namespace |
| security (perm.c) | `drivers/perm.h` | perm API is exposed via `drivers/` |
| messaging | `messaging/mq.h` | |
| reflection | `reflection/reflect.h` | |
| ai | `drivers/ai.h` | AI engine; driver interface under `drivers/` |
| workflow | `app/workflow.h`, `app/workflow_wal.h` | workflow API lives under `app/` |
| util | — (internal only) | no public API |

**Key architectural concepts:**

- **Onion middleware model**: Requests pass through a chain of handlers, each can pre-process, call `csilk_next()`, and post-process.
- **Segment-Based Trie router**: Prefix tree with fixed-array child nodes and SIMD segment boundary scanning for O(k) path lookup.
- **Arena allocator**: Request-scoped memory pool for zero-fragmentation allocations, reset between keep-alive requests.

- **libuv event loop**: Single-threaded by default; multi-worker via `SO_REUSEPORT` with configurable `worker_threads`.

## Coding Standards

- **C23**: Use standard C23 features. Prefer `static constexpr` over `#define` for constants, `[[nodiscard]]` for error-returning functions. Avoid platform-specific extensions unless necessary (and provide fallbacks).
- **Style**: We use `clang-format` to maintain consistent code style. Run `cmake --build build --target format` before committing.
- **Memory Safety**: Always check memory allocation results. Use the request-scoped `arena` whenever possible for temporary data.
- **Naming**: Functions use `csilk_` prefix. Internal functions use `_csilk_` prefix. Types use `_t` suffix. Macros use `CSILK_` prefix.
- **Documentation**: Document all new public APIs and internal functions using Doxygen comments (`/** ... */` style). Public APIs go in `include/` with `@brief`, `@param`, `@return` tags. Implementation files in `src/` should include `@file` and `@brief` at minimum. Use `@copyright MIT License` for license attribution.

## Testing Guide

The framework has **120+ tests** across core, app, middleware, protocol, security, data, AI, reflection, and messaging modules.

**Run all tests:**
```bash
cd build && ctest --output-on-failure
```

**Run a single test:**
```bash
cd build && ctest -R test_router --output-on-failure
```

**Run tests by category:**
```bash
# Core tests only
ctest -R "^test_arena|^test_config|^test_context|^test_router|^test_server|^test_url"

# Middleware tests
ctest -R "^test_auth|^test_cors|^test_csrf|^test_gzip|^test_jwt|^test_session|^test_sse"

# Memory leak detection (ASan)
cmake -DUSE_ASAN=ON .. && ctest --output-on-failure

# OOM (Out-of-Memory) simulation tests
cmake -DENABLE_OOM_TEST=ON .. && ctest -R test_oom

# Fuzz testing
cmake -DUSE_FUZZER=ON .. && cmake --build . --target fuzz_test && ./fuzz_test -max_total_time=30
```

**Code coverage:**
```bash
cmake -DUSE_COVERAGE=ON -DCMAKE_BUILD_TYPE=Debug ..
cmake --build . --target coverage
# Open build/coverage/index.html in browser
```

**Add a new test:**
1. Create `tests/test_your_feature.c` with a `main()` returning 0 on success.
2. Add the test name to the appropriate list in `cmake/tests.cmake`.
3. Build and run: `ctest -R test_your_feature`.

## Debugging Guide

**AddressSanitizer (ASan):**
```bash
cmake -DUSE_ASAN=ON -DCMAKE_BUILD_TYPE=Debug ..
cmake --build . -j$(nproc)
./build/test_xxx  # ASan reports leaks/overruns on exit
```

**Debug with GDB:**
```bash
cmake -DCMAKE_BUILD_TYPE=Debug ..
cmake --build . -j$(nproc)
gdb --args ./build/test_router
(gdb) run
(gdb) bt  # backtrace on crash
```

**Valgrind (slower, more thorough):**
```bash
cmake -DCMAKE_BUILD_TYPE=Debug ..
cmake --build . -j$(nproc)
valgrind --leak-check=full --show-leak-kinds=all ./build/test_router
```

**Enable verbose logging:**
```c
// In your test or application:
csilk_log_set_level(CSILK_LOG_DEBUG);
// Or via config.yaml:
// logger:
//   level: debug
```

**Static analysis:**
```bash
cmake --build build --target tidy
```

**Understanding test failures:**
- Tests exit with code 0 on pass, non-zero on failure.
- Each test prints `PASS`/`FAIL` per sub-case.
- ASan failures print a detailed stack trace of the memory error.
- Use `ctest --output-on-failure -V` for verbose test output.

## Build, Test & Release Cookbook

Detailed build variants, sanitizer runs, and release steps live here so
[`AGENTS.md`](AGENTS.md) can stay focused on invariants.

### Build variants

```bash
# Core-only (Release; zero SQLite/libcurl linkage)
cmake -B build_core -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON

# Stable (all 5 optional modules) Debug with clang + OOM tests
cmake -B build_full -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON -DENABLE_OOM_TEST=ON
cmake --build build_full -j$(nproc)

# Native host tuning for benchmarks/profiling
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_ENABLE_NATIVE_ARCH=ON
```

Use a fresh `-B build_*` directory per sanitizer/backend variant; configuring an
existing tree mutates state. Changes under `cmake/`, `src/base/`, `src/runtime/`,
`src/http/`, `src/app/`, or `include/csilk/` must pass `ctest` in **both**
Core-Only and Stable builds, plus `contrib/build_all.sh` when SPI contracts change.

### Test groups

Tests are registered in `cmake/tests.cmake` in groups: core, app, middleware,
optional middleware module, protocols, OpenAPI, security, DB/data, reflection,
messaging, observability, and the integration family (`test_integration`,
`test_sse_integration`, `test_session_integration`,
`test_middleware_chain_integration`, `test_openapi_integration`,
`test_admin_integration`). Timeout-sensitive tests: `test_timeout` 10s;
`test_multi_worker`/`test_mq_concurrent` 30s;
`test_ws_concurrent`/`test_sse_concurrent` 15s;
`test_cmake_package_target_split` 180s. Always pass an explicit `--timeout`.
The stress family (`test_rcu_lifecycle_stress`, `test_hot_reload_stress`,
`test_hot_reload_10k_stress`, `test_core_concurrency_stress`,
`test_lfqueue_stress`, `test_uring_stale_stress`) carries a per-test 60s
`TIMEOUT` property (they spawn 512 threads / 10k iterations and exceed the
30s default under parallel `ctest -j` load); per-test properties take
precedence over a global `ctest --timeout`.

### Isolated (memory-capped) test runs

On Linux hosts with cgroup v2 user delegation (a `user@UID.service` cgroup
with the `memory` controller), `scripts/run_tests.sh` runs `ctest` inside a
per-user cgroup slice so a leaking or runaway test cannot exhaust host RAM
and freeze the machine. The whole ctest tree (plus every test binary it
spawns) is charged against the slice's `memory.max` / `memory.swap.max`
(optional `cpu.max` / `pids.max` caps), the slice's peak and OOM counters
are reported after the run, and the limits are restored afterwards:

```bash
# Default: 8G RAM cap, no swap, auto-detect build dir; ctest args after --
scripts/run_tests.sh -- -E test_integration --timeout 30 --output-on-failure

# Tighter/throttled run with a heavy parallel suite
scripts/run_tests.sh --mem 4G --cpu 150 --tasks 1024 --build build_full -j 8
```

The script exits `137` (with guidance to raise `--mem` or reduce `-j`)
when a process was OOM-killed at the cap. Options: `--build DIR` (default:
first of `build_full`, `build_core`, `build`), `--mem SIZE` ($CSILK_TEST_MEM,
default `8G`), `--swap SIZE` ($CSILK_TEST_SWAP, default `0`), `--cpu PCT`
($CSILK_TEST_CPU_PCT, default none), `--tasks N` ($CSILK_TEST_TASKS,
default `4096`), `--slice NAME` ($CSILK_TEST_SLICE, default
`csilk-test.slice`), `--keep` (persist limits), `--no-isolate` (plain
ctest). Without cgroup delegation the script warns and falls back to an
unisolated `ctest` run.

### Sanitizers

```bash
# ASAN (Linux only; mutually exclusive with TSAN)
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DUSE_ASAN=ON -DENABLE_OOM_TEST=ON -DCSILK_BUILD_SHARED=ON

# TSAN
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DUSE_TSAN=ON -DENABLE_OOM_TEST=ON

# Coverage (gcc; TEST_OOM must be OFF)
cmake -B build -S . -DCMAKE_C_COMPILER=gcc -DCMAKE_BUILD_TYPE=Debug \
  -DUSE_COVERAGE=ON -DENABLE_OOM_TEST=OFF
```

CI runtime flags (suppressions live under `cmake/`):

```bash
ASAN_OPTIONS="detect_leaks=1:symbolize=1:abort_on_error=1" \
LSAN_OPTIONS="suppressions=$PWD/cmake/.lsan-suppressions" \
  ctest --test-dir build -E test_integration --output-on-failure

TSAN_OPTIONS="halt_on_error=1:print_suppressions=0:suppressions=$PWD/cmake/.tsan-suppressions" \
  ctest --test-dir build -E test_integration --output-on-failure

gcovr -r build --filter src/   # excludes flamegraph.c, redis_storage.c, workflow_debug.c
```

### io_uring backends (Linux)

```bash
# Native io_uring event loop
cmake -B build_uring -S . -DCMAKE_BUILD_TYPE=Debug -DCSILK_USE_URING=ON
cmake --build build_uring -j$(nproc)
ctest --test-dir build_uring --timeout 30 --output-on-failure

# libuv backend delegating to io_uring
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON
UV_USE_IO_URING=1 ctest --test-dir build --output-on-failure
```

### Benchmarking & profiling

Benchmark/profiling builds must use `-DCSILK_ENABLE_NATIVE_ARCH=ON`. Run
`scripts/run_benchmarks.sh` and compare against prior results with
`scripts/compare_benchmarks.py`. `src/modules/observability/flamegraph.c`
provides backtrace sampling (excluded from coverage by `.gcovr`);
`scripts/profile.sh` wraps perf/flamegraph.

### Fuzzing

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang-19 \
  -DUSE_ASAN=ON -DUSE_FUZZER=ON
cmake --build build --target fuzz_test fuzz_yaml fuzz_url fuzz_headers fuzz_h2 fuzz_websocket
./fuzz_test -max_total_time=120 -dict=fuzz/fuzz.dict fuzz/corpus/fuzz_test
```

`fuzz_sql_rewrite` additionally requires `-DCSILK_BUILD_STABLE=ON` (or
`CSILK_ENABLE_DB`). `fuzz_raft_rpc`, `fuzz_mcp`, `fuzz_h3`, and `fuzz_wasm` live
under their `contrib/` packages. Seed corpora live in `fuzz/corpus/<name>/`
(core) and `contrib/<pkg>/fuzz/corpus/` (contrib). The CI contrib job builds,
tests, lints (clang-tidy), and smoke-runs the contrib fuzzers via
`bash ./contrib/build_all.sh --tidy --fuzzers [PREFIX]` (add
`--fuzz-time N` to change the smoke-run duration).

### Python bindings

Build the shared library first: `cmake --build build_full --target csilk_shared`.
Then:

```bash
export LIBCSILK_PATH=$PWD/build_full/libcsilk.so
export PYTHONPATH=$PWD/python
# under python/tests/: test_csilk.py, test_middleware_bindings.py,
# test_test_context_compat.py, test_asyncio_support.py, and
CSILK_ABI_PROBE_BIN="$PWD/build_full/test_python_abi" CSILK_REQUIRE_ABI_PROBE=1 \
  python3 python/tests/test_abi_layout.py
```

`python/setup.py` drives PyPI wheel generation. Any change to public structs
mirrored by `ctypes` must also update `tests/core/test_python_abi.c` and keep
`test_abi_layout.py` passing.

### Versioning & release

The version lives only in `cmake/options.cmake`
(`CSILK_VERSION_MAJOR/MINOR/PATCH`) — never edit version strings elsewhere.
Bump with `scripts/tag-release.sh <new-version>` (updates all 18 locations) and
verify with `./scripts/check_version_sync.sh` (`--expected <ver>` for releases).

### Pre-commit gates

Every gate below must pass before a PR merges:

```bash
cmake --build build_full --target check-format
cmake --build build_full --target tidy
cmake --build build_full --target check-layer-deps
bash ./scripts/check_sync_primitives.sh
bash ./scripts/check_abi_compatibility.sh build_full/libcsilk.so
./scripts/check_version_sync.sh
bash ./scripts/check_module_manifest.sh
bash ./scripts/check_tier_gates.sh
# After `cmake --build build --target csilk_shared` (Stable build):
bash ./scripts/check_tier_gates.sh --build-dir build --t2-frozen-check
python3 scripts/check_docs_paths.py
python3 scripts/check_mermaid.py .
ldd build_core/libcsilk.so | grep -qiE "sqlite|curl" && echo "FAIL: core links sqlite/curl"
```

Test execution (isolated, memory-capped) and the multi-variant gate:

```bash
# ctest inside a cgroup v2 slice: RAM cap + OOM verdict; degrades loudly if no delegation
./scripts/run_tests.sh --mem 8G -- -j 16 -E test_integration --timeout 30 --output-on-failure

# src/, include/ or cmake/ changed? all three variants + libuv/io_uring equivalence:
./scripts/verify_variants.sh            # adds --unit-only for a fast pass
```

When adding a public `csilk_*` symbol, regenerate the frozen baseline with
`bash ./scripts/check_abi_compatibility.sh --update-baseline build_full/libcsilk.so`
and commit the diff. When a source file moves, run
`python3 scripts/check_docs_paths.py --fix`.

## CI/CD Pipeline

The workflows live in `.github/workflows/ci.yml` (plus `coverage.yml`). Jobs:

- **test**: ubuntu-24.04 + macos × Debug + Release (`-DCSILK_BUILD_STABLE=ON`); ASAN on Linux Debug; Python bindings on Release/Linux Debug.
- **lint**: `check-format`, `check_version_sync.sh`, `check_sync_primitives.sh`, `check_abi_compatibility.sh` (SOVERSION 4, bidirectional), `check-layer-deps`, `check_module_manifest.sh`, `check_tier_gates.sh`, `check_docs_paths.py`, `check_mermaid.py`, `tidy`.
- **fuzz**: clang + ASAN + libFuzzer (`-DCSILK_BUILD_STABLE=ON`); core harnesses + `fuzz_sql_rewrite` with corpus replay.
- **arm64**: cross-compile via `aarch64-linux-gnu-gcc` (`-DCSILK_BUILD_STABLE=ON`).
- **io_uring**: libuv + `UV_USE_IO_URING=1` and native `CSILK_USE_URING=ON`.
- **tsan**: dedicated TSAN job with `halt_on_error=1`.
- **examples**: build examples and smoke-test `example_server` and `example_app`.
- **db_integration**: SQLite/PostgreSQL/MySQL/Redis/MongoDB against live service containers.
- **core-minimal**: Core-Only build; asserts zero SQLite/CURL in `ldd build_core/libcsilk.so`.
- **contrib**: builds and tests the standalone `contrib/` packages (see `contrib/README.md`).
- **coverage**: gcc + gcovr job (`coverage.yml`).
- **release**: version bump + tag + PyPI wheel + GitHub release.

**Before submitting a PR**, ensure your branch passes:
- [ ] `cmake --build build --target format` (code style)
- [ ] `cmake --build build --target tidy` (static analysis)
- [ ] `ctest --output-on-failure` (all tests pass)

## Pull Request Process

```mermaid
%%{init: {'theme': 'base', 'themeVariables': {'background': '#2E3440','primaryColor':'#81A1C1','primaryBorderColor':'#4C566A','primaryTextColor':'#ECEFF4','secondaryColor':'#3B4252','secondaryBorderColor':'#434C5E','secondaryTextColor':'#D8DEE9','lineColor':'#81A1C1','textColor':'#ECEFF4','mainBkg':'#3B4252','nodeBorder':'#4C566A','clusterBkg':'#2E3440','clusterBorder':'#4C566A','titleColor':'#ECEFF4','edgeLabelBackground':'#3B4252','nodeTextColor':'#ECEFF4'}, 'flowchart': {'htmlLabels': true, 'curve': 'basis'}}}%%
graph LR
    A["fa:fa-code-fork Create feature branch<br/>git checkout -b feat/xxx"] --> B["fa:fa-wrench Implement + test<br/>Add tests & verify locally"]
    B --> C["fa:fa-check-circle Verify<br/>ctest --output-on-failure<br/>cmake --build . --target tidy<br/>cmake --build . --target format"]
    C --> D["fa:fa-upload Push to fork<br/>git push origin feat/xxx"]
    D --> E{"fa:fa-github Open PR<br/>against main branch"}
    E --> F["fa:fa-robot CI Checks<br/>build + test + fuzz<br/>Mermaid validation<br/>clang-tidy"]
    F --> G{"fa:fa-comments Code Review"}
    G -- "Changes requested" --> B
    G -- "Approved" --> H["fa:fa-check-square-o Merge<br/>Squash & merge"]
    H --> I["fa:fa-trash Clean up<br/>Delete feature branch"]

    style A fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
    style B fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
    style C fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
    style D fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
    style E fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
    style F fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
    style G fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
    style H fill:#3B4252,stroke:#A3BE8C,color:#ECEFF4
    style I fill:#3B4252,stroke:#BF616A,color:#ECEFF4
```

1. **Create a new branch** for your work:
   ```bash
   git checkout -b feature/your-feature-name
   ```
2. **Implement your changes** and add tests if applicable.
3. **Verify your changes**:
   - Run `ctest --output-on-failure` to ensure no regressions.
   - Run `cmake --build build --target tidy` to check for static analysis issues.
   - Run `cmake --build build --target format` to ensure code style consistency.
4. **Commit your changes** with a clear and concise message:
   ```bash
   git add -A && git commit -m "feat: brief description of changes"
   ```
5. **Push to your fork** and **open a Pull Request** against the `main` branch.

**PR title conventions:**
- `feat:` — New feature
- `fix:` — Bug fix
- `test:` — Test additions or improvements
- `docs:` — Documentation changes
- `perf:` — Performance improvements
- `refactor:` — Code restructuring
- `ci:` — CI/CD changes

## Contrib Package Lifecycle

Standalone extension packages under `contrib/` are governed by four maintenance
tiers (see `contrib/README.md` for the current tier table). Each package's
`README.md` carries a machine-readable `csilk-contrib-meta` block
(Owner / Tier / Review-By) validated by `scripts/check_tier_gates.sh`.

API evolution policy per tier:

- **Active** (`grpc`, `permission`, `db-drivers`, `http3`): evolve in lockstep
  with Web Core on the same SOVERSION cadence. Public `csilk_*` symbols added
  here must also pass `scripts/check_abi_compatibility.sh` against the frozen
  baseline.
- **Maintenance** (`ai`, `workflow`, `mcp`, `vector`, `raft`): feature-complete.
  Only bug fixes and SPI-compatibility patches are accepted. New features require
  a review, an explicit tier upgrade in the package's `csilk-contrib-meta` block,
  and a renewed `Review-By` date.
- **Experimental** (`wasm`): opt-in build (`--with-wasm`), excluded from the ABI
  baseline; no API stability guarantees.
- **Deprecated** (`python`): frozen legacy wrappers; removed at the next
  SOVERSION major bump.

In-repo T2 module APIs (`db`, `mq`, `observability`, `middleware`, `openapi`)
are additionally frozen at the symbol level: any new exported `csilk_*` symbol
fails `scripts/check_tier_gates.sh --t2-frozen-check` unless the baseline in
`cmake/abi_t2/<module>_frozen_symbols.txt` is deliberately regenerated via
`--update-t2-baseline` and the diff is committed and reviewed.

## Bug Reports

If you find a bug, please open an issue on GitHub with:
- A clear description of the problem.
- Steps to reproduce the issue.
- Expected vs. actual behavior.
- Your environment (OS, compiler version, libuv version).

## License

By contributing to csilk, you agree that your contributions will be licensed under the project's [MIT License](LICENSE).
