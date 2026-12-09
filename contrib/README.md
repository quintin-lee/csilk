# csilk Contrib Extensions (`contrib/`)

Standalone extension packages extracted from the `csilk` core repository ahead of SOVERSION 4 (`v2.0`). Each subdirectory is a self-contained CMake project that consumes an installed `csilk` prefix (`find_package(csilk)`) plus any upstream `contrib/` packages.

## Dependency Graph

```mermaid
flowchart BT
    csilk["csilk (Core + mq + http + app)"]
    vector["contrib/vector"]
    raft["contrib/raft"]
    grpc["contrib/grpc"]
    permission["contrib/permission"]
    http3["contrib/http3"]
    dbdrv["contrib/db-drivers"]
    ai["contrib/ai"]
    wasm["contrib/wasm (experimental)"]
    workflow["contrib/workflow"]
    mcp["contrib/mcp"]

    vector --> csilk
    raft --> csilk
    grpc --> csilk
    permission --> csilk
    http3 --> csilk
    dbdrv --> csilk
    ai --> csilk
    wasm --> csilk
    workflow --> csilk
    workflow --> ai
    workflow --> vector
    workflow --> raft
    mcp --> csilk
    mcp --> ai
    mcp --> workflow
```

## Lifecycle & Maintenance Tiers (In-Repo)

All extracted packages stay in-repo under `contrib/` and are governed by four explicit maintenance tiers:

| Tier | Packages | Policy |
|---|---|---|
| **Web & Protocol Extensions (Active)** | `http3`, `grpc`, `permission`, `db-drivers` | Core-adjacent HTTP/gateway/DB extensions; actively evolved alongside Web Core & `csilk_db` SPIs. |
| **AI, Agent & Consensus Ecosystem (Maintenance)** | `ai`, `workflow`, `mcp`, `vector`, `raft` | Feature-complete in-repo extensions; bugfix and SPI-compatibility maintenance only. |
| **Experimental** | `wasm` | Requires WAMR (`WAMR-2.4.4`); opt-in build (`--with-wasm`). |
| **Removed** | — | `python` (legacy ctypes wrappers for the AI/agent packages) and `csv` have both been removed from the repository; use the top-level `python/` bindings instead. |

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

| Package | CMake Target | Dependencies on `csilk` | Upstream `contrib/` Deps | External Libraries | Stability |
|---|---|---|---|---|---|
| [`vector/`](vector/README.md) | `csilk_vector::vector` | `csilk::runtime`, `csilk::base` | None | `CURL::libcurl`, `libm` | Contrib |
| [`raft/`](raft/README.md) | `csilk_raft::raft` | `csilk::runtime`, `csilk::base` | None | `Threads`, `libm` | Contrib |
| [`grpc/`](grpc/README.md) | `csilk_grpc::grpc` | `csilk::http`, `csilk::runtime`, `csilk::base` | None | None | Contrib |
| [`permission/`](permission/README.md) | `csilk_permission::permission` | `csilk::http`, `csilk::runtime`, `csilk::base` | None | None | Contrib |
| [`http3/`](http3/README.md) | `csilk_http3::http3` | `csilk::http`, `csilk::runtime`, `csilk::base` (`h3_spi.h`) | None | `ngtcp2`, `nghttp3`, `OpenSSL` | Contrib |
| [`db-drivers/`](db-drivers/README.md) | `csilk_db_drivers::db_drivers` | `csilk::db` | None | Optional `libmysqlclient`, `hiredis`, `libmongoc-1.0` | Active |
| [`ai/`](ai/README.md) | `csilk_ai::ai` | `csilk::http`, `csilk::runtime`, `csilk::base` | None | `cmodel` (`quintin-lee/cmod.git`), `CURL::libcurl`, `libm`, `libdl` | Contrib |
| [`wasm/`](wasm/README.md) | `csilk_wasm::wasm` | `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` | Optional: `csilk_workflow` (tests only) | WAMR (`WAMR-2.4.4`), `Threads` | Experimental |
| [`workflow/`](workflow/README.md) | `csilk_workflow::workflow` | `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base`, `csilk::mq` | `csilk_ai`, `csilk_vector`, `csilk_raft` | `libyaml`, `Threads`, `libm` | Contrib |
| [`mcp/`](mcp/README.md) | `csilk_mcp::mcp` | `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` | `csilk_ai`, `csilk_workflow` | `CURL::libcurl`, `Threads` | Contrib |

Removed packages (no longer present in this repository): `python` (legacy ctypes
wrappers for the AI/agent packages — use the top-level [`python/`](../python/)
bindings instead) and `csv`.

## Build Order

First build and install `csilk` (with `-DCSILK_ENABLE_MQ=ON` or `-DCSILK_BUILD_STABLE=ON` if building `contrib/workflow`):

```bash
cmake -B build_csilk -S . -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_TESTS=OFF
cmake --build build_csilk -j
cmake --install build_csilk --prefix /tmp/csilk-prefix
```

Then build any individual package in topological order:

1. Leaf packages (depend only on `csilk`): `vector`, `raft`, `grpc`, `permission`, `http3`, `db-drivers`, `ai`, `wasm`
2. Composite tier 1 (depends on `csilk` + `ai` + `vector` + `raft`): `workflow`
3. Composite tier 2 (depends on `csilk` + `ai` + `workflow`): `mcp`

Or build, test, and install all contrib packages automatically:

```bash
./contrib/build_all.sh /tmp/csilk-prefix
# Build only active Web & Protocol extensions (grpc, permission, http3):
./contrib/build_all.sh --web-only /tmp/csilk-prefix
# Include experimental WAMR package:
./contrib/build_all.sh --with-wasm /tmp/csilk-prefix
```

## Downstream Project Consumption

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_service LANGUAGES C)

find_package(csilk 2.0.0 REQUIRED)
find_package(csilk_ai 2.0.0 REQUIRED)
find_package(csilk_workflow 2.0.0 REQUIRED)

add_executable(my_service main.c)
target_link_libraries(my_service PRIVATE csilk::app csilk_ai::ai csilk_workflow::workflow)
```
