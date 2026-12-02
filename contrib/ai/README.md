# csilk-ai (`csilk_ai`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: maintenance
Review-By: 2027-06-30
-->

Standalone LLM client drivers (OpenAI, Anthropic, Ollama), AI conversation context manager, AI trace structures, and JSON-Schema tool registry extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::http`, `csilk::runtime`, `csilk::base` (`>= 1.5.0`)
- **System**: `libcurl` (`CURL::libcurl`), `libm`, `libdl`

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_ai REQUIRED)
target_link_libraries(my_app PRIVATE csilk_ai::ai)
```
