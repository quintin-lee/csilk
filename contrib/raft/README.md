# csilk-raft (`csilk_raft`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: maintenance
Review-By: 2027-06-30
-->

Standalone Raft consensus engine (leader election, log replication, WAL + io_uring, snapshots, and membership reconfiguration) extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::runtime`, `csilk::base` (`>= 2.0.0`)
- **System**: `Threads::Threads`, `libm`

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_raft REQUIRED)
target_link_libraries(my_app PRIVATE csilk_raft::raft)
```
