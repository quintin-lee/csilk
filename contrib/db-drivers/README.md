# csilk-db-drivers (`csilk_db_drivers`)

<!-- csilk-contrib-meta
Owner: quintin
Tier: active
Review-By: 2027-06-30
-->

Extra database drivers (MySQL, Redis + `csilk_storage_driver_t`, and MongoDB) extracted from the in-repo `csilk_db` module so `csilk_db` keeps only SQLite3 and PostgreSQL built-in. Each backend is compiled when its system client library (`libmysqlclient`, `hiredis`, `libmongoc-1.0`) is found at configure time.

## Build & Install

```bash
cmake -B build -S contrib/db-drivers -DCMAKE_PREFIX_PATH=/tmp/csilk-prefix
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix /tmp/csilk-prefix
```

## Usage

```c
#include "csilk/csilk.h"
#include "csilk/drivers/db_extra.h"

int main(void) {
    csilk_db_init();
    csilk_db_drivers_init(); /* also auto-registered via constructor */
    /* csilk_db_pool_new("mysql", ...); */
}
```
