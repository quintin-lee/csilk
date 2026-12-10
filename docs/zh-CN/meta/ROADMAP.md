# csilk 演进路线图 (v2.0.x / SOVERSION 5)

> **当前版本**: `2.0.3` | **SOVERSION**: `5` | **状态**: 主仓保留 Web Core + 5 个可选模块（`db`/`mq`/`observability`/`middleware`/`openapi`）；领域扩展已外移至 `contrib/` 独立子项目
>
> [English](../../en/meta/ROADMAP.md) | [中文](ROADMAP.md)

本文档是唯一的权威路线图，历史的 `ROADMAP-v1.2.md` 已合并至此。版本号由
`scripts/check_version_sync.sh` 校验，模块清单由 `scripts/check_module_manifest.sh`
校验。

---

## 1. 当前状态

| 项目 | 取值 |
|---|---|
| 语言 / 标准 | C23（GCC 13+ / Clang 19+） |
| 构建布局 | 4 层 Web Core（`base`、`runtime`、`http`、`app`）+ 5 个主仓可选模块（另有 `contrib/` 独立子项目） |
| 模块单源清单 | `cmake/modules.manifest`（由 `cmake/manifest.cmake` 解析） |
| 默认构建 | `CSILK_BUILD_STABLE=OFF` — 仅 T1 Web Core，对 `sqlite3` / `libcurl` 零依赖 |
| Stable 分级 | `CSILK_BUILD_STABLE=ON` 启用全部 5 个 T2 `supported` 模块（`db`、`mq`、`observability`、`middleware`、`openapi`） |
| 支持平台 | Linux（glibc 主 CI 与 Alpine musl CI）、macOS（单 Worker）、Windows（`MSYS2 UCRT64` 与 `clang-cl` + `vcpkg`，单 Worker libuv IOCP） |
| 测试 | Core-Only + Stable + 仓内 `contrib/` 5 包（`http3`/`grpc`/`permission`/`db-drivers`/`wasm`）CI 矩阵（`ctest` 100% 通过；由 `scripts/check_tier_gates.sh` 分层校验；原 5 个维护态包已迁入 `csilk-dev/csilk-ai`） |
| ABI | SOVERSION 5，595 个稳定导出符号（`v2.0.0` 基线 592 + `v2.0.2` 新增 3 个 TLS 运维 API）+ `cmake/abi_variant_symbols.txt` 变体钩子（见 [公开符号审查](ABI_SYMBOL_REVIEW.md)） |
| 实现纪律 | 运行时缺失时 fail-closed（`ENOTSUP`）；无模拟 stub |

---

## 2. 已完成里程碑

