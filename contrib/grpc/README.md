# csilk-grpc (`csilk_grpc`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: active
Review-By: 2027-06-30
-->

Standalone gRPC wire framing codec, metadata/trailer parser, streaming reader, and HTTP/JSON transcoding gateway middleware extracted from `csilk`.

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
find_package(csilk_grpc REQUIRED)
target_link_libraries(my_app PRIVATE csilk_grpc::grpc)
```
