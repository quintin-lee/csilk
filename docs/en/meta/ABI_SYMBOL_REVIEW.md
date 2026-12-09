# Public Symbol Review & Extraction Inventory (SOVERSION 4 → 5)

> **Status**: Extracted in SOVERSION 4 (`v1.5.0+`) and consolidated in SOVERSION 5 (`v2.0+`, C1–C7 + `v2.0.2` TLS ops) | **Baseline**: `cmake/abi_baseline_symbols.txt` (**595** stable symbols)
>
> [English](ABI_SYMBOL_REVIEW.md) | [中文](../../zh-CN/meta/ABI_SYMBOL_REVIEW.md)

Before freezing `SOVERSION 3`, all candidate extraction headers and all exported `csilk_*` symbols in `libcsilk.so` were audited against two criteria:
1. Whether every exported symbol in `cmake/abi_baseline_symbols.txt` is intentionally declared in a public header under `include/csilk/`.
2. Which domain header groups remain in `SOVERSION 3` vs. `experimental` vs. scheduled for external plugin extraction in `SOVERSION 4`.

---

## 1. Candidate Extraction Header Groups

All T2 candidate extraction groups (`workflow`, `ai`, `vector`, `mcp`, `mq/raft`) now have **0** `src/internal/` includes (enforced by `scripts/check_tier_gates.sh`) and carry `CSILK_DEPRECATED` / Python `DeprecationWarning` notices ahead of SOVERSION 4:

| Group | Headers | Exported `csilk_*` Symbols | Previous Tier | SOVERSION 4 Status |
|---|---|---:|:---:|---|
| **Workflow & Agent Skills** | `csilk-ai/packages/workflow/` | **97** | T2 `supported` | Extracted into `contrib/workflow/`, then moved to [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **AI Drivers & Tool Registry** | `csilk-ai/packages/ai/` | **40** | T2 `supported` | Extracted into `contrib/ai/`, then moved to [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **MCP Server & Client** | `csilk-ai/packages/mcp/` | **25** | T2 `supported` | Extracted into `contrib/mcp/`, then moved to [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **Raft Consensus & WAL Uring** | `csilk-ai/packages/raft/` | **42** | T2 `supported` | Extracted into `contrib/raft/`, then moved to [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **Vector Index & Drivers** | `csilk-ai/packages/vector/` | **10** | T2 `supported` | Extracted into `contrib/vector/`, then moved to [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **CSV Utility** | `csilk/util/csv.h` *(retired)* | **4** | T2 `supported` | Extracted into `contrib/csv/`, then retired and removed |
| **OTLP AI Trace Helpers** | `include/csilk/observability/otlp_trace.h` (`csilk_otlp_*_ai_trace`) | **3** | T2 `supported` | Removed in SOVERSION 4 (`ai` uses `csilk_ctx_set(ctx, "ai_trace", ...)`) |
| **HTTP/3 (QUIC)** | `contrib/http3/include/csilk/protocols/h3.h` | **23** *(declared)* | T3 `experimental` | Extracted into `contrib/http3/` via zero-ABI `CSILK_CAP_H3_TRANSPORT_SPI` (`h3_spi.h`) |
| **gRPC Codec & Gateway** | `contrib/grpc/include/csilk/protocols/grpc.h` | **12** | T2 `supported` | Extracted into `contrib/grpc/` |
| **RBAC Permission Engine** | `contrib/permission/include/csilk/permission/perm.h` | **10** | T2 `supported` | Extracted into `contrib/permission/` (legacy `contrib/python` ctypes wrapper removed) |
| **WASM Sandbox** | `contrib/wasm/include/csilk/wasm/{wasm,plugin,sdk}.h` | **20** *(declared)* | T3 `experimental` | Extracted into `contrib/wasm/` |

> **Public Plugin SPI additions (+11 symbols in `v1.5.0`, 834 -> 845)**: `csilk_ctx_ref`, `csilk_ctx_unref`, `csilk_dispatch_try`, `csilk_server_get_ext`, `csilk_server_set_ext`, `csilk_obs_register_metrics`, `csilk_obs_register_admin_stats`, `csilk_obs_register_admin_monitor`, `csilk_obs_register_route`, `csilk_plugin_register_capability`, `csilk_plugin_get_capability` (in `include/csilk/core/plugin_spi.h` and `include/csilk/core/ctx/context.h`). Follow-up SOVERSION 4 convergence added +11 SPI symbols (`csilk_ctx_get_storage_driver`, `csilk_ctx_send_response`, `csilk_json_replace_object`, `csilk_obs_foreach_admin_stats`, `csilk_obs_notify_admin_monitor_{open,close}`, `csilk_obs_register_ready_check`, `csilk_server_{drain_loop,ensure_ext,get_loop}`, `csilk_worker_get_current_loop`) and extracted `grpc` (`-12`) and `permission` (`-10`) for a net `624 -> 613` baseline.

---

## 2. Undeclared Internal Symbols Privatized Before SOVERSION 3 Freeze (46 Symbols)

Previously, `cmake/libcsilk.map` exported every symbol matching `csilk_*`, which accidentally leaked **46** internal symbols that were never declared in `include/**/*.h` into `cmake/abi_baseline_symbols.txt` (`880` symbols). All 46 have been privatized (`static` or `_csilk_*` with `CSILK_INTERNAL`), reducing the frozen `SOVERSION 3` baseline from `880` to `834` symbols and enforced by `scripts/check_abi_compatibility.sh`:

- **Vector internals (14)**: `_csilk_aligned_alloc`, `_csilk_aligned_free`, `_csilk_hnsw_index_new`, `_csilk_hnsw_index_free`, `_csilk_hnsw_insert`, `_csilk_hnsw_load`, `_csilk_hnsw_mmap_open`, `_csilk_hnsw_save`, `_csilk_hnsw_search`, `_csilk_simd_cosine_distance`, `_csilk_simd_dot_product`, `_csilk_simd_l2_distance`, `_csilk_vector_milvus_init`, `_csilk_vector_qdrant_init` *(note: `csilk_simd_has_avx2` moved with the `vector` package into `csilk-ai/packages/vector/`)*.
- **Core / Server / HTTP / Router internals (19)**: `static csilk_json_marshal_response`, `_csilk_h2_register_callbacks`, `_csilk_arena_flush_free_list`, `_csilk_arena_init`, `_csilk_client_read_start`, `_csilk_client_read_stop`, `_csilk_client_ref`, `_csilk_client_unref`, `_csilk_client_write`, `_csilk_common_prefix_len_fast`, `_csilk_conn_get_state`, `_csilk_conn_is_valid_transition`, `_csilk_conn_set_state`, `_csilk_conn_state_str`, `_csilk_get_work_req`, `_csilk_memcmp_fast`, `_csilk_openapi_cache_invalidate`, `_csilk_simd_find_char`, `_csilk_spawn_workers`.
- **MCP internals (5)**: `_csilk_mcp_msg_create_error`, `_csilk_mcp_msg_create_response`, `_csilk_mcp_msg_destroy`, `_csilk_mcp_msg_parse`, `_csilk_mcp_msg_serialize`.
- **AI driver init hooks (3)**: `_csilk_ai_anthropic_init_driver`, `_csilk_ai_ollama_init_driver`, `_csilk_ai_openai_init_driver`.
- **DB internals (3)**: `_csilk_db_pool_queue_waiter`, `_csilk_mysql_interpolate_params`, `_csilk_sql_rewrite_placeholders`.
- **Raft RPC framing internals (2)**: `_csilk_raft_rpc_decode_hdr`, `_csilk_raft_rpc_encode_hdr`.
