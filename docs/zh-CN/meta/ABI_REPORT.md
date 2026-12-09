# ABI 稳定性与架构边界评估报告

> **更新日期**: 2026-12-09 | 评估 csilk 3 层 ABI 架构与不透明句柄封装
> 当前基线：v2.0.x / SOVERSION 5 — 595 个稳定导出符号（`v2.0.0` 基线 592 + `v2.0.2` 新增 3 个 TLS 运维 API；另有变体钩子记录于 `cmake/abi_variant_symbols.txt`）。
> 详见 [公开符号审查与外移清单](ABI_SYMBOL_REVIEW.md) 与权威 [演进路线图](ROADMAP.md)。

## 概述

**状态: 已完成** — 3 层 ABI 架构（Public API → Opaque Handle → Internal Implementation）已完整实现。

内部结构体定义（`csilk_ctx_s`、`csilk_server_s`、`csilk_router_s`、`csilk_app_s`、`csilk_group_s`、`csilk_mq_s`、`csilk_raft_s`、`csilk_wf_s`、`csilk_mcp_server_s`）严格封装在 `src/**_internal.h` 中，对公共 `include/` 目录完全隐藏。所有外部用户代码仅依赖稳定的不透明指针句柄与公共函数 API。

---

## 3 层 ABI 架构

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

## 当前状态

### 公共 API — 不透明前向声明
```c
typedef struct csilk_ctx_s        csilk_ctx_t;        // include/csilk/core/types.h
typedef struct csilk_server_s     csilk_server_t;     // include/csilk/core/types.h
typedef struct csilk_router_s     csilk_router_t;     // include/csilk/core/router.h
typedef struct csilk_app_s        csilk_app_t;        // include/csilk/app/app.h
typedef struct csilk_group_s      csilk_group_t;      // include/csilk/core/group.h
typedef struct csilk_mq_s         csilk_mq_t;         // include/csilk/messaging/mq.h
typedef struct csilk_mq_ctx_s     csilk_mq_ctx_t;     // include/csilk/messaging/mq.h
typedef struct csilk_raft_s       csilk_raft_t;       // csilk-ai/packages/raft/
typedef struct csilk_wf_s         csilk_wf_t;         // csilk-ai/packages/workflow/
typedef struct csilk_mcp_server_s csilk_mcp_server_t; // csilk-ai/packages/mcp/
typedef struct csilk_db_pool_s    csilk_db_pool_t;    // include/csilk/drivers/db.h
```

### 内部实现头文件（对公共 `include/` 隐藏）
```
src/internal/ctx_internal.h           — csilk_ctx_s, arena, header_map, request_id, 序列计数器
src/internal/srv_internal.h     — csilk_server_s, worker 线程池, 连接池管理
src/runtime/router/router_internal.h — csilk_router_s, trie 节点, SIMD 查找表
src/modules/mq/mq_internal.h           — csilk_mq_s, csilk_mq_ctx_s 环形缓冲区与 WAL
csilk-ai/packages/raft/                — csilk_raft_s (已迁至 csilk-dev/csilk-ai)
csilk-ai/packages/workflow/            — csilk_wf_s (已迁至 csilk-dev/csilk-ai)
csilk-ai/packages/mcp/                 — csilk_mcp_server_s (已迁至 csilk-dev/csilk-ai)
src/modules/db/db_internal.h          — csilk_db_pool_s 驱动句柄与连接池
```

### 第三方库与底层后端解耦
1. **OpenSSL 头文件解耦**：`include/csilk/core/primitives/hash.h` 采用 64-bit 内存对齐的 128 字节不透明缓存定义 `csilk_sha1_ctx` 与 `csilk_sha256_ctx`，公共头文件不再直接依赖 `<openssl/sha.h>`。
2. **底层 I/O 后端句柄解耦**：`include/csilk/core/ctx/context.h` 移除 `csilk/core/sys_io.h` 包含，内部 worker 请求钩子（`_csilk_get_work_req`）下沉至 `src/internal/ctx_internal.h`。
3. **Router 结构体完全封装**：`struct csilk_router_s` 定义下沉至 `router_internal.h`，防止外部调用者耦合 Trie 树结构与中间件数组容量。

---

## 质量验证

- [x] 所有内置中间件完全基于公共访问器 API 实现。
- [x] Core-Only 161/161 与 Stable 197/197 `ctest` 全量通过（SOVERSION 4 基线）。
- [x] 示例代码已完全迁移至干净的公共 API。
- [x] CI 矩阵（Ubuntu/macOS/ARM64/ASAN/TSAN/Fuzzing/Clang-tidy）全量绿灯通过，并新增版本同步、模块清单与双向 ABI 门禁。
- [x] `scripts/check_abi_compatibility.sh` 现同时拒绝"删除基线符号"与"新增未登记符号"；`--update-baseline` 用于有意更新冻结基线。

---

## SOVERSION 5 API 收敛更新（v2.0.x）

- 完成 C1–C7 收敛计划（见 `docs/dev/sv5-consolidation.md`）：移除 `@deprecated` 的 JSON-RPC / `totp` / `secret` 接口、合并 `csilk_session_*` 族、将 50 个裸前缀访问器统一重命名为 `csilk_ctx_get/set_*`、内部化 `bcrypt`，并将 `reflection` → `openapi`、`metrics` → `observability`、`jwt` → `middleware`。
- 重新生成 `cmake/abi_baseline_symbols.txt`（`611` → `592` 个稳定符号；T1 Web Core 为 `418` 个 `nm` 导出符号），并将共享库 `SOVERSION` 升至 `5`。

## SOVERSION 4 外移收敛更新

- 将 10 个非核心领域模块（`csv`、`vector`、`raft`、`grpc`、`permission`、`http3`、`ai`、`workflow`、`mcp`、`wasm`）及历史 Python 封装外移至 `contrib/` 独立 CMake 子项目，通过 `include/csilk/core/plugin_spi.h` 与 `include/csilk/core/h3_spi.h` 对接宿主，使 `cmake/abi_baseline_symbols.txt` 由 `845` 收敛至 `613` 个稳定符号。
- 移除已弃用的 AI OTLP 反向耦合钩子（`csilk_otlp_*_ai_trace`、`CSILK_CAP_AI_TRACE_ATTACH`）；Core 与 Stable 主仓构建均不再链接 `libcurl`。
- 在升至 `SOVERSION 5` 前通过 `scripts/check_abi_compatibility.sh` 强制执行 `SOVERSION 4` 纯 `csilk_*` 导出门禁与基线校验。

## SOVERSION 3 架构收敛更新

- 将 Web Core 收敛为 4 个物理分层库（`csilk_base`、`csilk_runtime`、`csilk_http`、`csilk_app`），移除历史兼容目标别名与各模块的遗留转发头。仅保留根级伞头文件 `include/csilk/csilk.h`（转发至 `csilk/csilk.h`），供 `#include <csilk.h>` 用户与安装时的 `PUBLIC_HEADER` 使用。
- 将 CSV 解析与序列化拆分为独立可选模块 `csilk_csv`（`CSILK_ENABLE_CSV`）。
- 通过 `obs_registry` 路由注册表（`_csilk_obs_register_route`）解除 `csilk_workflow` 对 `csilk_app` 的直接耦合。
- 将服务端实例级子系统指针统一收敛为 `csilk_server_s` 键控扩展槽（`_csilk_server_get_ext` / `_set_ext` / `_ensure_ext`）。
- 在升至 `SOVERSION 4` 前完成 `SOVERSION 3` 导出收敛与基线门禁校验。
