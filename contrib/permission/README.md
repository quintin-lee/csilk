# csilk-permission (`csilk_permission`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: active
Review-By: 2027-06-30
-->

Standalone pluggable RBAC permission facade, route-metadata auto-middleware, and built-in `simple` rule driver extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` (`>= 2.0.0`)

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_permission REQUIRED)
target_link_libraries(my_app PRIVATE csilk_permission::permission)
```