| 版本 | 交付内容 |
|---|---|
| v0.7.0 | 模块化 CMake Target DAG、原生 Anthropic 驱动、全栈 MCP Server、Raft WAL 复制、原生预编译语句、数据库容器 CI 矩阵 |
| v0.8.0 | 原生 `io_uring` 稳定性、Raft WAL/快照持久化、HNSW 跳表检索、OTLP 全链路追踪、C/Python ABI 布局门禁 |
| v0.9.0 | ABI 不透明化（Phase C & D）、`libcsilk.map` 导出白名单、WASM 沙箱、覆盖率冲刺 |
| v1.0.0 LTS | SOVERSION 1 锁定与自动化 ABI 门禁、Python `asyncio` 绑定 + PyPI OIDC、Conan/Homebrew/vcpkg 分发、对比性能白皮书 |
| v1.1.x | 真实 HTTP/3 QUIC 传输、JWT 常量时间比较、Secret 缓存、滑动限流饱和修复、Redis/Session 加固 |
| v1.2.0 | HTTP/3 数据面、可插拔会话存储、gRPC 编解码与网关、WAMR 真实运行时、AF_XDP 内核旁路、生产强化、"战略功能收敛"里程碑 |
| **v1.3.0** | **自顶向下功能收敛 + 自底向上架构硬化**：4 层 Web Core、`obs_registry` 运行时解耦、重复子系统合并、删除模拟 stub 与空壳插件包装器、真实 WASM/HTTP3 运行时、安全加固 |
| **v1.4.0** | **架构收敛发布**：SOVERSION 3 ABI 冻结（834 个稳定符号）、模块清单分层、分层覆盖率门禁、T2 DB 测试加固，以及 MCP SSE 栈 UAF、HTTP/3 OpenSSL 兼容性与 MySQL 8.0 事务修复 |
| **v1.5.0** | **SOVERSION 3 收口与护栏发布**：公开插件 SPI（`plugin_spi.h`，+11 符号至 845）、外移候选模块与 `wasm` 实现 `src/internal/` 零引用、仓外独立编译验证（`vector`/`ai`/`raft`/`workflow`/`mcp`）、v2.0 弃用公告、T1/T2 超大单文件拆分与自动化门禁（`<= 845` ABI 上限/LOC/allowlist），以及 macOS `@rpath` 与 `csilk::shared` 打包修复 |
| **v1.6.0** | **Web Core 收敛与模块治理收口**：`contrib/csv` 退役与 `contrib/` 元数据门禁、T2 模块 API 冻结（`cmake/abi_t2/` 基线 + `--t2-frozen-check` 双向校验）、T2 `csilk_middleware` 与 `csilk_openapi` 提取、OTLP API 收敛至 `csilk_observability`、数据库驱动收敛至 `contrib/db-drivers`、`WAL SPI` 提升为公开能力、T1 核心符号 505→457，全局基线 613 冻结 |
| **v2.0.0** | **SOVERSION 5 API 大收敛（C1–C7）与 Windows 全平台支持**：移除 `totp`/`secret`/JSON-RPC 弃用接口、合并 `csilk_session_*` 并统一 50 个 `csilk_ctx_get/set_*` 访问器、`reflection`→`openapi`、`metrics`→`observability`、`jwt`→`middleware`（ABI 611 → **592**）、启用完整 Windows 单 Worker CI（`MSYS2 UCRT64` + `clang-cl`）、`verify_variants.sh`、cgroup v2 测试隔离，并将 `ai` 驱动迁至 `csilk-dev/cmod`（后续随 Maintenance 包拆入 `csilk-dev/csilk-ai`） |
| **v2.0.1** | **SOVERSION 5 对齐与加固**：共享库 `SOVERSION` 升至 `5` 并收紧 ABI 上限（`595` / `450`）、`contrib/ai` 迁移至 `cmod`、session 双重释放与 JWT 签名清零加固、`contrib/http3` 路径栈悬垂修复 |
| **v2.0.2** | **聚焦 Web Core 收口、TLS 零停机与百万级 QPS 优化**：移除自研 `io_uring` 后端并全面收敛至 `libuv`、将 5 个维护态 `contrib/` 包拆出至 `csilk-dev/csilk-ai`、新增零停机 TLS 重载/SNI 路由/mTLS 客户端 CN 提取（+3 符号至 **595**）、Alpine musl CI 与 `Dockerfile`、补齐 4 个高危 libFuzzer，以及多 Worker/HTTP/1.1/HTTP/2 热路径优化（8 Worker HTTP/1.1 达 1.30M QPS、TLS HTTP/2 达 1.76M QPS） |

### v1.4.0 架构收敛（已发布）

`v1.4.0` 汇总了 `v1.3.0` 标签之后的 26 个提交，覆盖结构性收敛与后续硬化：

- 可选模块集中到 `src/modules/`，公开头、测试与文档路径同步对齐。
- workflow 经 `obs_registry` 脱离 `csilk_app`；`csilk.h` 按模块条件包含；移除遗留转发头与兼容目标别名。
- 服务端扩展槽统一（`_csilk_server_set_ext` / `ensure_ext` / `register_teardown`）。
- `curl_common.h`、`wal_common.*`、指针注册表统一；删除死 helper。
- `SOVERSION` 由 2 升至 3；CSV 拆为独立可选模块。
- io_uring `fs_event` 改为真实 `inotify`；logger free pool 修复 TSan ABA 竞态。

逐提交记录见 `CHANGELOG.md`。

### v1.6.0 Web Core 收敛与模块治理（已发布）

`v1.6.0` 是 SOVERSION 4 的治理收口版本，完成模块提取、API 冻结与护栏量化：

