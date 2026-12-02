# csilk-workflow (`csilk_workflow`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: maintenance
Review-By: 2027-06-30
-->

Standalone AI Workflow DAG engine, YAML DSL loader, distributed Grid scheduler, Agent Skill sandbox, and ReAct loop extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base`, `csilk::mq` (`>= 1.5.0`)
- **contrib packages (must be installed first)**:
  - `csilk_ai` (`csilk_ai::ai`)
  - `csilk_vector` (`csilk_vector::vector`)
  - `csilk_raft` (`csilk_raft::raft`)
  - *(Optional)* `csilk_wasm` (`csilk_wasm::wasm`) for WAMR plugin node execution tests (`CSILK_CAP_WASM_RUNTIME_OPS` capability lookup at runtime)
- **System**: `libyaml` (`>= 0.2.0`), `Threads::Threads`, `libm`

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_workflow REQUIRED)
target_link_libraries(my_app PRIVATE csilk_workflow::workflow)
```
