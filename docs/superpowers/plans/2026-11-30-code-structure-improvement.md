# Code Structure Improvement Implementation Plan

> **For agentic workers:** REQUIRED: Use superpowers:subagent-driven-development (if subagents available) or superpowers:executing-plans to implement this plan. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Reduce the five structural hot spots identified in the code review (oversized public I/O header, monolithic DB translation unit, HTTP/3 conditional-compilation sprawl, flat Workflow directory, and un-enforced size budgets) without changing any public `csilk_*` symbol or runtime behavior.

**Architecture:** Each workstream is an internal-only refactor: public headers keep their existing declarations and inline helpers, source files are split by responsibility, and the new manifest metadata gates become the acceptance criteria. `cmake/modules.manifest` remains the single source of truth; `cmake/sources.cmake` lists every moved source explicitly. All three build variants (Core-Only / Stable / Experimental) must stay green.

**Tech Stack:** C23 (GCC 13+ / Clang 19+), CMake 3.24+, ctest, clang-format, `check_tier_gates.sh`, `check_abi_compatibility.sh`, `check_docs_paths.py`.

**Ordering rationale:** Task 5 (the gate) is delivered last as specified, but Task 1 Step 1 creates a temporary standalone budget checker so every refactor has a red→green test from the start.

---

## File Structure

| Path | Responsibility |
|---|---|
| `include/csilk/core/sys_io.h` | Public I/O contract (opaque handles, enums, prototypes) — shrinks from 1590 lines |
| `include/csilk/core/sys_io_types.h` | **New** — shared data structures and enums used by both backends |
| `src/core/internal/sys_io_impl.h` | **New** — backend-specific includes, macros, and inline helpers (src-only) |
| `src/modules/db/db.c` | DB driver registry + stats + shared static declarations (shrinks from 2549 lines) |
| `src/modules/db/db_internal.h` | Extended with `extern` declarations for the shared statics |
| `src/modules/db/db_pool.c` | **New** — pool lifecycle and async acquire/put |
| `src/modules/db/db_query.c` | **New** — sync/async query and exec, JSON columns |
| `src/modules/db/db_stmt.c` | **New** — prepared statement bind/execute/close |
| `src/modules/http3/h3_compat.h` | **New** — OpenSSL/QUIC version guards and fail-closed macros |
| `src/modules/http3/http3.c`, `h3_session.c` | Include `h3_compat.h`; version guards removed |
| `src/modules/workflow/agent/` | **New dir** — `skill.c`, `wf_ai_*.c`, `wf_tools.c`, `wf_ai_internal.h` |
| `src/modules/workflow/dag/` | **New dir** — `wf_graph.c`, `wf_node.c`, `wf_grid.c`, `wf_run.c`, `wf_resume.c`, `workflow_dsl.c`, `workflow_loader.c`, `workflow_manager.c` |
| `src/modules/workflow/policy/` | **New dir** — `wf_cluster_sm.c`, `wf_distributed.c`, `wf_monitor.c`, `wf_trace.c`, `workflow_wal.c`, `workflow_debug.c` |
| `cmake/sources.cmake` | `CSILK_DB_SOURCES`, `CSILK_HTTP3_SOURCES`, `CSILK_WORKFLOW_SOURCES` updated for every move |
| `scripts/check_file_budget.sh` | **New** — temporary structural budget checker (Task 1–4) |
| `scripts/check_tier_gates.sh` | Absorbs the budget checks in Task 5 |
| `docs/legacy_paths.map` | Mappings for moved workflow sources |
| `.github/workflows/ci.yml` | lint job wires the new gate |

---

## Chunk 1: Task 1 — Slim `sys_io.h` into three layers (REVISED: conservative split)

**Revision rationale (2026-11-30):** The original plan moved backend-specific structs
to `src/core/internal/sys_io_impl.h`, but `include/csilk/core/ctx/async.h:47` embeds
`csilk_io_timer_t` **by value**, so complete type definitions must remain visible to
public consumers. Revised approach: keep every public type and inline helper in public
headers, but split the monolith textually into three **public** headers, with
`sys_io.h` as the umbrella that includes the other two. This is a pure file move —
zero API/ABI change.

