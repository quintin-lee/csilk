# csilk

[English](README.md) | [中文](README.zh-CN.md)

![License](https://img.shields.io/github/license/csilk-dev/csilk)
![CI](https://github.com/csilk-dev/csilk/actions/workflows/ci.yml/badge.svg)
![Release](https://github.com/csilk-dev/csilk/actions/workflows/release.yml/badge.svg)

A lightweight (~150KB static binary, < 2 MB RSS per 10K keep-alive connections) HTTP web framework written in C23, delivering **P99 latency ≤ 5ms under 10K QPS** on commodity hardware. Inspired by Gin (Golang) and built on top of **libuv (with Linux `UV_USE_IO_URING=1` support)**, llhttp, nghttp2, and yyjson.


## Features

- 🚀 **P99 latency ≤ 5ms under 10K QPS** using libuv (with `UV_USE_IO_URING=1` on Linux) for asynchronous I/O
- **Zero-copy HTTP Parsing** — Directly references TCP/SSL receive buffers using string views (`csilk_str_view_t`), avoiding heap `malloc`/`free` churn for HTTP URLs, headers, and bodies.
- **Zero-copy Static File Serving** via `sendfile` integration
- **SIMD-accelerated routing** — AVX2 (x86_64): ~50ns/route, NEON (aarch64): ~80ns/route
- **Lock-free per-worker connection pool** for multi-core scaling (linear ~200K QPS on 16 cores)
- **Real-time CPU Flame Graph** — Backtrace sampling for performance profiling in admin dashboard
- **Hot Reload** — Swap router at runtime without restart
- 📬 **Internal Event Bus** - Asynchronous, thread-safe Message Queue with middleware and subscriber support
- 📈 **Native Prometheus Metrics** - Built-in observability for QPS, latency, and status codes
- 🖥️ **Unified Admin Dashboard** - Web-based real-time monitoring of HTTP, MQ, and CPU flame graphs
- 🛡️ **Native HTTPS/TLS support** via OpenSSL integration (TLS 1.3 **MUST** be used in production)
- 🌐 **HTTP/2 support** via nghttp2 (ALPN negotiation, multiplexing, HPACK, Server Push, zero-copy `map_set_view` header materialization, and 4.47M ops/s stream recycling pool)
- ⏳ **Managed AsyncOp Lifecycle** (`csilk_async_op_t`) — Generation tag and request sequence validation against ABA, and asynchronous timer cleanup on event loop
- 🔑 **JWT (JSON Web Token)** authentication middleware (HS256)
- 🔌 **Extensible Hook system** for lifecycle events (Server, Connection, Request)
- 🔧 **Pluggable Crypto Driver** for custom hashing and UUID algorithms
- 🔐 **Pluggable Cipher Driver** for AES-256-GCM, RSA-OAEP, and RSA-PSS
- 🗄️ **Pluggable Database Drivers** - SQLite, MySQL, PostgreSQL, MongoDB, Redis with **Native Prepared Statements** (`csilk_stmt_prepare`, `csilk_stmt_bind_*`) and **Nested Transaction Savepoint Guards** (`csilk_tx_scope_*`)
- 🔄 **Flyway-Style Database Migration Engine** (`csilk/drivers/db/migration.h`) — Automatic `V<num>__<name>.sql` script discovery, distributed lease-lock mutex (`schema_migration_lock`), CRLF-normalized SHA-256 tamper checks, transactional execution, and legacy auto-baseline for SQLite & PostgreSQL
- 🤖 **AI, Agent, Vector, Raft & MCP Companion Ecosystem** ([`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai), `v2.1.0+`) — Autonomous ReAct Agent loop (`csilk_ai_react_loop_*`, modular `csilk_workflow::{core,agent,grid}` targets), end-to-end AI tracing, Model Context Protocol (`csilk_mcp_*`) stdio pool, Raft consensus, and tunable SIMD HNSW vector DB (`csilk_vector_db_*`) live in the standalone `csilk-ai` companion repository built atop `csilk` SPIs.
- 🔧 Middleware support (logger, recovery, auth, CORS, CSRF, rate limiting, static files)

- 🌐 RESTful API routing with parameter handling and route groups
- 📦 High-Performance JSON support via yyjson (parse, serialize, error responses, reflection binding)
- 🍪 Cookie parsing and setting (with Max-Age, Secure, HttpOnly, etc.)
- 🔌 WebSocket support (RFC 6455 handshake, frame send/receive)
- 📡 Server-Sent Events (SSE) with csilk_sse_init/send/close
- 📦 Gzip response compression middleware (with intelligent skipping for media)
- 📤 Multipart/form-data file upload parsing
- 🔍 URL parsing and query string handling
- 📝 URL-encoded form body parsing (`csilk_parse_form_urlencoded`, `csilk_for_each_form_field`)
- ⚡ Keep-alive connection support
- 🛡️ Graceful error handling with panic recovery (`csilk_panic` → deferred cleanup → 500)
- 📋 YAML configuration (server, logger, CORS, rate limit, static files, middleware)
- 🏗️ Arena allocator for request-scoped memory management (~3 CPU instructions per alloc, ≤ 5ns reset)
- **Deferred Cleanup API** (`csilk_ctx_defer`) — panic-safe resource management
- **Opaque Context API** for ABI stability
- **Built-in Health Check** handler (/healthz)
- **Request ID middleware** for end-to-end tracing (X-Request-Id)
- 📊 **OpenTelemetry W3C Tracing & OTLP Exporter** — Parse/propagate `traceparent` & `X-Trace-Id` headers with OTLP JSON/gRPC batch exporter (`csilk_otlp_exporter_new`, `csilk_otlp_exporter_record_span`) for Jaeger/Zipkin
- ⚡ **Circuit Breaker Middleware** — CLOSED, OPEN, HALF_OPEN fault-tolerant protection (`csilk_circuit_breaker_middleware`)
- ⏳ **Sliding Window Rate Limiter** — Boundary-burst protection via weighted log/counter sliding windows (`csilk_sliding_rate_limit_middleware`)
- 🌐 **HTTP/JSON <-> gRPC Transcoding Gateway** — Zero-copy 5-byte frame encoder (`csilk_grpc_frame_encode`) and HTTP/JSON to gRPC transcoding (`csilk_grpc_gateway_middleware`)
- 🚀 **SWAR/SIMD Parallel Prefix Matching** — 64-bit parallel SWAR comparison (`_csilk_common_prefix_len_fast`) and 64-byte cache-line aligned Arena memory pool
- 🐍 **Python CFFI/ctypes Bindings** — Native Python wrappers (`CircuitBreaker`, `SlidingLimiter`, `trace_middleware`), plus native `async def` coroutine routing support
- **WAF (Web Application Firewall)** middleware
- 🛡️ **Dynamic Rule WAF Filter & OTLP APM Dashboard** — Dynamic regex & CIDR IP WAF filtering (`csilk_waf_filter_*`) and lock-free 2048-span W3C trace context ring buffer (`csilk_otlp_tracer_start_span`) with single-page embedded Web APM Dashboard (`/admin/apm`)

### 📐 ABI Stability & Modularity (v2.0 / SOVERSION 5 — Web Core + Optional Modules + `contrib/`)

- 🔒 **Opaque ABI & SOVERSION 5** — Clean Core vs Optional Module boundaries with `libcsilk.map` (`csilk_*` whitelist) and automated bidirectional ABI symbol checks (`check_abi_compatibility.sh`).
- 🧩 **Standalone `contrib/` & Companion `csilk-ai` Ecosystem** — Active Web & Protocol extensions (`grpc`, `permission`, `http3`, `db-drivers`, and experimental `wasm`) are built as standalone CMake packages under [`contrib/`](contrib/README.md) via [`plugin_spi.h`](include/csilk/core/plugin_spi.h) and [`h3_spi.h`](include/csilk/core/h3_spi.h). AI/Agent/Consensus packages (`ai`, `vector`, `raft`, `workflow`, `mcp`) live in the companion [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) repository.
- 📦 **Global Package Management & Distribution** — Verified `vcpkg` ports (`cmake/ports/csilk`), modern `Conan 2.0+` recipes (`conanfile.py`), Homebrew Formula (`Formula/csilk.rb`), and GitHub Actions OIDC Trusted Publishing for PyPI (`wheels.yml`).
- 📊 **Industrial-Grade Performance Benchmarks** — 100,000 Keep-Alive connections with **~3.8 MB RSS**, P99 latency **< 2ms**, and up to **228K QPS** (see `benchmarks/COMPARATIVE_BENCHMARK_WHITEPAPER.md`).

## Architecture Overview

```mermaid
%%{init: {
  'theme': 'base',
  'themeVariables': {
    'background': '#2E3440',
    'primaryColor': '#81A1C1',
    'primaryBorderColor': '#4C566A',
    'primaryTextColor': '#ECEFF4',
    'secondaryColor': '#3B4252',
    'secondaryBorderColor': '#434C5E',
    'secondaryTextColor': '#D8DEE9',
    'lineColor': '#81A1C1',
    'textColor': '#ECEFF4',
    'mainBkg': '#3B4252',
    'nodeBorder': '#4C566A',
    'clusterBkg': '#2E3440',
    'clusterBorder': '#4C566A',
    'titleColor': '#ECEFF4',
    'edgeLabelBackground': '#3B4252',
    'nodeTextColor': '#ECEFF4'
  },
  'flowchart': {'htmlLabels': true, 'curve': 'basis'}
}}%%
graph TB
    subgraph application["fa:fa-code Application Layer"]
        BH["fa:fa-users User Handlers & Business Logic"]
        APP["fa:fa-cube csilk_app_t (High-Level API)"]
    end

    subgraph middleware["fa:fa-shield Middleware Layer"]
        direction LR
        REC["fa:fa-medkit Recovery"]
        LOG["fa:fa-clock Logger"]
        AUTH["fa:fa-key Auth/JWT"]
        CORS["fa:fa-globe CORS"]
        RL["fa:fa-gauge Rate Limit"]
        WAF["fa:fa-fire WAF"]
        GZ["fa:fa-archive Gzip"]
        MET["fa:fa-chart-bar Metrics"]
    end

    subgraph core["fa:fa-cogs Core Framework"]
        SRV["fa:fa-server Server (libuv event loop)"]
        RTR["fa:fa-sitemap Router (Segment Trie, ~50ns/lookup)"]
        CTX["fa:fa-exchange Context (csilk_ctx_t)"]
        ARENA["fa:fa-database Arena Allocator (~3 CPU instr/alloc)"]
        H2["fa:fa-code-fork HTTP/2 (nghttp2)"]
        TLS["fa:fa-lock OpenSSL (TLS 1.3)"]
        WS["fa:fa-plug WebSocket"]
        MQ["fa:fa-envelope Message Queue"]
        DB["fa:fa-database DB Abstraction Layer"]
    end

    subgraph infra["fa:fa-hdd Infrastructure"]
        UV["fa:fa-sync-alt libuv (Async I/O)"]
        LL["fa:fa-file-code llhttp (HTTP/1.1)"]
        CJ["fa:fa-file-code yyjson"]
        YM["fa:fa-file-text libyaml"]
        ZL["fa:fa-archive zlib"]
        SQL["fa:fa-database SQLite3"]
    end

    BH --> APP
    APP --> SRV
    SRV --> RTR
    SRV --> CTX
    CTX --> ARENA
    SRV --> H2
    SRV --> TLS
    SRV --> WS
    SRV --> MQ
    SRV --> UV
    SRV --> LL
    SRV --> CJ
    SRV --> YM
    SRV --> ZL
    DB --> SQL
```

## Framework Comparison

| Dimension | csilk (C) | Gin (Go) | Express (Node.js) |
|:----------|:---------:|:--------:|:-----------------:|
| **Binary Size** | ~150 KB | ~15 MB | N/A (interpreted) |
| **P99 Latency (10K QPS)** | ≤ 5 ms | ~3 ms | ~50 ms |
| **Max Throughput (4 cores)** | ~200K QPS | ~80K QPS | ~10K QPS |
| **Memory per 10K connections** | ≤ 2 MB RSS | ~20 MB RSS | ~50 MB RSS |

## Dependencies

- [libuv](https://github.com/libuv/libuv) - Asynchronous I/O library (supports `UV_USE_IO_URING=1` on Linux)
- [llhttp](https://github.com/nodejs/llhttp) - HTTP/1.1 parser
- [nghttp2](https://github.com/nghttp2/nghttp2) - HTTP/2 library
- [yyjson](https://github.com/ibireme/yyjson) - High-performance JSON parser and serializer
- [libyaml](https://github.com/yaml/libyaml) - YAML parser
- [OpenSSL](https://www.openssl.org/) - TLS/SSL and Cryptographic library
- [zlib](https://www.zlib.net/) - Gzip compression
- [sqlite3](https://www.sqlite.org/) - Embedded SQL database *(optional: DB module only)*

yyjson (and llhttp/nghttp2 when not installed on the system) are automatically fetched during build via CMake's FetchContent. Web Core requires only libuv, libyaml, OpenSSL, zlib, llhttp, and nghttp2; sqlite3 is only required when enabling `-DCSILK_BUILD_STABLE=ON` or `-DCSILK_ENABLE_DB=ON` (AI/Vector/MCP extensions in the companion [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) repo require `libcurl`).

For global package management support, `csilk` has been integrated with major C/C++ dependency managers:

* **vcpkg (CMake)**: `vcpkg install csilk`
* **Conan 2.0+**: `conan create . --version 2.0.2`
* **Homebrew (macOS)**: `brew install csilk-dev/tap/csilk`

### Installation (Debian/Ubuntu)
```bash
# Web Core minimal dependencies (zero SQLite3 / libcurl)
sudo apt install libyaml-dev libssl-dev zlib1g-dev libuv1-dev

# Additional packages for -DCSILK_BUILD_STABLE=ON (DB)
sudo apt install libsqlite3-dev
```

## Supported Platforms

csilk **MUST** be compiled with a C23-compatible compiler (`static constexpr`, `nullptr`, `bool` keywords). GCC 13+ and Clang 19+ are the only supported compilers.

### Compilers

| Compiler        | Minimum Version | Notes                                                    |
|-----------------|:--------------:|----------------------------------------------------------|
| **GCC**         | 13+            | Full C23 support. Primary CI target on Ubuntu 24.04.     |
| **Clang**       | 19+            | C23 `constexpr` support. libFuzzer fuzzing.              |
| **Apple Clang** | —              | Not supported — lacks C23 `constexpr` and `nullptr`.     |
| **MSVC**        | —              | Not supported — POSIX APIs (libuv, pthread, sys/socket). |

### Operating Systems

| Platform          | Status      | Notes                                                       |
|-------------------|:-----------:|-------------------------------------------------------------|
| **Linux**         | Supported   | Ubuntu 24.04 (CI), Debian 12+, any glibc-based distro.      |
| **macOS**         | Supported (single-worker) | Missing `pthread_barrier_t` in multi-worker mode on macOS-14. |
| **Windows**       | Not planned | POSIX dependency surface too large (libuv may enable).      |
| **musl / Alpine** | Untested    | Likely compatible; no CI coverage.                          |

### Dependency Versions

| Dependency     | Minimum   | Purpose                        |
|----------------|:---------:|--------------------------------|
| CMake          | 3.24      | Build system                   |
| OpenSSL        | 1.1.1     | TLS, crypto, JWT (HS256)       |
| libcurl        | 7.80.0    | HTTP client (AI drivers)       |
| libyaml        | 0.2.0     | Configuration parsing          |
| zlib           | 1.2.0     | Gzip compression               |
| sqlite3        | 3.20.0    | Embedded database              |
| pthread        | —         | Threading (system)             |

## Building

### Prerequisites

- CMake 3.24 or higher (**MUST** be available in `$PATH`)
- C compiler with C23 support (GCC 13+ or Clang 19+)
- Git (for fetching dependencies)
- System dependencies: `sudo apt install libyaml-dev libssl-dev zlib1g-dev libcurl4-openssl-dev libsqlite3-dev`
- OpenSSL 1.1.1+ (**MUST** for TLS/HTTPS and JWT support)
- libcurl 7.80.0+ (**MUST** for AI driver HTTP transport)

### Build Steps

```bash
# Clone the repository
git clone https://github.com/yourusername/csilk.git
cd csilk

# Create a build directory
mkdir build && cd build

# Configure with CMake
cmake ..

# Build
make

# By default, csilk builds both static (.a) and shared (.so) modular libraries with libuv.
# On Linux, set UV_USE_IO_URING=1 at runtime to delegate libuv I/O to io_uring.

# Available CMake options:
#   -DCSILK_BUILD_STABLE=OFF             Build T1 Web Core only (OFF) or enable all T2 supported modules (ON)
#   -DCSILK_ENABLE_DB=OFF                Optional Database drivers & migrations
#   -DCSILK_ENABLE_MQ=OFF                Optional Message Queue & PubSub / WAL
#   -DCSILK_ENABLE_OBSERVABILITY=OFF     Optional OTLP tracing/exporter, CPU flamegraph & Admin Dashboard
#   -DCSILK_ENABLE_MIDDLEWARE=OFF        Optional middleware suite: sessions, rate limiting, WAF, CSRF, token auth, circuit breaker
#   -DCSILK_ENABLE_OPENAPI=OFF           Optional OpenAPI 3.0 spec generator & Swagger UI endpoints
#   -DCSILK_BUILD_SHARED=ON              Build dynamic libraries in addition to static (default ON)
#   -DUSE_ASAN=ON                        Enable AddressSanitizer (default OFF)
#   -DUSE_TSAN=ON                        Enable ThreadSanitizer (default OFF)
#   -DUSE_FUZZER=ON                      Enable libFuzzer (default OFF)

# Run tests (excludes integration, ~28s)
ctest -E test_integration --output-on-failure

# Run with coverage (requires gcc + gcovr)
cmake -B build_cov -S . -DCMAKE_C_COMPILER=gcc -DUSE_COVERAGE=ON
cmake --build build_cov
ctest --test-dir build_cov -E test_integration --output-on-failure
gcovr -r build_cov --filter src/  # 74% line coverage gate
```

## Modular Sub-Libraries & Integration

> **Core vs Optional Module Architecture**: By default (`-DCSILK_BUILD_STABLE=OFF`), csilk builds only the **T1 Web Core** — 4 layered libraries (`base`, `runtime`, `http`, `app`) — with zero `sqlite3` / `libcurl` dependencies. SOVERSION 5 keeps the 4 Web Core layers plus 5 in-repo optional modules declared in `cmake/modules.manifest` (`db`, `mq`, `observability`, `middleware`, `openapi`), while extracting Web/Protocol extensions (`grpc`, `permission`, `http3`, `db-drivers`, `wasm`) into standalone [`contrib/`](contrib/README.md) packages and AI/Agent/Consensus packages (`ai`, `vector`, `raft`, `workflow`, `mcp`) into [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai).

csilk is decomposed into 4 layered Web Core libraries plus 5 optional domain modules (alongside the `csilk::csilk` umbrella), available as static (`.a`) and shared (`.so`) libraries:

| Module Target | Shared Target | Static Archive | Dynamic Library | Description |
|:---|:---|:---|:---|:---|
| `csilk::base` | `csilk::base_shared` | `libcsilk-base.a` | `libcsilk-base.so` | *(Core)* Foundation primitives (arena, header map, KV store, URL/SSRF) + JSON and crypto |
| `csilk::runtime` | `csilk::runtime_shared` | `libcsilk-runtime.a` | `libcsilk-runtime.so` | *(Core)* Context, router, multi-worker server, RCU hot reload, config, TLS engine |
| `csilk::http` | `csilk::http_shared` | `libcsilk-http.a` | `libcsilk-http.so` | *(Core)* HTTP/1.1, HTTP/2, WebSocket/rooms, SSE |
| `csilk::app` | `csilk::app_shared` | `libcsilk-app.a` | `libcsilk-app.so` | *(Core)* High-level `csilk_app_t` builder, route groups and core middleware (recovery, logger, request-id, CORS, gzip, static, multipart, validation) |
| `csilk::observability` | `csilk::observability_shared` | `libcsilk-observability.a` | `libcsilk-observability.so` | *(Optional `-DCSILK_ENABLE_OBSERVABILITY`)* Metrics middleware, OTLP tracing/exporter, CPU flamegraph, Admin Dashboard |
| `csilk::db` | `csilk::db_shared` | `libcsilk-db.a` | `libcsilk-db.so` | *(Optional `-DCSILK_ENABLE_DB`)* Database abstraction, built-in SQLite & PostgreSQL, prepared statements, migrations (MySQL/Redis/MongoDB via `contrib/db-drivers`) |
| `csilk::mq` | `csilk::mq_shared` | `libcsilk-mq.a` | `libcsilk-mq.so` | *(Optional `-DCSILK_ENABLE_MQ`)* Internal event bus, PubSub, WAL persistence |
| `csilk::middleware` | `csilk::middleware_shared` | `libcsilk-middleware.a` | `libcsilk-middleware.so` | *(Optional `-DCSILK_ENABLE_MIDDLEWARE`)* Sessions & session stores, JWT, fixed/keyed/sliding rate limiting, WAF, CSRF, token auth, circuit breaker (`csilk/middleware/middleware.h`) |
| `csilk::openapi` | `csilk::openapi_shared` | `libcsilk-openapi.a` | `libcsilk-openapi.so` | *(Optional `-DCSILK_ENABLE_OPENAPI`)* Reflection engine, OpenAPI 3.0 JSON generator & Swagger UI (`csilk/openapi/openapi.h`) |
| `csilk::csilk` | `csilk::shared` | `libcsilk.a` | `libcsilk.so` | Umbrella target aggregating Web Core plus all currently enabled optional modules |

For `grpc`, `permission`, `http3`, `db-drivers`, and `wasm` standalone builds (`contrib/`), install `csilk` first and see [`contrib/README.md`](contrib/README.md) for the dependency DAG and build order (`./contrib/build_all.sh <prefix>`). For `ai`, `vector`, `raft`, `workflow`, and `mcp`, see [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) (`v2.1.0+`, requires `csilk >= 2.0.0`).

### CMake Integration

```cmake
find_package(csilk REQUIRED)

# Link the umbrella target, or a single layer such as csilk::app / csilk::http:
add_executable(my_app main.c)
target_link_libraries(my_app PRIVATE csilk::csilk)
```

### pkg-config Integration

```bash
pkg-config --cflags --libs csilk
```

### Docker

```bash
# Build the Docker image
docker build -t csilk .

# Run a container
docker run -p 8080:8080 csilk

# Override config
docker run -p 8080:8080 -v $(pwd)/custom_config.yaml:/etc/csilk/config.yaml csilk
```

## Project Scaffolding

Csilk provides a scaffolding tool (`csilkskel`) to quickly bootstrap a new project with a professional layered architecture, built-in Swagger UI, and Admin Dashboard.

```bash
python3 scripts/csilkskel -n my-service
```

## Documentation

API documentation is written using **Doxygen** comments throughout the codebase. All public API functions, types, enums, and macros in the headers (`include/csilk/csilk.h`, `include/csilk/app/app.h`, `src/internal/internal.h`, `include/csilk/openapi/reflect.h`) are fully documented with `@brief`, `@param`, and `@return` tags. Implementation files in `src/` subdirectories also carry complete Doxygen documentation with consistent `@copyright` and license annotations.

Online documentation is available at: **[https://csilk-dev.github.io/csilk/](https://csilk-dev.github.io/csilk/)**

To generate HTML documentation locally:

```bash
cd build && cmake .. && make docs     # Or: doxygen Doxyfile
```

Open `docs/html/index.html` in your browser to browse the API reference.

### Module Design Documents

Deep-dive architectural documentation for each core subsystem is available under `docs/en/module-design/`:

| Module | Document | Covers |
|--------|----------|--------|
| Server Core | [server.md](docs/en/module-design/server.md) | libuv event loop, TLS/ALPN, HTTP/2, worker pool, graceful shutdown |
| App Layer | [app.md](docs/en/module-design/app.md) | csilk_app_t facade, bootstrap sequence, route group matching, static files |
| Router | [router.md](docs/en/module-design/router.md) | Segment-based prefix trie, SIMD-accelerated matching, param extraction |
| Context | [context.md](docs/en/module-design/context.md) | Request/response lifecycle, arena allocator, deferred cleanup |
| Arena | [arena.md](docs/en/module-design/arena.md) | Bump allocator, zero-copy headers, SIMD memcpy |
| Middleware | [middleware.md](docs/en/module-design/middleware.md) | Onion model, chain assembly, 23 built-in middleware modules |
| Data | [data.md](docs/en/module-design/data.md) | DB abstraction, pluggable drivers, connection pool, JSON results |
| Messaging | [messaging.md](docs/en/module-design/messaging.md) | Event bus, pub/sub, uv_async_t dispatch, WAL persistence |
| Security | [security.md](docs/en/module-design/security.md) | RBAC, JWT, CSRF, CORS, WAF, rate limiter |
| Protocols | [protocols.md](docs/en/module-design/protocols.md) | WebSocket, SSE, Swagger UI, WebSocket Rooms |
| HTTP/2 Stack | [http2-stack.md](docs/en/module-design/http2-stack.md) | nghttp2 integration, zero-copy header materialization, stream pool |
| Drivers | [drivers.md](docs/en/module-design/drivers.md) | AI/Cipher/DB/Perm/Vector DB pluggable driver lifecycle |
| Metrics | [metrics.md](docs/en/module-design/metrics.md) | Prometheus, lock-free counters, latency histograms |
| AI Engine | [ai.md](docs/en/module-design/ai.md) | Unified chat/embeddings, tool calls, streaming |
| Workflow *(moved)* | [workflow.md](docs/en/module-design/workflow.md) | Pointer to `csilk-dev/csilk-ai` (DAG scheduler, WAL resume, ReAct loop) |
| Reflection | [reflection.md](docs/en/module-design/reflection.md) | Runtime type introspection, JSON binding |
| Crypto | [crypto.md](docs/en/module-design/crypto.md) | SHA-256, HMAC, UUID, random |
| Hooks | [hooks.md](docs/en/module-design/hooks.md) | Server/Connection/Request lifecycle hooks |

### Documentation Coverage

| Component | Status |
|-----------|--------|
| `include/csilk/` (public API hierarchy) | Fully documented |
| `src/core/` (kernel implementation) | Fully documented |
| `src/app/` (app layer) | Fully documented |
| `src/drivers/ai/`, `src/drivers/db/`, `src/drivers/perm/` | Fully documented |
| `src/middleware/` (middleware) | Fully documented |
| `src/drivers/` (driver implementations) | Fully documented |
| `examples/` (example code) | Fully documented |

## Usage

### Simple Server Example

```c
#include "csilk/csilk.h"

void hello_handler(csilk_ctx_t* c) {
    csilk_string(c, 200, "Hello World!");
}

void ping_handler(csilk_ctx_t* c) {
    csilk_string(c, 200, "pong");
}

int main() {
    // Create router
    csilk_router_t* router = csilk_router_new();

    // Define routes
    csilk_handler_t hello_handlers[] = {hello_handler};
    csilk_router_add(router, "GET", "/", hello_handlers, 1);

    csilk_handler_t ping_handlers[] = {ping_handler};
    csilk_router_add(router, "GET", "/ping", ping_handlers, 1);

    // Create and run server
    csilk_server_t* server = csilk_server_new(router);
    csilk_server_run(server, 8080);

    // Cleanup (never reached in this example)
    csilk_server_free(server);
    csilk_router_free(router);

    return 0;
}
```

### Route Groups

```c
// Define handlers
void data_handler(csilk_ctx_t* c) {
    csilk_string(c, 200, "data response");
}

int main() {
    csilk_router_t* router = csilk_router_new();

    // Create a route group with "/api" prefix
    csilk_group_t* api = csilk_group_new(router, "/api");

    // Use convenience macros to add routes
    csilk_GET(api, "/data", data_handler);
    // -> matches GET /api/data

    // ...
}
```

### Middleware Usage

```c
void my_middleware(csilk_ctx_t* c) {
    // Custom logic before next handler
    csilk_next(c);
}

// Built-in middleware handlers:
//   csilk_logger_handler   - Request logging
//   csilk_recovery_handler - Panic recovery (500 on panic)
//   csilk_auth_middleware  - Token authentication (with validator callback)
//   csilk_static           - Static file serving (with root directory)

// Middleware is applied to route groups:
csilk_group_t* group = csilk_group_new(router, "/api");
csilk_group_use(group, csilk_logger_handler);
csilk_group_use(group, csilk_recovery_handler);
```

### HTTPS & JWT Example

```c
#include "csilk/csilk.h"

void secure_handler(csilk_ctx_t* c) {
    csilk_json_t* payload = (csilk_json_t*)csilk_get(c, "jwt_payload");
    const char* user = csilk_json_string_value(csilk_json_get(payload, "sub"));
    char msg[64];
    snprintf(msg, sizeof(msg), "Hello secure user: %s", user ? user : "anonymous");
    csilk_string(c, 200, msg);
}

int main() {
    csilk_router_t* router = csilk_router_new();
    csilk_group_t* api = csilk_group_new(router, "/api");
    
    // Apply JWT middleware to /api group
    csilk_group_use(api, (csilk_handler_t)csilk_jwt_middleware, "secret_key");
    csilk_GET(api, "/profile", secure_handler);

    csilk_server_t* server = csilk_server_new(router);
    
    // Configure HTTPS
    csilk_server_config_t config = {0};
    config.enable_tls = 1;
    config.tls_cert_file = "cert.pem";
    config.tls_key_file = "key.pem";
    csilk_server_set_config(server, &config);

    csilk_server_run(server, 443);
    return 0;
}
```

## Project Structure

```
src/
   ├── base/           # T1 Base primitives (arena, header map, KV, URL/SSRF, JSON, crypto)
   ├── runtime/        # T1 Runtime (YAML config, router trie & SIMD, server RCU, plugin loader)
   ├── http/           # T1 HTTP (libuv lifecycle, H3 SPI, ctx, HTTP/1.1, HTTP/2, TLS, WebSocket)
   ├── app/            # T1 App (csilk_app_t builder, groups, core middleware)
   └── modules/        # Optional T2 domain modules (db, mq, observability, middleware, openapi)

contrib/               # Standalone Web/Protocol packages (grpc, permission, http3, db-drivers, wasm)
                       # Companion AI/Agent/Consensus packages live in https://github.com/csilk-dev/csilk-ai

include/csilk/         # Public Hierarchical Headers
  ├── core/            # Core API & Plugin SPIs
  ├── app/             # App API
  ├── drivers/         # Cipher & DB driver interfaces
  ├── middleware/      # T2 middleware umbrella header
  ├── observability/   # Metrics, OTLP tracing, Admin Dashboard
  ├── openapi/         # Reflection & OpenAPI generator
  └── csilk.h          # Umbrella entry point

scripts/               # Developer tools (csilkskel scaffold generator, benchmarks, gates)
tests/                 # Unit + integration tests
examples/              # Functional usage examples (Server, App, DB, WS/TLS/MQ, etc.)
```

## Testing

The project includes a comprehensive test suite. After building, run individual test executables:

```bash
./tests/test_context
./tests/test_router
./tests/test_server
# ... and others
```

### Features Legend

| Emoji | Meaning |
|-------|---------|
| 🚀 | Performance / Async I/O |
| 📬 | Internal Event Bus (MQ) |
| 📈 | Prometheus Metrics |
| 🌐 | Networking / Routing / HTTP/2 |
| 🔧 | Middleware / Tooling |
| 📦 | JSON / Data serialization |
| 🍪 | Cookie management |
| 🔌 | WebSocket support |
| 📡 | Server-Sent Events (SSE) |
| 📤 | File upload / Multipart |
| 🔍 | URL / Query parsing |
| ⚡ | Connection keep-alive |
| 🛡️ | Error handling / Security |
| 🔐 | Crypto / Cipher drivers |
| 📋 | Configuration (YAML) |
| 🏗 | Memory management (Arena) |
| 🗂️ | Reflection engine |
| 🤖 | AI Unified Interface |
| 🔐 | CSRF / CORS / Rate limiting |
| 📝 | Documentation (Doxygen) |
| 🧵 | Thread-safe logging |
| 🔍 | Timeouts / Limits |
| 🎯 | Per-route middleware |
| 🌲 | Segment-based Trie router |
| 📝 | Form URL-encoded parsing |
| 🍪 | Session management |
| 🔀 | HTTP redirect |
| 📄 | HTTP Range / 206 Partial Content |
| ✅ | Parameter validation |

## Python Bindings

`csilk` provides high-performance, developer-friendly Python bindings out of the box (using the standard library `ctypes` module).
All core features — including app routing, middlewares, session management, SSE event streams, and DB pooling — are supported in Python (AI workflow extensions live in [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai)).

### Quick Start

```python
from csilk import App, Context

app = App()

@app.get("/hello")
def hello(ctx: Context):
    ctx.string(200, "Hello World from Python!")

if __name__ == "__main__":
    app.run(8080)
```

Refer to the [Python Bindings Manual](docs/en/user-manual/python.md) and [python/README.md](python/README.md) for more details.

## Changelog

See [CHANGELOG.md](CHANGELOG.md) for the full history of changes.

## Contributing

We welcome contributions! Please see [CONTRIBUTING.md](CONTRIBUTING.md) for guidelines on how to contribute, report issues, and submit pull requests.

## License

This project is licensed under the MIT License - see the [LICENSE](LICENSE) file for details.

## Acknowledgments

- Inspired by [Gin](https://github.com/gin-gonic/gin) web framework
- Built upon excellent C libraries: libuv, llhttp, nghttp2, and yyjson