- **T2 模块提取**：`csilk_middleware`（session / ratelimit / waf / csrf / auth / circuit_breaker）与 `csilk_openapi`（spec + Swagger UI）从 Web Core 拆出，T1 核心导出符号 505 → 457。
- **T2 模块 API 冻结**：每个 T2 模块的 `csilk_*` 导出集合在 `cmake/abi_t2/` 冻结，`check_tier_gates.sh --t2-frozen-check` 双向校验（新增/移除均须评审）。
- **数据库驱动收敛**：SQLite3 + PostgreSQL 保留在 `csilk_db`；MySQL / Redis / MongoDB 驱动外移至 `contrib/db-drivers/`；不透明 prepared-statement SPI 助手（`csilk_stmt_alloc` / `csilk_stmt_get_handle` / `csilk_stmt_free`）公开。
- **WAL 异步组提交 SPI**：`mq_wal_async` 写线程与 FNV-1a 校验助手提升为 `CSILK_CAP_WAL_ASYNC_OPS` 公开能力（`include/csilk/messaging/wal.h`），供共识 / 工作流层复用。
- **contrib 生命周期**：`csilk-contrib-meta`（`Owner` / `Tier` / `Review-By`）成为 `check_tier_gates.sh` 强制门禁；T2 `test_ratio_floor` 棘轮只升不降。
- **测试密度收口**：`mq` 模块 `test/src` LOC 比率由 0.47 提升至 **0.50**（新增 `test_mq_async` 覆盖 FNV-1a 边界、WAL 异步批写、截断恢复、handler 链顺序、零长发布与统计单调性）。

逐提交记录见 `CHANGELOG.md`。

---

## 3. 下一 LTS：功能收敛计划

结构性收敛已完成，剩下的是**范围收敛**：可选模块面（Workflow 8k 行、DB 7.4k、
MQ/Raft 6k）数倍于 HTTP/1.1 核心（2.9k），且部分模块测试覆盖极薄。

### 阶段 0 — 收口当前收敛 ✅ 已完成

- [x] 补全 `CHANGELOG.md` / `CHANGELOG.zh-CN.md` 的 `1.3.0` 与 `Unreleased`。
- [x] 重生成 `cmake/abi_baseline_symbols.txt`（877 → 880）；`check_abi_compatibility.sh` 改为双向校验并提供 `--update-baseline`；`TEST_OOM` 变体符号记录于 `cmake/abi_variant_symbols.txt`。
- [x] 建立 `cmake/modules.manifest` 单源清单，`install.cmake` 枚举由其派生；新增 `scripts/check_module_manifest.sh` 并接入 CI/tooling 门禁。
- [x] 刷新文档版本与路径；新增 `scripts/check_docs_paths.py`（配合 `docs/legacy_paths.map`）并接入 CI。
- [x] 清理残留的重复 `set()` 与失效引用。

### 阶段 1 — 定义模块分级契约（核心决策）✅ 已完成

- [x] 将模块划分为三级：**T1 Core**（`core`，始终构建、ABI 锁定）、**T2 Supported**（`supported`，进入 Stable、需真实测试）、**T3 Experimental**（`experimental`，HTTP/3、WASM — 显式启用，不纳入 Stable 与 ABI 承诺）。
- [x] 解决 `CSILK_BUILD_FULL` 语义不一致：重命名为 `CSILK_BUILD_STABLE`；弃用兼容别名已移除（SOVERSION 4 收敛期）。CI 运行 `core-minimal` + `stable` 两变体。
- [x] 在 `cmake/modules.manifest` 中记录每个模块的 tier，并由 `check_module_manifest.sh` 强制校验。
- [x] 为 manifest 增加四个策略阈值列——`ext_runtime`、`api_budget`、`coupling_max`、`test_ratio_floor`——并由 `check_tier_gates.sh` 强制校验（实测值与预算比对，含漂移检测）。这使模块治理从人工审查转为量化门禁，并确认 AI/observability 的 include 循环已消除（`ai` 与 `observability` 的耦合度均为 0）。

### 阶段 2 — 软合并（不删除公开 API）