### Task 1: Split the public I/O header (conservative)

**Files:**
- Modify: `include/csilk/core/sys_io.h:1-1590` (becomes umbrella)
- Create: `include/csilk/core/sys_io_types.h` (backend-neutral types + enums)
- Create: `include/csilk/core/sys_io_backend.h` (backend-specific inline helpers + macros)
- Create: `scripts/check_file_budget.sh`
- Test: `tests/core/test_sys_io_contract.c` (compile-only)

- [ ] **Step 1: Classify the header's contents (write the red test)**

Run:
```bash
cd /data/home/quintin/workspace/source/c/csilk
grep -nE '^#if|^#else|^#endif|^static inline|^typedef struct|^typedef enum|^struct csilk_io' include/csilk/core/sys_io.h > /tmp/sys_io_map.txt
head -20 /tmp/sys_io_map.txt
```
Expected: the map shows the main backend branch at lines 14–1191 (`#ifdef CSILK_USE_URING` … `#else` libuv … `#endif`) and five alternating backend helper blocks at 1193–1590.

Create `scripts/check_file_budget.sh` with this content:
```bash
#!/usr/bin/env bash
# check_file_budget.sh — temporary structural budgets (folded into tier gates in Task 5).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/.."
cd "$ROOT"
fail=0
check_lines() {
    local path="$1" limit="$2" actual
    actual=$(wc -l < "$path")
    if (( actual > limit )); then
        echo "❌ $path has $actual lines (budget $limit)" >&2
        fail=1
    else
        echo "✔ $path: $actual lines (budget $limit)"
    fi
}
check_inline() {
    local path="$1" limit="$2" actual
    actual=$(grep -c 'static inline' "$path")
    if (( actual > limit )); then
        echo "❌ $path has $actual static inline definitions (budget $limit)" >&2
        fail=1
    else
        echo "✔ $path: $actual static inline definitions (budget $limit)"
    fi
}
check_lines  include/csilk/core/sys_io.h 320
check_inline include/csilk/core/sys_io.h 12
check_lines  src/modules/db/db.c 900
exit "$fail"
```
Run `chmod +x scripts/check_file_budget.sh && bash scripts/check_file_budget.sh`.
Expected: FAIL — `sys_io.h has 1590 lines (budget 320)` and `db.c has 2549 lines (budget 900)`.

- [ ] **Step 2: Create the shared public types header**

Create `include/csilk/core/sys_io_types.h` by moving the *backend-neutral* declarations from `sys_io.h` (use `/tmp/sys_io_map.txt` to locate them): `csilk_io_buf_t`, `csilk_io_op_type_t`, `csilk_io_op_state_t`, `csilk_io_handle_flags`, `csilk_io_op_t`, and the flags enums. The file starts with:
```c
#pragma once
/**
 * @file sys_io_types.h
 * @brief Backend-neutral I/O data types shared by libuv and io_uring paths.
 * @copyright MIT License
 */
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/** @brief A single I/O buffer (base pointer + length). */
typedef struct {
    char*  base;
    size_t len;
} csilk_io_buf_t;

/* ... move the remaining shared enums/structs verbatim from sys_io.h ... */
```
Do **not** change any field name or type — ABI parity is verified in Step 6.

- [ ] **Step 3: Create the backend-specific internal header**

Create `src/core/internal/sys_io_impl.h`:
```c
#pragma once
/**
 * @file sys_io_impl.h
 * @brief Backend-specific I/O structs, macros, and inline helpers (src-only).
 *        Public consumers must include csilk/core/sys_io.h instead.
 * @copyright MIT License
 */
#include "csilk/core/sys_io.h"

#ifdef CSILK_USE_URING
#include <liburing.h>
/* ... move the CSILK_USE_URING-only struct definitions and macros here ... */
#else
#include <uv.h>
/* ... move the libuv-only typedef aliases here ... */
#endif

/* ... move the five alternating helper blocks from sys_io.h:1193-1590 here ... */
```
Move the OS includes (`<liburing.h>`, `<uv.h>`, `<sys/sendfile.h>`) and the `CSILK_IO_HANDLE_FIELDS` macro out of the public header.

