# csilk Contrib Extensions (`contrib/`)

Standalone Web & Protocol extension packages extracted from the `csilk` core repository ahead of SOVERSION 4 (`v2.0`). Each subdirectory is a self-contained CMake project that consumes an installed `csilk` prefix (`find_package(csilk)`).

> [!NOTE]
> The AI, Vector, Raft, Workflow, and MCP ecosystem packages (`ai`, `vector`, `raft`, `workflow`, `mcp`) have been extracted into the standalone companion repository [**csilk-dev/csilk-ai**](https://github.com/csilk-dev/csilk-ai) (`v2.1.0+`, compatible with `csilk >= 2.0.0` / SOVERSION 5).

## Dependency Graph

```mermaid
flowchart BT
    csilk["csilk (Core + http + app + db)"]
    grpc["contrib/grpc"]
    permission["contrib/permission"]
    http3["contrib/http3"]
    dbdrv["contrib/db-drivers"]
    wasm["contrib/wasm (experimental)"]

    grpc --> csilk
    permission --> csilk
    http3 --> csilk
    dbdrv --> csilk
    wasm --> csilk
```

## Lifecycle & Maintenance Tiers (In-Repo)

In-repo packages under `contrib/` are governed by these maintenance tiers:

| Tier | Packages | Policy |
|---|---|---|
| **Web & Protocol Extensions (Active)** | `http3`, `grpc`, `permission`, `db-drivers` | Core-adjacent HTTP/gateway/DB extensions; actively evolved alongside Web Core & `csilk_db` SPIs. |
| **Experimental** | `wasm` | Requires WAMR (`WAMR-2.4.4`); opt-in build (`--with-wasm`). |
| **Extracted (`csilk-dev/csilk-ai`)** | `ai`, `workflow`, `mcp`, `vector`, `raft` | Moved to [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) (`v2.1.0+`: Linux/macOS/Windows support, modular `csilk_workflow::{core,agent,grid}` sub-targets, HNSW tuning) with full git history. |
| **Removed** | — | `python` (legacy ctypes wrappers for the AI/agent packages) and `csv` have both been removed from the repository; use the top-level [`python/`](../python/) bindings instead. |

## Package Metadata (enforced)

Every package README carries a machine-readable block that `scripts/check_tier_gates.sh` validates:

```
<!-- csilk-contrib-meta
Owner: <maintainer>
Tier: active | maintenance | experimental | deprecated
Review-By: YYYY-MM-DD
-->
```

The gate fails when the block is missing, the tier is unknown, or `Review-By` is in the past. At each review the owner either renews the date, changes the tier, or proposes removal (deprecated packages are removed at the next SOVERSION bump).

## Packages & Dependencies

| Package | CMake Target | Dependencies on `csilk` | External Libraries | Stability |
|---|---|---|---|---|
| [`grpc/`](grpc/README.md) | `csilk_grpc::grpc` | `csilk::http`, `csilk::runtime`, `csilk::base` | None | Active |
| [`permission/`](permission/README.md) | `csilk_permission::permission` | `csilk::http`, `csilk::runtime`, `csilk::base` | None | Active |
| [`http3/`](http3/README.md) | `csilk_http3::http3` | `csilk::http`, `csilk::runtime`, `csilk::base` (`h3_spi.h`) | `ngtcp2`, `nghttp3`, `OpenSSL` | Active |
| [`db-drivers/`](db-drivers/README.md) | `csilk_db_drivers::db_drivers` | `csilk::db` | Optional `libmysqlclient`, `hiredis`, `libmongoc-1.0` | Active |
| [`wasm/`](wasm/README.md) | `csilk_wasm::wasm` | `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` | WAMR (`WAMR-2.4.4`), `Threads` | Experimental |

Extracted packages (now in [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai), `v2.1.0+`): `ai`, `vector`, `raft`, `workflow`, `mcp`.

Removed packages (no longer present in this repository): `python` (use the top-level [`python/`](../python/) bindings instead) and `csv`.

## Build Order

First build and install `csilk` (Core-Only is sufficient for `grpc`, `permission`, `http3`, and `wasm`; enable `-DCSILK_ENABLE_DB=ON` or `-DCSILK_BUILD_STABLE=ON` if building `contrib/db-drivers`):

```bash
cmake -B build_csilk -S . -DCSILK_BUILD_STABLE=OFF -DCSILK_BUILD_TESTS=OFF
cmake --build build_csilk -j
cmake --install build_csilk --prefix /tmp/csilk-prefix
```

Then build any individual package: `grpc`, `permission`, `http3`, `db-drivers`, or `wasm`.

Or build, test, and install all active Web & Protocol contrib packages automatically:

```bash
./contrib/build_all.sh /tmp/csilk-prefix
# Include experimental WAMR package:
./contrib/build_all.sh --with-wasm /tmp/csilk-prefix
```

## Downstream Project Consumption

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_service LANGUAGES C)

find_package(csilk 2.0.0 REQUIRED)
find_package(csilk_grpc 2.0.0 REQUIRED)
find_package(csilk_permission 2.0.0 REQUIRED)

add_executable(my_service main.c)
target_link_libraries(my_service PRIVATE csilk::app csilk_grpc::grpc csilk_permission::permission)
```