- [x] 将共享 WAL 辅助合并入 MQ（`src/modules/mq/mq_wal_async.{h,c}`），供 MQ / Raft / Workflow 策略层统一调用。
- [x] 将 `obs_registry`、`service_locator`、`tool_registry` 统一为一套 name→vtable 扩展注册表（`src/base/ext_registry.c`）。
- [x] 审查"职责重叠"的中间件组，仅合并真正重复的代码。所列三组实际是互补关系而非重复：`csrf` / `security_headers` / `waf` 分别负责令牌校验 / 响应安全头 / 请求规则；`metrics` / `request_id` / `otlp_trace` 分别负责计数器 / UUID 日志关联 / W3C 分布式追踪；`auth` / `jwt` 分别是通用 Bearer 钩子与结构化校验器（`src/modules/middleware/auth.c:22-26`）。删除其公开 API 只会移除不同功能而非消除重复。真正重复的代码已统一：`csrf.c` 与 `otlp_trace.c` 改用 `csilk_crypto_fill_random()`，不再各自实现熵源链，并移除了弱 `rand()` ID 回退。
- [x] 通过 `scripts/check_tier_gates.sh` 强制执行各 tier 最低测试数与覆盖率门禁，并将 `cmake/tooling.cmake` 与 `.github/workflows/coverage.yml` 全局门禁统一为 `74%`。

### 阶段 3 — 硬收敛（`SOVERSION 4`）

- [x] 外移前置解耦与弃用准备（保持 `SOVERSION 3` 兼容）：
  - 新增公开不透明插件 SPI（`include/csilk/core/plugin_spi.h`、`csilk_ctx_ref`/`unref`、`csilk_dispatch_try`、`csilk_json_replace_object`），使外移包与全部 T2 `supported` 模块对 `src/internal/` 私有头引用降为 **0**（`t2_allowed_internal = {}`）。
- [x] 将 `csv`、`vector`、`raft`、`grpc`、`permission`、`http3`（经 `include/csilk/core/h3_spi.h` 零 ABI 扩展点）、`ai`、`workflow`、`mcp`、`wasm` 与历史 `python` 封装移出主仓构建，迁入 `contrib/` 独立 CMake 子项目；`libcsilk.so` `SOVERSION 4` 稳定导出符号由 `845` 降至 `613`（门禁上限 `<= 620`），`cmake/modules.manifest` 可选模块由 `12` 减至 `3`。

### 阶段 4 — 长期护栏

- [x] 将 `AGENTS.md` 的模块边界规则全部脚本化（`check_sync_primitives.sh`、`check_abi_compatibility.sh`、`check_module_manifest.sh`、`check_tier_gates.sh`、`check_docs_paths.py`、`check_version_sync.sh`）。
- [x] 执行收紧后的 `SOVERSION 4` 符号门禁（`check_tier_gates.sh` 全局上限 `<= 620`，`cmake/abi_baseline_symbols.txt` 冻结 `613` 个符号）与 T1 Web Core 符号上限（`<= 510`，当前 `505`）。
- [x] 将仓内 `contrib/` 扩展划分为明确维护分级（Active Web/Protocol：`http3`/`grpc`/`permission`；Maintenance AI/Agent/Consensus：`ai`/`workflow`/`mcp`/`vector`/`raft`；Experimental：`wasm`；Retired/Deprecated：`csv`/`python`），支持 `./contrib/build_all.sh --web-only` 仅构建 Web 扩展。
- [x] Core `ldd` 零 sqlite/curl（Stable `ldd` 零 curl）、Core/Stable/Contrib CI 校验、文档路径与版本零漂移。

---

## 4. 不在范围内

- **Windows 多 Worker / Linux 专属 I/O**：Windows 已支持基于 libuv IOCP 的单 Worker 运行与全套测试（`MSYS2 UCRT64` 与 `clang-cl` + `vcpkg`）；Windows 多 Worker `SO_REUSEPORT`、`io_uring` 与 `AF_XDP` 不在规划内。
- **Apple Clang / 纯 MSVC cl.exe**：不支持（C23 支持需 Clang 19+ / `clang-cl` 或 GCC 13+）。

---

## 5. 相关文档

- [ABI 报告](ABI_REPORT.md) — 不透明句柄 / 3 层 ABI 架构。
- [SOVERSION 4 公开符号审查](ABI_SYMBOL_REVIEW.md) — 外移候选清单与基线收敛记录。
- `docs/zh-CN/architecture/csilk-codebase-deep-dive-report.md` — 模块深度剖析。
- `SECURITY_ANALYSIS.md` — 漏洞审计快照。
- `README.md` — 公开特性与包清单。