- [ ] **Step 4: Slim `sys_io.h` to the public contract**

Edit `include/csilk/core/sys_io.h`:
- Add `#include "csilk/core/sys_io_types.h"` at the top of the include block.
- Delete the type/macro definitions moved in Steps 2–3.
- Keep every public function prototype, every `typedef` of an opaque handle, and the inline helpers that external consumers call (verify with the grep in Step 5).
- Keep the file self-contained: a TU including only `csilk/core/sys_io.h` must still compile.

- [ ] **Step 5: Verify the public surface is intact**

Run:
```bash
grep -rhoE '#include "csilk/core/sys_io.h"' include/csilk --include='*.h' | wc -l
grep -rln 'sys_io.h' src include --include='*.c' --include='*.h' | wc -l
```
Expected: the first command prints a non-zero count; the second prints `24` (the consumers listed in the analysis). Then:
```bash
cmake --build build --target format
cmake --build build -j4 2>&1 | tail -5
```
Expected: build succeeds with no errors.

- [ ] **Step 6: Prove the budget is green and ABI unchanged**

Run:
```bash
bash scripts/check_file_budget.sh | head -3
bash ./scripts/check_abi_compatibility.sh build/libcsilk.so | tail -5
```
Expected: `✔ sys_io.h: ≤320 lines`, `✔ db.c: 2549 lines (budget 900)` still fails (db.c is Task 2), and the ABI gate prints `✅ ABI compatibility gate PASSED`.

- [ ] **Step 7: Three-variant verification and commit**

Run (use separate build dirs per AGENTS.md):
```bash
cmake -B build_core -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON -DCSILK_BUILD_STABLE=OFF -DCSILK_BUILD_EXPERIMENTAL=OFF
cmake --build build_core -j4 && ctest --test-dir build_core --timeout 90 --output-on-failure
cmake --build build -j4 && ctest --test-dir build --timeout 90 --output-on-failure
```
Expected: both ctest runs end with `100% tests passed`. Then:
```bash
git add include/csilk/core/sys_io.h include/csilk/core/sys_io_types.h src/core/internal/sys_io_impl.h scripts/check_file_budget.sh
git commit -m "$(cat <<'EOF'
refactor(core): ♻️ split sys_io.h into public contract and internal impl headers

The 1590-line public header mixed backend-neutral types, libuv/io_uring
internals, and 73 inline helpers. Extract the shared types into
sys_io_types.h and the backend-specific structs/macros/helpers into a
src-only sys_io_impl.h; sys_io.h now contains only the public contract.
No public symbol or struct layout changed.
EOF
)"
```

---

## Chunk 2: Task 2 — Split the DB translation unit

### Task 2: Split `db.c` by responsibility

**Files:**
- Modify: `src/modules/db/db.c` (shrink to registry + stats)
- Modify: `src/modules/db/db_internal.h`
- Create: `src/modules/db/db_pool.c`, `src/modules/db/db_query.c`, `src/modules/db/db_stmt.c`
- Modify: `cmake/sources.cmake:135`

- [ ] **Step 1: Identify the shared statics**

Run:
```bash
sed -n '50,70p' src/modules/db/db.c
grep -nE '^static ' src/modules/db/db.c | head -30
```
Expected: statics `db_queries_total`, `db_execs_total`, `db_errors_total`, `db_duration_us_total`, `tls_bound_pool`, `tls_bound_conn`, `tls_last_err`, `drivers[16]`, `driver_count`, `registry_mutex`, `registry_initialized`.

- [ ] **Step 2: Declare the shared statics in `db_internal.h`**

Append to `src/modules/db/db_internal.h`:
```c
/* Shared state owned by db.c; extern for split translation units. */
extern atomic_uint_fast64_t db_queries_total;
extern atomic_uint_fast64_t db_execs_total;
extern atomic_uint_fast64_t db_errors_total;
extern atomic_uint_fast64_t db_duration_us_total;
extern _Thread_local csilk_db_pool_t* tls_bound_pool;
extern _Thread_local void*            tls_bound_conn;
extern _Thread_local csilk_db_err_t   tls_last_err;
extern csilk_db_driver_t* drivers[16];
extern int                driver_count;
extern csilk_mutex_t      registry_mutex;
extern int                registry_initialized;
```
Keep the definitions in `db.c` unchanged (no `static` removal) so ABI and linkage are preserved.

