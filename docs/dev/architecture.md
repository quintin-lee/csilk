# csilk — Architecture Reference

Deep-dive architecture notes. AGENTS.md links here for request lifecycle, worker model,
arena, router/RCU, middleware ordering, backpressure, module graph, and directory map.
Everything below is kept verbatim in sync with the codebase — treat the code as the
source of truth and update this file when the design changes.

## Request lifecycle

```
TCP/SSL accept → worker loop receives event (libuv/io_uring)
  → csilk_client_t allocated from per-worker lock-free pool
  → SSL read into arena-allocated buffer (zero-copy string views)
  → llhttp parser fills csilk_str_view_t for URL/headers/body
  → router trie lookup (AVX2/NEON SIMD accelerated, ~50 ns/lookup)
  → middleware chain executes in registration order:
      recovery → logger → auth/JWT → CORS → ratelimit → CSRF → waf → ...
  → handler invoked via csilk_next() callback chain
  → response built in arena; streaming via watermarked queues (backpressure at 64 KB high / 16 KB low)
  → connection returns to pool (keep-alive) or closed (generation-tagged recycle)
```

## Key structs

| Struct | Location | Role |
|---|---|---|
| `csilk_server_t` | `include/csilk/core/server/server.h` + opaque impl | Server state: workers, config, router epoch, loops |
| `csilk_ctx_t` | `include/csilk/core/ctx/context.h` + opaque impl | Per-request arena, headers, body views, storage, defer chain |
| `csilk_client_t` | `src/runtime/server/connection_state.c`, `src/http/server/connection_{close,io,pool,timer}.c` | Connection lifecycle: state machine (INIT→ACCEPTED→TLS→READING→PROCESSING→WRITING→STREAMING→CLOSING→CLOSED), generation tag, pending I/O counters |
| `csilk_router_t` | `include/csilk/core/router.h` + opaque impl | Segment-prefix trie with RCU/swappable readers |
| `csilk_app_t` | `include/csilk/app/app.h` | High-level app builder (hooks, groups, middleware registration) |
| `csilk_mq_t` | `include/csilk/messaging/mq.h` | Asynchronous thread-safe message queue with PubSub and WAL |
| `csilk_vector_db_t` | `contrib/vector/include/csilk/drivers/vector.h` | HNSW skip-graph vector index engine |
| `csilk_db_stmt_t` | `include/csilk/drivers/db.h` | Native prepared statement with typed parameter bindings |
| `csilk_migration_t` | `include/csilk/drivers/db/migration.h` | Flyway-style database migration engine with distributed locks |
| `csilk_ai_trace_t` | `contrib/ai/include/csilk/drivers/ai.h` | End-to-end AI latency, token throughput, and tool span tracing |
| `csilk_ai_react_loop_t` | `contrib/workflow/include/csilk/workflow/workflow.h` | Multi-step tool-calling ReAct agent execution loop |
| `csilk_ai_skill_t` | `contrib/workflow/include/csilk/drivers/ai/skill.h` | Agent Skill abstraction (L1/L2/L3 progressive disclosure); LOCAL via bounded fork/execvpe, REMOTE via `csilk_mq` |
| `csilk_tool_registry_t` | `contrib/ai/include/csilk/drivers/ai/tool_registry.h` | Centralized tool definition, schema generation & dispatch |
| `csilk_mcp_stdio_pool_t` | `contrib/mcp/include/csilk/protocols/mcp.h` | Reusable Model Context Protocol stdio client process pool |
| `csilk_secret_provider_t` | `include/csilk/core/secret.h` | Tiered cloud-native secret provider with circuit breakers |

## Concurrency model

