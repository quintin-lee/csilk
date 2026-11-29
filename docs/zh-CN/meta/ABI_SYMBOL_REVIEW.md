# SOVERSION 3 公开符号审查与外移清单

> **状态**: SOVERSION 3 冻结前定稿（`v1.3.0+`） | **基线**: `cmake/abi_baseline_symbols.txt`（**834** 个稳定符号）
>
> [English](../../en/meta/ABI_SYMBOL_REVIEW.md) | [中文](ABI_SYMBOL_REVIEW.md)

在 `SOVERSION 3` 冻结前，我们对候选外移头文件组与 `libcsilk.so` 全量导出符号执行了双重审计：
1. 核查 `cmake/abi_baseline_symbols.txt` 中的每个导出符号是否都在 `include/csilk/` 公开头文件中显式声明；
2. 明确各领域头文件组在 `SOVERSION 3` 中的去留策略，以及在 `SOVERSION 4` 外移至独立插件仓的计划。

---

## 1. 候选外移公开头文件组清单

| 候选组 | 公开头文件 | 导出 `csilk_*` 符号数 | 分层 | SOVERSION 3 处置 | SOVERSION 4 规划 |
|---|---|---:|:---:|---|---|
| **Workflow 与 Agent Skills** | `include/csilk/workflow/{workflow,dsl,grid,wal}.h`、`include/csilk/drivers/ai/skill.h` | **97** | T2 `supported` | **保留**（纳入 `CSILK_BUILD_STABLE` 与 ABI 基线；Python `csilk.workflow` 与示例依赖） | 外移至通过 `obs_registry` / `ext_registry` 挂载的独立插件仓 |
| **Raft 共识与 WAL Uring** | `include/csilk/messaging/{raft,raft_wal,wal_uring}.h` | **42** | T2 `supported` | **保留**（纳入 `CSILK_BUILD_STABLE` 与 ABI 基线；已将 2 个未声明的 RPC 帧头编解码辅助函数私有化） | 从 `csilk_mq` 中拆出 Raft 共识引擎至独立插件仓 |
| **Vector 向量索引与驱动** | `include/csilk/drivers/vector.h` | **10** | T2 `supported` | **保留**（纳入 `CSILK_BUILD_STABLE` 与 ABI 基线；已将 14 个未声明的 HNSW/SIMD 内部符号私有化；Python `test_csilk.py` 依赖） | 外移至独立 Vector 插件仓 |
| **HTTP/3 (QUIC)** | `include/csilk/protocols/h3.h` | **23** *（头声明）* | T3 `experimental` | **移出 Stable 与 ABI 基线**（仅通过 `-DCSILK_BUILD_EXPERIMENTAL=ON` / `-DCSILK_ENABLE_HTTP3=ON` 显式启用） | 毕业进入 T2 或退场 |
| **WASM 插件沙箱** | `include/csilk/wasm/{wasm,plugin,sdk}.h` | **20** *（头声明）* | T3 `experimental` | **移出 Stable 与 ABI 基线**（仅通过 `-DCSILK_BUILD_EXPERIMENTAL=ON` / `-DCSILK_ENABLE_WASM=ON` 显式启用） | 毕业进入 T2 或退场 |

---

## 2. SOVERSION 3 冻结前清理的 46 个未声明内部泄漏符号

此前 `cmake/libcsilk.map` 按 `csilk_*` 前缀放行导出，意外将 **46** 个未在任何 `include/**/*.h` 公开头中声明的内部符号纳入了 `cmake/abi_baseline_symbols.txt`（共 880 个）。现已全部私有化（改为 `static` 或 `CSILK_INTERNAL _csilk_*`），冻结基线由 `880` 收敛至 `834` 个符号，并由 `scripts/check_abi_compatibility.sh` 自动门禁校验：

- **Vector 内部符号（14 个）**：`_csilk_aligned_alloc`、`_csilk_aligned_free`、`_csilk_hnsw_index_new`、`_csilk_hnsw_index_free`、`_csilk_hnsw_insert`、`_csilk_hnsw_load`、`_csilk_hnsw_mmap_open`、`_csilk_hnsw_save`、`_csilk_hnsw_search`、`_csilk_simd_cosine_distance`、`_csilk_simd_dot_product`、`_csilk_simd_l2_distance`、`_csilk_vector_milvus_init`、`_csilk_vector_qdrant_init` *（注：`csilk_simd_has_avx2` 在 `include/csilk/drivers/vector.h` 中公开声明，继续保留）*。
- **Core / Server / HTTP / Router 内部符号（19 个）**：`static csilk_json_marshal_response`、`_csilk_h2_register_callbacks`、`_csilk_arena_flush_free_list`、`_csilk_arena_init`、`_csilk_client_read_start`、`_csilk_client_read_stop`、`_csilk_client_ref`、`_csilk_client_unref`、`_csilk_client_write`、`_csilk_common_prefix_len_fast`、`_csilk_conn_get_state`、`_csilk_conn_is_valid_transition`、`_csilk_conn_set_state`、`_csilk_conn_state_str`、`_csilk_get_work_req`、`_csilk_memcmp_fast`、`_csilk_openapi_cache_invalidate`、`_csilk_simd_find_char`、`_csilk_spawn_workers`。
- **MCP 内部符号（5 个）**：`_csilk_mcp_msg_create_error`、`_csilk_mcp_msg_create_response`、`_csilk_mcp_msg_destroy`、`_csilk_mcp_msg_parse`、`_csilk_mcp_msg_serialize`。
- **AI 驱动初始化钩子（3 个）**：`_csilk_ai_anthropic_init_driver`、`_csilk_ai_ollama_init_driver`、`_csilk_ai_openai_init_driver`。
- **DB 内部符号（3 个）**：`_csilk_db_pool_queue_waiter`、`_csilk_mysql_interpolate_params`、`_csilk_sql_rewrite_placeholders`。
- **Raft RPC 帧头内部符号（2 个）**：`_csilk_raft_rpc_decode_hdr`、`_csilk_raft_rpc_encode_hdr`。