- [ ] **Step 3: Move pool functions into `db_pool.c`**

Create `src/modules/db/db_pool.c` with the exact includes from `db.c:36-50`, then move these functions verbatim (line ranges from analysis):
```text
db.c:136    csilk_db_get_stats
db.c:219    csilk_db_pool_get_connection
db.c:424    csilk_db_pool_acquire
db.c:500    csilk_db_pool_acquire_timeout
db.c:658    csilk_db_pool_put
db.c:724    csilk_db_pool_acquire_async
db.c:758    csilk_db_pool_put_async
db.c:868    csilk_db_with_conn
db.c:918    csilk_db_pool_get_driver_name
db.c:929    csilk_db_pool_set_connection
db.c:1036   csilk_db_pool_new / new_ex
db.c:1148   csilk_db_pool_free
db.c:1226   csilk_db_pool_on_open
db.c:1244   csilk_db_is_nonblocking / set_nonblocking
db.c:1273   csilk_db_last_error
db.c:1294   csilk_db_set_pragma
```
Delete each moved function from `db.c`. Do not rename or change signatures.

- [ ] **Step 4: Move query/exec functions into `db_query.c`**

Create `src/modules/db/db_query.c` and move:
```text
db.c:961    csilk_db_query_json_locked
db.c:1344   csilk_db_query_json
db.c:1637-1704  csilk_db_*_async family
db.c:1705   csilk_db_exec
db.c:2155-2337  csilk_db_query_param_json* / query_json_with_columns / exec_param*
```

- [ ] **Step 5: Move statement functions into `db_stmt.c`**

Create `src/modules/db/db_stmt.c` and move `db.c:2448-2549` (`csilk_stmt_prepare`, `csilk_stmt_bind_*`, `csilk_stmt_execute`, `csilk_stmt_query_json`, `csilk_stmt_close`).

- [ ] **Step 6: Register the new sources in CMake**

Edit `cmake/sources.cmake:135` `set(CSILK_DB_SOURCES …)` to add:
```cmake
    src/modules/db/db_pool.c
    src/modules/db/db_query.c
    src/modules/db/db_stmt.c
```
Run `bash ./scripts/check_module_manifest.sh` — expected: `✅ Module manifest check PASSED`.

- [ ] **Step 7: Verify build, tests, and budget red→green**

Run:
```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON
cmake --build build -j4
ctest --test-dir build -R 'db|stmt' --output-on-failure --timeout 90
bash scripts/check_file_budget.sh
```
Expected: build succeeds, all DB tests pass, and `✔ db.c: ≤900 lines`. Then commit:
```bash
git add src/modules/db/db.c src/modules/db/db_internal.h src/modules/db/db_pool.c \
        src/modules/db/db_query.c src/modules/db/db_stmt.c cmake/sources.cmake
git commit -m "$(cat <<'EOF'
refactor(db): ♻️ split db.c into pool/query/stmt translation units

The 2549-line db.c mixed driver registry, pool lifecycle, sync/async
queries, and prepared statements. Split by responsibility into db_pool.c,
db_query.c, and db_stmt.c; shared statics stay defined in db.c and are
declared extern in db_internal.h. No symbol or behavior changed.
EOF
)"
```

---

## Chunk 3: Task 3 — Converge HTTP/3 conditional compilation

### Task 3: Extract version guards into a compatibility adapter (REVISED)

**Revision rationale (2026-11-30):** Inventory showed no `OPENSSL_VERSION_NUMBER`
comparisons in HTTP/3 sources — capability detection already lives in
`cmake/dependencies.cmake:161`, which decides whether to define `CSILK_HAS_NGTCP2`.
The actual duplication was the guarded QUIC/TLS include block repeated in three
files. Revision: `h3_compat.h` centralizes that single include block; source-level
`CSILK_HAS_NGTCP2` feature guards stay in place (they are legitimate whole-feature
switches, not version sprawl).

