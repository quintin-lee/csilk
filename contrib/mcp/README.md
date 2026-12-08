# csilk-mcp (`csilk_mcp`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: maintenance
Review-By: 2027-06-30
-->

Standalone Model Context Protocol (MCP) JSON-RPC 2.0 server, client, SSE/WebSocket bridge, and stdio subprocess pool extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` (`>= 2.0.0`)
- **contrib packages (must be installed first)**:
  - `csilk_ai` (`csilk_ai::ai`)
  - `csilk_workflow` (`csilk_workflow::workflow`)
- **System**: `libcurl` (`CURL::libcurl`), `Threads::Threads`

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_mcp REQUIRED)
target_link_libraries(my_app PRIVATE csilk_mcp::mcp)
```
