# ABI Stability Assessment Report

> Updated: 2026-12-09 | Assessment of csilk 3-Tier ABI Architecture & Opaque Type Conversion
> Current baseline: v2.0.x / SOVERSION 5 — 592 stable exported symbols (+ variant hooks in `cmake/abi_variant_symbols.txt`).
> See [Public Symbol Review](ABI_SYMBOL_REVIEW.md) and the canonical [Roadmap](ROADMAP.md) for the convergence plan.

## Summary

**Status: COMPLETE** — The 3-tier ABI architecture (Public API → Opaque Handle → Internal Implementation) has been fully implemented.

Internal struct definitions (`csilk_ctx_s`, `csilk_server_s`, `csilk_router_s`, `csilk_app_s`, `csilk_group_s`, `csilk_mq_s`, `csilk_raft_s`, `csilk_wf_s`, `csilk_mcp_server_s`) are strictly encapsulated in `src/**_internal.h` and hidden from the public `include/` directory. All external consumers interact exclusively via public opaque handles and stable accessor/mutator functions.

---

## 3-Tier Architecture

```
Public API (include/csilk/*.h)
       │
       ▼
Opaque Handles (csilk_ctx_t, csilk_router_t, csilk_server_t, csilk_app_t, csilk_mq_t...)
       │
       ▼
Internal Implementation (*_internal.h, ctx_internal.h, router_internal.h, server_internal.h...)
```

---

## Current State

### Public API — Opaque Forward Declarations
```c
typedef struct csilk_ctx_s        csilk_ctx_t;        // include/csilk/core/types.h
typedef struct csilk_server_s     csilk_server_t;     // include/csilk/core/types.h
typedef struct csilk_router_s     csilk_router_t;     // include/csilk/core/router.h
typedef struct csilk_app_s        csilk_app_t;        // include/csilk/app/app.h
typedef struct csilk_group_s      csilk_group_t;      // include/csilk/core/group.h
typedef struct csilk_mq_s         csilk_mq_t;         // include/csilk/messaging/mq.h
typedef struct csilk_mq_ctx_s     csilk_mq_ctx_t;     // include/csilk/messaging/mq.h
typedef struct csilk_raft_s       csilk_raft_t;       // contrib/raft/include/csilk/messaging/raft.h
typedef struct csilk_wf_s         csilk_wf_t;         // contrib/workflow/include/csilk/workflow/workflow.h
typedef struct csilk_mcp_server_s csilk_mcp_server_t; // contrib/mcp/include/csilk/protocols/mcp.h
typedef struct csilk_db_pool_s    csilk_db_pool_t;    // include/csilk/drivers/db.h
```

### Internal Implementation Headers (hidden from public `include/`)
```
src/internal/ctx_internal.h           — csilk_ctx_s, arena, header_map, request_id, sequence counter
src/internal/srv_internal.h     — csilk_server_s, worker pools, connection lists
src/runtime/router/router_internal.h — csilk_router_s, trie nodes, SIMD lookup tables
src/modules/mq/mq_internal.h           — csilk_mq_s, csilk_mq_ctx_s ring buffers & WAL
contrib/raft/src/raft_internal.h         — csilk_raft_s consensus state & channels
contrib/workflow/src/workflow_internal.h            — csilk_wf_s DAG execution graphs
contrib/mcp/src/mcp_internal.h      — csilk_mcp_server_s tools & JSON-RPC dispatchers
src/modules/db/db_internal.h          — csilk_db_pool_s backend connections
```

### Third-Party & Backend Decoupling
1. **OpenSSL Headers Decoupled**: `include/csilk/core/primitives/hash.h` defines `csilk_sha1_ctx` and `csilk_sha256_ctx` using 64-bit aligned opaque memory buffers (128 bytes), removing `<openssl/sha.h>` from all public headers.
2. **Backend I/O Handles Decoupled**: `include/csilk/core/ctx/context.h` no longer includes `csilk/core/sys_io.h`. Internal worker request hooks (`_csilk_get_work_req`) are relocated to `src/internal/ctx_internal.h`.
3. **Router Struct Encapsulated**: `struct csilk_router_s` moved to `router_internal.h`, preventing external callers from binding to trie node offsets or static middleware array limits.

---

## Migration & Quality Assurance

- [x] All built-in middleware use public accessor APIs exclusively.
- [x] Core-Only 161/161 and Stable 197/197 `ctest` suites pass 100% (SOVERSION 4 baseline).
- [x] Examples updated to use clean public APIs and opaque handles.
- [x] Full clang-format, clang-tidy, version-sync, module-manifest and bidirectional ABI verification in CI matrix.
- [x] `scripts/check_abi_compatibility.sh` now rejects both removed **and** unregistered new exported symbols; `--update-baseline` regenerates the frozen table intentionally.

---

## SOVERSION 5 Consolidation (v2.0.x)

- Executed C1–C7 consolidation (`docs/dev/sv5-consolidation.md`): removed `@deprecated` JSON-RPC / `totp` / `secret` APIs, consolidated `csilk_session_*`, unified 50 bare `csilk_get/set_*` accessors onto `csilk_ctx_get/set_*`, internalized `bcrypt`, and moved `reflection` → `openapi`, `metrics` → `observability`, `jwt` → `middleware`.
- Regenerated `cmake/abi_baseline_symbols.txt` (`611` → `592` stable symbols; T1 Web Core `457` → `418` `nm` exports) and bumped shared-library `SOVERSION` to `5`.

## SOVERSION 4 Consolidation

- Extracted 10 non-core domain modules (`csv`, `vector`, `raft`, `grpc`, `permission`, `http3`, `ai`, `workflow`, `mcp`, `wasm`) and deprecated Python wrappers into standalone CMake packages under `contrib/`, linked through `include/csilk/core/plugin_spi.h` and `include/csilk/core/h3_spi.h`, reducing `cmake/abi_baseline_symbols.txt` from `845` to `613` stable symbols.
- Removed deprecated AI OTLP reverse hooks (`csilk_otlp_*_ai_trace`, `CSILK_CAP_AI_TRACE_ATTACH`); `libcurl` is no longer linked by Core or Stable in-repo targets.
- Enforced `SOVERSION 4` symbol exports and baseline verification via `scripts/check_abi_compatibility.sh` before bumping to `SOVERSION 5`.

## SOVERSION 3 Consolidation

- Consolidated Web Core into 4 physical layer libraries (`csilk_base`, `csilk_runtime`, `csilk_http`, `csilk_app`) and removed legacy compatibility target aliases plus all per-module forwarding headers. The single root umbrella shim `include/csilk/csilk.h` (forwarding to `csilk/csilk.h`) is intentionally retained for `#include <csilk.h>` consumers and the installed `PUBLIC_HEADER`.
- Extracted CSV utilities into the standalone optional `csilk_csv` module (`CSILK_ENABLE_CSV`).
- Decoupled `csilk_workflow` HTTP route binding from `csilk_app` via `obs_registry` route registration (`_csilk_obs_register_route`).
- Consolidated per-server subsystem pointers into the keyed extension table on `csilk_server_s` (`_csilk_server_get_ext` / `_set_ext` / `_ensure_ext`).
- Enforced `SOVERSION 3` symbol exports before bumping to `SOVERSION 4`.