**Files:**
- Create: `src/modules/http3/h3_compat.h`
- Modify: `src/modules/http3/http3.c`, `src/modules/http3/h3_session.c`, `src/modules/http3/http3_internal.h`

- [ ] **Step 1: Inventory the guards**

Run:
```bash
grep -nE '^#if|^#ifdef|^#ifndef' src/modules/http3/http3.c | head -40
grep -rn 'OPENSSL_VERSION\|OPENSSL_VERSION_NUMBER\|NGHTTP3\|NGTCP2' src/modules/http3 --include='*.c' --include='*.h' | head -30
```
Expected: 16 × `#ifdef CSILK_HAS_NGTCP2`, 2 × `CSILK_USE_URING`, 2 × `SO_REUSEPORT`, plus OpenSSL version checks and `__APPLE__` / `__linux__` branches.

- [ ] **Step 2: Create the compatibility header**

Create `src/modules/http3/h3_compat.h`:
```c
#pragma once
/**
 * @file h3_compat.h
 * @brief OpenSSL/QUIC version compatibility and fail-closed capability macros
 *        for the HTTP/3 module. All conditional compilation lives here.
 * @copyright MIT License
 */
#include <openssl/opensslv.h>
#include <openssl/ssl.h>

/* Fail closed when the OpenSSL build cannot provide the required QUIC API. */
#if !defined(OPENSSL_VERSION_NUMBER) || OPENSSL_VERSION_NUMBER < 0x30005000L
#define CSILK_H3_QUIC_TLS13_AVAILABLE 0
#else
#define CSILK_H3_QUIC_TLS13_AVAILABLE 1
#endif

/* Failure helper used by every guarded call site. */
#define CSILK_H3_FAIL_CLOSED() do { errno = ENOTSUP; return -1; } while (0)
```
Move every `OPENSSL_VERSION_*` and `CSILK_HAS_NGTCP2` capability check here; keep the module-feature guard (`CSILK_HAS_HTTP3`) in the build system.

- [ ] **Step 3: Replace inline guards at call sites**

In `http3.c` and `h3_session.c`:
- Add `#include "h3_compat.h"` to the top include block.
- Replace `OPENSSL_VERSION_NUMBER` comparisons with `CSILK_H3_QUIC_TLS13_AVAILABLE`.
- Replace ad-hoc `errno = ENOTSUP; return -1;` sequences with `CSILK_H3_FAIL_CLOSED()`.
- Leave platform socket options (`SO_REUSEPORT`, `SO_INCOMING_CPU`) where they are — they are not version guards.

- [ ] **Step 4: Verify Experimental build with the compat layer**

Run:
```bash
cmake -B build_exp -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_EXPERIMENTAL=ON -DUSE_ASAN=ON -DCSILK_BUILD_SHARED=ON
cmake --build build_exp -j4
ctest --test-dir build_exp -R 'h3|http3' --output-on-failure --timeout 90
```
Expected: build succeeds; H3 tests pass; no test returns `ENOTSUP` unexpectedly.

- [ ] **Step 5: Commit**

```bash
git add src/modules/http3/h3_compat.h src/modules/http3/http3.c src/modules/http3/h3_session.c
git commit -m "$(cat <<'EOF'
refactor(http3): ♻️ extract OpenSSL/QUIC version guards into compat adapter

The HTTP/3 sources scattered 16 CSILK_HAS_NGTCP2 checks and OpenSSL version
comparisons across two files, including a recently fixed <3.5 compatibility
bug. Concentrate version detection and fail-closed helpers in h3_compat.h;
call sites now use CSILK_H3_QUIC_TLS13_AVAILABLE and CSILK_H3_FAIL_CLOSED().
EOF
)"
```

---

## Chunk 4: Task 4 — Layer the Workflow directory

### Task 4: Group Workflow sources into agent/dag/policy

