# 公开符号审查与外移清单（SOVERSION 4 → 5）

> **状态**: SOVERSION 4 已完成外移（`v1.5.0+`）并在 SOVERSION 5 完成 C1–C7 API 收敛及 `v2.0.2` TLS 运维扩展（`v2.0+`） | **基线**: `cmake/abi_baseline_symbols.txt`（**595** 个稳定符号）
>
> [English](../../en/meta/ABI_SYMBOL_REVIEW.md) | [中文](ABI_SYMBOL_REVIEW.md)

在 `SOVERSION 3` 冻结前，我们对候选外移头文件组与 `libcsilk.so` 全量导出符号执行了双重审计：
1. 核查 `cmake/abi_baseline_symbols.txt` 中的每个导出符号是否都在 `include/csilk/` 公开头文件中显式声明；
2. 明确各领域头文件组在 `SOVERSION 3` 中的去留策略，以及在 `SOVERSION 4` 外移至独立插件仓的计划。

---

## 1. 候选外移公开头文件组清单

所有 T2 候选外移模块组（`workflow`、`ai`、`vector`、`mcp`、`mq/raft`）现已实现 `src/internal/` 零引用（由 `scripts/check_tier_gates.sh` 门禁强制），并在 SOVERSION 4 之前统一标注了 `CSILK_DEPRECATED` / Python `DeprecationWarning`：

| 候选组 | 头文件 | 导出 `csilk_*` 符号数 | 原分层 | SOVERSION 4 状态 |
|---|---|---:|:---:|---|
| **Workflow 与 Agent Skills** | `csilk-ai/packages/workflow/` | **97** | T2 `supported` | 曾外移至 `contrib/workflow/`，现已迁至 [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **AI 驱动与工具注册表** | `csilk-ai/packages/ai/` | **40** | T2 `supported` | 曾外移至 `contrib/ai/`，现已迁至 [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **MCP 服务端与客户端** | `csilk-ai/packages/mcp/` | **25** | T2 `supported` | 曾外移至 `contrib/mcp/`，现已迁至 [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **Raft 共识与 WAL Uring** | `csilk-ai/packages/raft/` | **42** | T2 `supported` | 曾从 `csilk_mq` 拆出至 `contrib/raft/`，现已迁至 [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **Vector 向量索引与驱动** | `csilk-ai/packages/vector/` | **10** | T2 `supported` | 曾外移至 `contrib/vector/`，现已迁至 [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai) |
| **CSV 工具模块** | `csilk/util/csv.h` *（已下线）* | **4** | T2 `supported` | 曾外移至 `contrib/csv/`，现已退役移除 |
| **OTLP AI 追踪辅助** | `include/csilk/observability/otlp_trace.h`（`csilk_otlp_*_ai_trace`） | **3** | T2 `supported` | 已于 SOVERSION 4 移除（`ai` 改用 `csilk_ctx_set(ctx, "ai_trace", ...)`） |
| **HTTP/3 (QUIC)** | `contrib/http3/include/csilk/protocols/h3.h` | **23** *（头声明）* | T3 `experimental` | 已通过零 ABI 扩展点 `CSILK_CAP_H3_TRANSPORT_SPI`（`h3_spi.h`）外移至 `contrib/http3/` |
| **gRPC 帧与网关** | `contrib/grpc/include/csilk/protocols/grpc.h` | **12** | T2 `supported` | 已外移至 `contrib/grpc/` |
| **RBAC 权限引擎** | `contrib/permission/include/csilk/permission/perm.h` | **10** | T2 `supported` | 已外移至 `contrib/permission/`（旧的 `contrib/python` ctypes 封装已移除） |
| **WASM 插件沙箱** | `contrib/wasm/include/csilk/wasm/{wasm,plugin,sdk}.h` | **20** *（头声明）* | T3 `experimental` | 已外移至 `contrib/wasm/` |

> **公开插件 SPI 增补（`v1.5.0` +11 个符号，834 → 845）**：`csilk_ctx_ref`、`csilk_ctx_unref`、`csilk_dispatch_try`、`csilk_server_get_ext`、`csilk_server_set_ext`、`csilk_obs_register_metrics`、`csilk_obs_register_admin_stats`、`csilk_obs_register_admin_monitor`、`csilk_obs_register_route`、`csilk_plugin_register_capability`、`csilk_plugin_get_capability`（声明于 `include/csilk/core/plugin_spi.h` 与 `include/csilk/core/ctx/context.h`）。后续 SOVERSION 4 收敛进一步新增 11 个 SPI 符号并外移 `grpc`（`-12`）与 `permission`（`-10`），净基线由 `624` 收敛为 `613`。

---

## 2. SOVERSION 3 冻结前清理的 46 个未声明内部泄漏符号

此前 `cmake/libcsilk.map` 按 `csilk_*` 前缀放行导出，意外将 **46** 个未在任何 `include/**/*.h` 公开头中声明的内部符号纳入了 `cmake/abi_baseline_symbols.txt`（共 880 个）。现已全部私有化（改为 `static` 或 `CSILK_INTERNAL _csilk_*`），冻结基线由 `880` 收敛至 `834` 个符号，并由 `scripts/check_abi_compatibility.sh` 自动门禁校验：

- **Vector 内部符号（14 个）**：`_csilk_aligned_alloc`、`_csilk_aligned_free`、`_csilk_hnsw_index_new`、`_csilk_hnsw_index_free`、`_csilk_hnsw_insert`、`_csilk_hnsw_load`、`_csilk_hnsw_mmap_open`、`_csilk_hnsw_save`、`_csilk_hnsw_search`、`_csilk_simd_cosine_distance`、`_csilk_simd_dot_product`、`_csilk_simd_l2_distance`、`_csilk_vector_milvus_init`、`_csilk_vector_qdrant_init` *（注：`csilk_simd_has_avx2` 已随 `vector` 包迁至 `csilk-ai/packages/vector/`）*。
- **Core / Server / HTTP / Router 内部符号（19 个）**：`static csilk_json_marshal_response`、`_csilk_h2_register_callbacks`、`_csilk_arena_flush_free_list`、`_csilk_arena_init`、`_csilk_client_read_start`、`_csilk_client_read_stop`、`_csilk_client_ref`、`_csilk_client_unref`、`_csilk_client_write`、`_csilk_common_prefix_len_fast`、`_csilk_conn_get_state`、`_csilk_conn_is_valid_transition`、`_csilk_conn_set_state`、`_csilk_conn_state_str`、`_csilk_get_work_req`、`_csilk_memcmp_fast`、`_csilk_openapi_cache_invalidate`、`_csilk_simd_find_char`、`_csilk_spawn_workers`。
- **MCP 内部符号（5 个）**：`_csilk_mcp_msg_create_error`、`_csilk_mcp_msg_create_response`、`_csilk_mcp_msg_destroy`、`_csilk_mcp_msg_parse`、`_csilk_mcp_msg_serialize`。
- **AI 驱动初始化钩子（3 个）**：`_csilk_ai_anthropic_init_driver`、`_csilk_ai_ollama_init_driver`、`_csilk_ai_openai_init_driver`。
- **DB 内部符号（3 个）**：`_csilk_db_pool_queue_waiter`、`_csilk_mysql_interpolate_params`、`_csilk_sql_rewrite_placeholders`。
- **Raft RPC 帧头内部符号（2 个）**：`_csilk_raft_rpc_decode_hdr`、`_csilk_raft_rpc_encode_hdr`。
