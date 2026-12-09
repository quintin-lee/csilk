# csilk Cheatsheet — Hard Rules & Common Pitfalls

**Version:** 2.0.2  
**Audience:** Application developers and contributors

This is a quick-reference for the hard prohibitions and idiomatic patterns
in csilk. Violating the rules below can cause data races, memory corruption,
or CI failures.

---

## 1. Memory & Arena

| Rule | Correct | Wrong |
|------|---------|-------|
| Zero-initialized memory | `csilk_arena_calloc(c->arena, n, sz)` | `csilk_arena_alloc(...)` then `memset` |
| Per-request heap | Allocate from `c->arena`, reset per request | `malloc`/`free` per request |
| String lifetime | `csilk_str_view_t` borrows; do not free | Freeing a view pointer |
| Arena ownership | One arena per request, not shared | Sharing one arena across threads |

---

## 2. Threading & I/O Backend

| Rule | Correct | Wrong |
|------|---------|-------|
| Thread primitives | `csilk_thread_*`, `csilk_barrier_*` | Raw `pthread_*` / `<pthread.h>` |
| I/O calls | `csilk_io_*` backend abstraction | Raw `uv_*` in cross-backend code |
| Client destroy | Owner worker only; enqueue via `csilk_dispatch()` | `client_destroy()` from another worker |
| Client recycling precondition | `client->generation == gen && client->state == CSILK_CONN_CLOSING` | Recycling without checking state |

---

## 3. Middleware & Handler Chain

| Rule | Correct | Wrong |
|------|---------|-------|
| Response ownership | A middleware that sends a response must NOT call `csilk_next()` | Calling `csilk_next()` after `csilk_abort()` or sending |
| Chain abort | `csilk_abort(c)` short-circuits; check `csilk_is_aborted(c)` after `csilk_next()` | Ignoring aborted state |
| Handler registration order | Middleware runs in registration order | Assuming reverse order |
| Blocking in handler | Offload via `csilk_async_op_begin()` / `csilk_dispatch()` | Doing synchronous DB/HTTP in a handler |

---

## 4. Return Values & Error Handling

| Rule | Correct | Wrong |
|------|---------|-------|
| Function return | `int`: `0` success, negative errno-style failure | Ignoring return value |
| Panic recovery | `csilk_panic(c)` unwinds LIFO defers | Letting panic propagate |
| Short-circuit | `csilk_abort(c, status, body)` | Returning from handler without sending |

---

## 5. Includes & Source Layout

| Rule | Correct | Wrong |
|------|---------|-------|
| Include location | All `#include` at top of file | Includes scattered mid-file |
| File-scope static | Top block before first function definition | Static declarations after functions |
| MQ internal header | Explicit include only where needed | Via `src/internal/internal.h` transitively |
| Internal symbol prefix | `_csilk_*` for internal helpers | `csilk_*` for internal-only symbols |

---

## 6. Testing

| Rule | Correct | Wrong |
|------|---------|-------|
| bcrypt/hash equality | Guard with `#ifdef TEST_OOM` | Direct assert without guard |
| Test runner | `ctest` (never `make test`) | Direct executable invocation |
| Memory-capped run | `scripts/run_tests.sh --mem 8G` | Uncapped ctest on host |
| Stress test timeout | 60s per stress test | Global timeout overriding per-test props |

---

## 7. Commits & ABI

| Rule | Correct | Wrong |
|------|---------|-------|
| Commit message | `type(scope): 🎯 subject` (lowercase imperative) | `Fixed bug` |
| New public symbol | Regenerate `cmake/abi_baseline_symbols.txt` | Adding `csilk_*` without baseline update |
| Exported symbols | Only `csilk_*` in `cmake/libcsilk.map` | Exporting internal symbols |
| Module manifest change | Run `check_module_manifest.sh` + `check_tier_gates.sh` | Editing `modules.manifest` without validation |

---

## 8. Quick Copy-Paste: Minimal Server

```c
#include <stdio.h>
#include "csilk/csilk.h"

static void
hello(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "Hello, csilk!");
}

int
main(void)
{
    csilk_router_t* r = csilk_router_new();
    if (!r) return 1;

    if (csilk_router_add(r, "GET", "/hello",
                         (csilk_handler_t[]){ hello, NULL }, 1) < 0) {
        csilk_router_free(r);
        return 1;
    }

    csilk_server_t* s = csilk_server_new(r);
    if (!s) {
        csilk_router_free(r);
        return 1;
    }

    int rc = csilk_server_run(s, 8080);
    csilk_server_free(s);
    return rc;
}
```