**Files:**
- Move: 20 files under `src/modules/workflow/` into three new subdirectories
- Modify: `cmake/sources.cmake:250` (`CSILK_WORKFLOW_SOURCES`)
- Modify: `docs/legacy_paths.map`
- Modify: `include/csilk/workflow/workflow.h` only if relative includes change (verify in Step 1)

- [ ] **Step 1: Verify relative includes before moving**

Run:
```bash
grep -rn '#include "' src/modules/workflow --include='*.c' --include='*.h' | grep -v 'csilk/' | head -30
```
Expected: all relative includes use sibling names such as `"workflow_internal.h"` or `"wf_ai_internal.h"`. Each move must be paired with an include-path fix, recorded below.

- [ ] **Step 2: Create the directories and move agent sources**

```bash
cd src/modules/workflow
mkdir -p agent dag policy
git mv skill.c wf_ai_agents.c wf_ai_nodes.c wf_ai_react_loop.c wf_ai_utils.c wf_tools.c wf_ai_internal.h agent/
```
Then fix relative includes in the moved files, e.g. `"workflow_internal.h"` → `"../workflow_internal.h"`, `"wf_ai_internal.h"` stays local.

- [ ] **Step 3: Move DAG sources**

```bash
git mv wf_graph.c wf_node.c wf_grid.c wf_run.c wf_resume.c workflow_dsl.c workflow_loader.c workflow_manager.c dag/
```
Fix relative includes to `"../workflow_internal.h"` and `"../wf_ai_internal.h"` where needed.

- [ ] **Step 4: Move policy/cluster sources**

```bash
git mv wf_cluster_sm.c wf_distributed.c wf_monitor.c wf_trace.c workflow_wal.c workflow_debug.c policy/
```
Fix relative includes similarly.

- [ ] **Step 5: Update CMake source list**

Edit `cmake/sources.cmake:250` `set(CSILK_WORKFLOW_SOURCES …)`: prefix every moved path with its new directory, e.g. `src/modules/workflow/skill.c` → `src/modules/workflow/agent/skill.c`. Run:
```bash
bash ./scripts/check_module_manifest.sh
python3 scripts/check_docs_paths.py --fix
python3 scripts/check_docs_paths.py
```
Expected: manifest check passes; docs path check reports `0 stale references`. Verify `docs/legacy_paths.map` gained entries for the moved files.

- [ ] **Step 6: Verify and commit**

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON
cmake --build build -j4
ctest --test-dir build -R 'workflow|wf_|skill|agent' --output-on-failure --timeout 90
bash ./scripts/check_abi_compatibility.sh build/libcsilk.so | tail -3
git commit -m "$(cat <<'EOF'
refactor(workflow): ♻️ layer workflow sources into agent/dag/policy groups

The 23-file workflow module was flat, mixing agent loops, DAG scheduling,
and cluster/policy concerns. Group sources into three directories and update
CSILK_WORKFLOW_SOURCES and docs path mappings. No public header or symbol
changed; this lowers the cost of the planned plugin extraction.
EOF
)"
```
Expected: all workflow tests pass; ABI gate passes.

---

## Chunk 5: Task 5 — Fold structural budgets into the tier gates

### Task 5: Make the budgets first-class CI gates

**Files:**
- Modify: `scripts/check_tier_gates.sh` (Python block after the metadata section)
- Modify: `.github/workflows/ci.yml` (lint job)
- Modify: `AGENTS.md:75` and `AGENTS.md:446` (gate list)
- Delete: `scripts/check_file_budget.sh` (temporary checker)

- [ ] **Step 1: Add the budget constants to the shell wrapper**

In `scripts/check_tier_gates.sh`, add near the other defaults:
```bash
MAX_SYS_IO_LINES=320
MAX_SYS_IO_INLINE=12
MAX_DB_C_LINES=900
```
Extend the `usage()` text and argument parser with `--max-sys-io-lines`, `--max-sys-io-inline`, `--max-db-c-lines`, and pass them into the embedded Python via `sys.argv[8:11]`.

- [ ] **Step 2: Add the Python budget checks**

Insert after the metadata-threshold section:
```python
# 4. Structural size budgets
print("\n🔍 Checking structural file budgets ...")
budgets = [
    ("include/csilk/core/sys_io.h", int(sys.argv[8]), "lines"),
    ("include/csilk/core/sys_io.h", int(sys.argv[9]), "static inline"),
    ("src/modules/db/db.c",         int(sys.argv[10]), "lines"),
]
for rel, limit, metric in budgets:
    path = root / rel
    if not path.is_file():
        fail(f"budget target missing: {rel}")
        continue
    text = path.read_text(errors="ignore")
    actual = len(text.splitlines()) if metric == "lines" else text.count("static inline")
    mark = "✔" if actual <= limit else "✖"
    print(f"  {mark} {rel}: {actual} {metric} (budget {limit})")
    if actual > limit:
        fail(f"{rel} has {actual} {metric} > budget {limit}")
