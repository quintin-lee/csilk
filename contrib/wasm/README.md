# csilk-wasm (`csilk_wasm`) [Experimental]

<!-- csilk-contrib-meta
Owner: quintin
Tier: experimental
Review-By: 2027-06-30
-->

Standalone WebAssembly plugin & WASI sandbox runtime backed by Bytecode Alliance **WAMR (`WAMR-2.4.4`)**, extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` (`>= 2.0.0`)
- **Runtime**: `wasm-micro-runtime` (`WAMR-2.4.4`, fetched via `FetchContent` or supplied via `-DFETCHCONTENT_SOURCE_DIR_WAMR=...`)
- **System**: `Threads::Threads`
- **Optional (test-only)**: `csilk_workflow` (`>= 2.1.0`) from [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) (enables workflow node integration in `test_app_wasm`)

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_wasm REQUIRED)
target_link_libraries(my_app PRIVATE csilk_wasm::wasm)
```
