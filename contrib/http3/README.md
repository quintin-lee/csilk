# csilk-h3 (`csilk_http3`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: active
Review-By: 2027-06-30
-->

Experimental HTTP/3 (RFC 9114) and QUIC transport package extracted from `csilk`. Builds against system `ngtcp2` / `ngtcp2_crypto_ossl` / `nghttp3` when available, or compiles cleanly in fail-closed (`ENOTSUP`) mode when absent. Integrates with `csilk` via the public `CSILK_CAP_H3_TRANSPORT_SPI` (`<csilk/core/h3_spi.h>`).

## Dependencies

- **csilk**: `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` (`>= 1.5.0`)
- **OpenSSL**: `>= 1.1.1` (TLS 1.3 QUIC requires OpenSSL `>= 3.5` + `ngtcp2` + `nghttp3`)

## Build & Test

```bash
cmake -B build -S . -DCMAKE_PREFIX_PATH=/path/to/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /path/to/csilk-prefix
```

## Downstream Usage

```cmake
find_package(csilk_http3 REQUIRED)
target_link_libraries(my_app PRIVATE csilk_http3::h3)
```
