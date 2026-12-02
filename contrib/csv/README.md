# csilk-csv (`csilk_csv`)

Standalone RFC 4180 CSV parser and serializer extracted from `csilk`.

## Dependencies

- **csilk**: `csilk::base` (`>= 1.5.0`)

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_csv REQUIRED)
target_link_libraries(my_app PRIVATE csilk_csv::csv)
```
