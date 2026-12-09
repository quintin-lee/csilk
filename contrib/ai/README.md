# csilk-ai (`csilk_ai`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: maintenance
Review-By: 2027-06-30
-->

Standalone LLM client drivers (OpenAI Chat, OpenAI Responses, Anthropic, Ollama, Gemini, DashScope) backed by [`cmodel`](https://github.com/quintin-lee/cmod.git), AI conversation context manager, AI trace structures, and JSON-Schema tool registry extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::http`, `csilk::runtime`, `csilk::base` (`>= 2.0.0`)
- **cmodel**: `cmodel::cmodel_static` (`quintin-lee/cmod.git`, fetched automatically via CMake `FetchContent` if not already installed on `CMAKE_PREFIX_PATH`)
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
