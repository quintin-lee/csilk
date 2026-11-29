# SOVERSION 3 Public Symbol Review & Extraction Inventory

> **Status**: Frozen for SOVERSION 3 (`v1.3.0+`) | **Baseline**: `cmake/abi_baseline_symbols.txt` (**834** stable symbols)
>
> [English](ABI_SYMBOL_REVIEW.md) | [中文](../../zh-CN/meta/ABI_SYMBOL_REVIEW.md)

Before freezing `SOVERSION 3`, all candidate extraction headers and all exported `csilk_*` symbols in `libcsilk.so` were audited against two criteria:
1. Whether every exported symbol in `cmake/abi_baseline_symbols.txt` is intentionally declared in a public header under `include/csilk/`.
2. Which domain header groups remain in `SOVERSION 3` vs. `experimental` vs. scheduled for external plugin extraction in `SOVERSION 4`.

---

## 1. Candidate Extraction Header Groups

| Group | Public Headers | Exported `csilk_*` Symbols | Tier | SOVERSION 3 Disposition | SOVERSION 4 Plan |
|---|---|---:|:---:|---|---|
| **Workflow & Agent Skills** | `include/csilk/workflow/{workflow,dsl,grid,wal}.h`, `include/csilk/drivers/ai/skill.h` | **97** | T2 `supported` | **Retain** (in `CSILK_BUILD_STABLE` & ABI baseline; used by Python `csilk.workflow` & examples) | Extract to external plugin repo attached via `obs_registry` / `ext_registry` |
| **Raft Consensus & WAL Uring** | `include/csilk/messaging/{raft,raft_wal,wal_uring}.h` | **42** | T2 `supported` | **Retain** (in `CSILK_BUILD_STABLE` & ABI baseline; 2 undeclared RPC codec helpers privatized) | Extract Raft consensus out of `csilk_mq` into standalone plugin repo |
| **Vector Index & Drivers** | `include/csilk/drivers/vector.h` | **10** | T2 `supported` | **Retain** (in `CSILK_BUILD_STABLE` & ABI baseline; 14 undeclared internal HNSW/SIMD helpers privatized; used by Python `test_csilk.py`) | Extract to external vector plugin repo |
| **HTTP/3 (QUIC)** | `include/csilk/protocols/h3.h` | **23** *(declared)* | T3 `experimental` | **Exclude from Stable & ABI baseline** (opt-in via `-DCSILK_BUILD_EXPERIMENTAL=ON` / `-DCSILK_ENABLE_HTTP3=ON`) | Graduate to T2 or retire |
| **WASM Sandbox** | `include/csilk/wasm/{wasm,plugin,sdk}.h` | **20** *(declared)* | T3 `experimental` | **Exclude from Stable & ABI baseline** (opt-in via `-DCSILK_BUILD_EXPERIMENTAL=ON` / `-DCSILK_ENABLE_WASM=ON`) | Graduate to T2 or retire |

---

## 2. Undeclared Internal Symbols Privatized Before SOVERSION 3 Freeze (46 Symbols)

Previously, `cmake/libcsilk.map` exported every symbol matching `csilk_*`, which accidentally leaked **46** internal symbols that were never declared in `include/**/*.h` into `cmake/abi_baseline_symbols.txt` (`880` symbols). All 46 have been privatized (`static` or `_csilk_*` with `CSILK_INTERNAL`), reducing the frozen `SOVERSION 3` baseline from `880` to `834` symbols and enforced by `scripts/check_abi_compatibility.sh`:

- **Vector internals (14)**: `_csilk_aligned_alloc`, `_csilk_aligned_free`, `_csilk_hnsw_index_new`, `_csilk_hnsw_index_free`, `_csilk_hnsw_insert`, `_csilk_hnsw_load`, `_csilk_hnsw_mmap_open`, `_csilk_hnsw_save`, `_csilk_hnsw_search`, `_csilk_simd_cosine_distance`, `_csilk_simd_dot_product`, `_csilk_simd_l2_distance`, `_csilk_vector_milvus_init`, `_csilk_vector_qdrant_init` *(note: `csilk_simd_has_avx2` remains public in `include/csilk/drivers/vector.h`)*.
- **Core / Server / HTTP / Router internals (19)**: `static csilk_json_marshal_response`, `_csilk_h2_register_callbacks`, `_csilk_arena_flush_free_list`, `_csilk_arena_init`, `_csilk_client_read_start`, `_csilk_client_read_stop`, `_csilk_client_ref`, `_csilk_client_unref`, `_csilk_client_write`, `_csilk_common_prefix_len_fast`, `_csilk_conn_get_state`, `_csilk_conn_is_valid_transition`, `_csilk_conn_set_state`, `_csilk_conn_state_str`, `_csilk_get_work_req`, `_csilk_memcmp_fast`, `_csilk_openapi_cache_invalidate`, `_csilk_simd_find_char`, `_csilk_spawn_workers`.
- **MCP internals (5)**: `_csilk_mcp_msg_create_error`, `_csilk_mcp_msg_create_response`, `_csilk_mcp_msg_destroy`, `_csilk_mcp_msg_parse`, `_csilk_mcp_msg_serialize`.
- **AI driver init hooks (3)**: `_csilk_ai_anthropic_init_driver`, `_csilk_ai_ollama_init_driver`, `_csilk_ai_openai_init_driver`.
- **DB internals (3)**: `_csilk_db_pool_queue_waiter`, `_csilk_mysql_interpolate_params`, `_csilk_sql_rewrite_placeholders`.
- **Raft RPC framing internals (2)**: `_csilk_raft_rpc_decode_hdr`, `_csilk_raft_rpc_encode_hdr`.