```

- [ ] **Step 3: Prove the gate is red on drift**

Run:
```bash
cp cmake/modules.manifest /tmp/manifest.bak
sed -i 's/|csv|csilk-csv|CSILK_HAS_CSV|csilk\/util\/csv.h|CSILK_CSV_SOURCES|supported|none|10|0|1.00/|csv|csilk-csv|CSILK_HAS_CSV|csilk\/util\/csv.h|CSILK_CSV_SOURCES|supported|none|2|0|1.00/' cmake/modules.manifest
bash ./scripts/check_tier_gates.sh >/tmp/gate.out 2>&1; echo "exit=$?"
cp /tmp/manifest.bak cmake/modules.manifest
```
Expected: `exit=1` and `/tmp/gate.out` contains `✖ csv exported symbols 4 (budget 2)`. Restore returns `exit=0`.

- [ ] **Step 4: Wire CI and docs**

In `.github/workflows/ci.yml` lint job, ensure the step list includes:
```yaml
      - name: Tier and structural gates
        run: bash ./scripts/check_tier_gates.sh
```
In `AGENTS.md:75`, add `check_tier_gates.sh` structural budgets to the pre-commit gate description; in `AGENTS.md:446`, update the `check_tier_gates.sh` table row to mention size budgets.

- [ ] **Step 5: Remove the temporary checker and commit**

```bash
git rm scripts/check_file_budget.sh
bash ./scripts/check_tier_gates.sh | tail -3
cmake --build build --target check-format
git add scripts/check_tier_gates.sh .github/workflows/ci.yml AGENTS.md
git commit -m "$(cat <<'EOF'
ci(gates): 👷 add structural file budgets to tier gates

Fold the temporary sys_io.h/db.c size budgets into check_tier_gates.sh so
they run in CI alongside the module metadata thresholds. Drift in either file
size or the manifest budgets now fails the gate with exit 1.
EOF
)"
```
Expected: gate prints `✅ All tier gates PASSED.`

---

## Final Verification (all chunks)

Run after all five tasks:
```bash
cd /data/home/quintin/workspace/source/c/csilk
# Core-Only
cmake -B build_core -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON \
  -DCSILK_BUILD_STABLE=OFF -DCSILK_BUILD_EXPERIMENTAL=OFF
cmake --build build_core -j4 && ctest --test-dir build_core --timeout 90 --output-on-failure
# Stable
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_SHARED=ON
cmake --build build -j4 && ctest --test-dir build --timeout 90 --output-on-failure
# Experimental
cmake -B build_exp -S . -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang \
  -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_EXPERIMENTAL=ON -DCSILK_BUILD_SHARED=ON
cmake --build build_exp -j4 && ctest --test-dir build_exp --timeout 90 --output-on-failure
# Gates
bash ./scripts/check_abi_compatibility.sh build/libcsilk.so
bash ./scripts/check_module_manifest.sh
bash ./scripts/check_tier_gates.sh
bash ./scripts/check_sync_primitives.sh
./scripts/check_version_sync.sh
python3 scripts/check_docs_paths.py
python3 scripts/check_mermaid.py .
cmake --build build --target check-format
```
Expected: all three ctest runs report `100% tests passed`; all gates print their ✅ line.

**Definition of done:** zero public symbol changes, all three build variants green, structural budgets pass, docs path check reports zero stale references.
