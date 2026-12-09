# Your First csilk Application

**Version:** 2.0.2  
**Language:** C (C23)  
**Estimated time:** 5 minutes

This guide walks you through building, running, and extending a minimal csilk
server. It is the recommended starting point if you are new to csilk.

---

## 1. Prerequisites

| Dependency | Minimum | Notes |
|------------|---------|-------|
| CMake | 3.11+ | |
| C compiler | GCC 13+ or Clang 19+ | Must support C23 |
| Git | any | For cloning |
| OpenSSL | 1.1.1+ | Required for TLS, JWT, cipher drivers |
| zlib | any | Required for gzip compression middleware |
| libyaml-dev | any | Required for YAML configuration parsing |

libuv, llhttp, yyjson, and nghttp2 are fetched automatically via CMake
`FetchContent` — you do not need to install them manually.

---

## 2. Clone and Build csilk

```bash
git clone https://github.com/username/csilk.git
cd csilk

# Configure a Release build with shared libraries
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON

# Build csilk and all bundled examples
cmake --build build -j$(nproc)
```

> **Tip:** Use `-DCMAKE_BUILD_TYPE=Debug` if you plan to step through the
> framework code with a debugger.

---

## 3. Run the Hello World Example

csilk ships with a minimal example under `examples/basic/example_hello.c`:

```bash
./build/examples/basic/example_hello
```

Output:

```
csilk server listening on http://localhost:8080/hello
```

In another terminal:

```bash
curl http://localhost:8080/hello
# Hello, csilk!
```

Press `Ctrl+C` to stop the server.

---

## 4. Anatomy of the Example

Here is the complete program (`examples/basic/example_hello.c`):

```c
#include <stdio.h>
#include "csilk/csilk.h"

static void
hello_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "Hello, csilk!");
}

int
main(void)
{
    csilk_router_t* router = csilk_router_new();
    if (!router) return 1;

    if (csilk_router_add(router, "GET", "/hello",
                         (csilk_handler_t[]){ hello_handler, NULL }, 1) < 0) {
        csilk_router_free(router);
        return 1;
    }

    csilk_server_t* server = csilk_server_new(router);
    if (!server) {
        csilk_router_free(router);
        return 1;
    }

    int rc = csilk_server_run(server, 8080);
    csilk_server_free(server);
    return rc;
}
```

**What happens, step by step:**

1. `csilk_router_new()` — allocates an empty segment-trie router.
2. `csilk_router_add()` — registers `GET /hello` → `hello_handler`. The
   handler array is `NULL`-terminated. Returns `0` on success, negative on
   failure; callers **must** check the return value.
3. `csilk_server_new(router)` — creates a server that takes ownership of the
   router. `csilk_server_free()` will also free the router.
4. `csilk_server_run(server, 8080)` — blocks on the libuv/io_uring event loop,
   accepting connections on port 8080.
5. `csilk_server_free()` — releases the server and its owned router.

---

## 5. Adding Middleware

csilk uses an **onion middleware model**: handlers wrap each other, and
`csilk_next()` passes control downstream. Code before `csilk_next()` runs on
the way in; code after runs on the way out.

Example — a request logger:

```c
#include "csilk/csilk.h"
#include "csilk/core/middleware.h"

static void
logger_mw(csilk_ctx_t* c, void* user_data)
{
    (void)user_data;
    CSILK_LOG_I("incoming %s %s",
                csilk_ctx_get_method(c), csilk_ctx_get_path(c));

    csilk_next(c);  /* run downstream handlers */

    CSILK_LOG_I("completed %s %s",
                csilk_ctx_get_method(c), csilk_ctx_get_path(c));
}

int
main(void)
{
    csilk_app_t* app = csilk_app_new(nullptr);
    csilk_app_use_mw(app, logger_mw, nullptr);

    static void
    hi(csilk_ctx_t* c)
    {
        csilk_string(c, CSILK_STATUS_OK, "hi");
    }
    csilk_app_get(app, "/hi", hi);

    csilk_app_run(app, 8080);
    csilk_app_free(app);
    return 0;
}
```

See `examples/middleware/example_custom_mw.c` for a complete, buildable
middleware demo including `csilk_is_aborted()` handling.

---

## 6. Using csilk in Your Own Project

If csilk is installed system-wide, your `CMakeLists.txt` can look like this:

```cmake
cmake_minimum_required(VERSION 3.11)
project(my_service C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(csilk REQUIRED)

add_executable(my_service main.c)
target_link_libraries(my_service PRIVATE csilk::http csilk::tls)
```

A copy-paste-ready template is at `examples/external-project/`.

Available link targets:

| Target | Provides |
|--------|----------|
| `csilk::base` | Arena, logger, crypto, JSON, header map |
| `csilk::runtime` | Config, router, server driver, plugin loader |
| `csilk::http` | HTTP/1.x, HTTP/2, context, response, TLS, WebSocket |
| `csilk::app` | High-level `csilk_app_t` API, route groups |
| `csilk::db` | Database pools, migrations (T2, optional) |
| `csilk::mq` | Message queue, PubSub, WAL (T2, optional) |
| `csilk::observability` | Metrics, tracing, admin dashboard (T2, optional) |
| `csilk::middleware` | Sessions, rate limit, WAF, CSRF, JWT, circuit breaker (T2, optional) |
| `csilk::openapi` | OpenAPI 3.0 generator, Swagger UI (T2, optional) |

---

## 7. Common Pitfalls

| Pitfall | Correct Practice |
|---------|------------------|
| Forgetting to check `csilk_router_add` return value | Always check for `< 0` |
| Calling `client_destroy()` from a non-owner worker | Use `csilk_dispatch()` to enqueue on the owner loop |
| Using `csilk_arena_alloc()` for zero-initialized memory | Use `csilk_arena_calloc()` instead |
| Calling raw `pthread_*` or `uv_*` in cross-backend code | Use `csilk_thread_*` / `csilk_io_*` abstractions |
| Calling `csilk_next()` after sending a response | A middleware that sends a response must not call `csilk_next()` |

For the full list of hard prohibitions, see
`docs/en/cheatsheet.md`.

---

## 8. Next Steps

| Goal | Where to look |
|------|---------------|
| Full REST API with JSON, validation, pagination | `examples/basic/example_rest_api.c` |
| High-level `csilk_app_t` with reflection & Swagger | `examples/basic/example_app.c` |
| WebSocket echo / chat room | `examples/websocket/example_websocket.c` |
| SQLite database integration | `examples/database/example_db.c` |
| Custom middleware | `examples/middleware/example_custom_mw.c` |
| Writing unit tests | `tests/core/` + `docs/en/contributing/test-guide.md` |
| Architecture deep dive | `docs/en/architecture.md` |
| Governance, ABI, tier gates | `docs/en/gates.md` |

---

## 9. Need Help?

- File an issue on GitHub with a minimal reproducer.
- Check `docs/en/troubleshooting.md` for common build and runtime problems.
- Review `CONTRIBUTING.md` before submitting pull requests.