- **Worker threads** (one per CPU core by default) each own a libuv/io_uring event loop.
- `wp->active_clients` is strictly single-thread-confined to the owning worker. Cross-worker operations must use `csilk_dispatch(ctx, cb, arg)`.
- Client recycling uses generation tags (`_csilk_client_recycle_dispatch_cb`); destruction verifies `client->generation == gen && client->state == CSILK_CONN_CLOSING` to prevent ABA/UAF.
- Teardown of `csilk_mq_t` and per-server optional subsystems (`session`, `ws_room`, `otlp_trace`, `h3`, etc.) runs via registered `_csilk_server_register_teardown()` LIFO hooks **after** all worker threads are joined.

## Arena allocation model

- Per-request arena (`csilk_ctx_t` owns it) with ~3 CPU instructions per allocation.
- `csilk_arena_alloc()` — zero-overhead, uninitialized. For zeroed memory use `csilk_arena_calloc()`.
- Multi-tier chunk free list: 4 KB / 16 KB / 64 KB tiers with a `max_total_bytes` cap.
- Reset cost ≤ 5 ns. Free-list flushed on worker exit via `_csilk_arena_flush_free_list()`.
- Heap objects bound to arena lifetime via `csilk_ctx_set_ex(c, key, ptr, destructor)`.

## Middleware chain & ordering

Middleware is a linked function list executed in registration order. Each receives
`csilk_ctx_t *c` and calls `csilk_next(c)` to delegate. A middleware that sends a response
directly must NOT call `csilk_next()`. The recovery middleware wraps the entire chain in a
`csilk_panic()` → deferred-cleanup (LIFO) → 500 path. Common ordering:

```c
csilk_app_t *app = csilk_app_new();
csilk_use(app, csilk_recovery_middleware());     // outermost: catches panics
csilk_use(app, csilk_logger_middleware());
csilk_use(app, csilk_jwt_middleware(secret));
csilk_use(app, csilk_cors_middleware(...));
csilk_use(app, csilk_ratelimit_middleware(...));
csilk_use(app, csilk_csrf_middleware(...));
csilk_use(app, csilk_waf_middleware(...));
// handler-specific middleware here
csilk_get(app, "/api/echo", echo_handler);
```

## Router & RCU

The router is a segment-prefix trie. Swaps are serialized under `server->config_mutex`,
ensuring strictly monotonic `global_epoch` advancement. Readers
(`csilk_server_router_acquire` / `release`) are 100% wait-free — no lock is held during
lookup. EBR grace periods ensure concurrent readers finish before retired trie nodes are freed.

## Streaming backpressure

`csilk_response_write()`, `csilk_sse_send()`, and `csilk_ws_send()` enforce per-connection
watermarks:

- Return `0` → high watermark (`write_high_water_mark`, default 64 KB) reached: pause the producer, resume on `csilk_on_drain()`.
- Return `-1` → queue overflow or error.

## Module layout & dependencies

Web Core consists of 4 always-built layered libraries (`csilk_base`, `csilk_runtime`,
`csilk_http`, `csilk_app`) with zero SQLite3/libcurl linkage. Optional domain modules
(`CSILK_ENABLE_*`, enabled together by `-DCSILK_BUILD_STABLE=ON`) depend strictly downward
and must not reference Web Core upward; integrations register through runtime registries
(`obs_registry.h` / `ext_registry.h`) instead of `#ifdef` upward calls. Extracted packages
live under `contrib/` and attach via `plugin_spi.h` / `h3_spi.h`.

### Dependency graph

Arrows point from dependent → dependency (`A ──→ B` means A links against B).

```
# Web Core (T1 core — always built; 4 physical layer libraries)
app           ──→ { http, runtime, base }
http          ──→ { runtime, base, llhttp, nghttp2, openssl, zlib }
runtime       ──→ { base, openssl, yaml, {libuv|liburing}, threads, m }
base          ──→ { yyjson, openssl, threads, {libuv|liburing}, m }

# Optional domain modules (T2 "supported"; OFF by default, ON via CSILK_BUILD_STABLE=ON)
observability  ──→ { app, http, runtime, base, threads }
middleware     ──→ { app, http, runtime, base, threads }
openapi        ──→ { app, http, runtime, base, threads }
mq             ──→ { http, runtime, base, {libuv} }
db             ──→ { http, runtime, base, sqlite3, optional pq/mysql/hiredis/mongoc }
umbrella       ──→ { Web Core + all enabled CSILK_ENABLE_* modules }

# Standalone contrib/ packages (built against an installed csilk + plugin_spi.h / h3_spi.h)
vector        ──→ { csilk::base, csilk::runtime, curl, m }
raft          ──→ { csilk::base, csilk::runtime, threads, m }
grpc          ──→ { csilk::base, csilk::runtime, csilk::http }
permission    ──→ { csilk::base, csilk::runtime, csilk::http }
http3         ──→ { csilk::base, csilk::runtime, csilk::http, ngtcp2, nghttp3, openssl }
ai            ──→ { csilk::base, csilk::runtime, csilk::http, curl }
workflow      ──→ { csilk::http, csilk::app, csilk_ai, csilk_vector, csilk_raft, yaml }
mcp           ──→ { csilk::http, csilk::app, csilk_ai, csilk_workflow, curl }
wasm          ──→ { csilk::base, csilk::runtime, csilk::app, optional WAMR }
db-drivers    ──→ bundled optional DB driver package (see contrib/db-drivers/README.md)
```

### Module manifest (single source of truth)

`cmake/modules.manifest` lists the 4 Web Core layers (`core`) and 5 optional modules
(`supported`) in 12 pipe-separated columns: option, target, alias, `.pc`, `CSILK_HAS_*`
guard, umbrella header, source list, `tier`, then policy thresholds `ext_runtime`,
`api_budget`, `coupling_max`, `test_ratio_floor` (core layers use `n/a|0|0|0.00` and are
exempt). `cmake/manifest.cmake` parses it; `cmake/install.cmake` derives `.pc` files and
`CSILK_HAS_*` CFLAGS; `scripts/check_tier_gates.sh` measures actuals against the
thresholds. These are enforced budgets — raising one requires an intentional, reviewed
change. Add/remove a module by editing the manifest first, then run
`check_module_manifest.sh` and `check_tier_gates.sh`.

Optional-module options in `cmake/options.cmake`: `CSILK_ENABLE_DB`, `CSILK_ENABLE_MQ`,
`CSILK_ENABLE_OBSERVABILITY`, `CSILK_ENABLE_MIDDLEWARE`, `CSILK_ENABLE_OPENAPI`.
`CSILK_BUILD_FULL` was removed at SOVERSION 4 convergence; use `CSILK_BUILD_STABLE=ON` directly.

### Key directories

| Path | Contents |
|---|---|
| `src/base/` | `csilk_base`: arena, bounded buffer, KV, header_map, url, ssrf, ext_registry, logger, JSON, crypto, reflection |
| `src/runtime/` | `csilk_runtime`: YAML config & secret provider, router trie & SIMD, server RCU/conn state, plugin loader, optional io_uring |
| `src/http/` | `csilk_http`: worker/connection/server lifecycle, H3 transport SPI, ctx/query/recovery/response, h1, h2, tls, ws |
| `src/app/` | `csilk_app`: app builder, groups, routes, core middleware (cors, gzip, jwt, logger, metrics, multipart, request_id, security_headers, sse, static, validate) |
| `src/internal/` | Private headers (`*_internal.h`, `ext_registry.h`, `obs_registry.h`) — never exposed in `include/` |
| `src/modules/{db,mq,observability,middleware,openapi}/` | Optional `CSILK_ENABLE_*` domain modules |
| `src/testing/` | Test-only helpers, excluded from production libraries |
| `contrib/` | Standalone packages (see [contrib/README.md](../../contrib/README.md)) |
| `include/csilk/` | Public opaque API mirroring the layer layout; root `include/csilk/csilk.h` is the only legacy forwarding shim |
| `tests/`, `fuzz/`, `examples/`, `python/`, `share/`, `docs/` | Tests, fuzzers, examples, bindings, runtime assets, docs |
