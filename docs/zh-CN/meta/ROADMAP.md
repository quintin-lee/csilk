# csilk 演进路线图 (v1.5.0 → v2.0)

> **当前版本**: `1.5.0` | **SOVERSION**: `3` | **状态**: SOVERSION 3 预外移收敛与护栏已随 v1.5.0 发布，v2.0（SOVERSION 4）规划中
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
| 构建布局 | 4 层 Web Core（`base`、`runtime`、`http`、`app`）+ 12 个可选领域模块 |
| 模块单源清单 | `cmake/modules.manifest`（由 `cmake/manifest.cmake` 解析） |
| 默认构建 | `CSILK_BUILD_STABLE=OFF` — 仅 T1 Web Core，对 `sqlite3` / `libcurl` 零依赖 |
| Stable / Experimental | `CSILK_BUILD_STABLE=ON` 启用 10 个 T2 `supported` 模块；`CSILK_BUILD_EXPERIMENTAL=ON` 启用 T3 `HTTP3` + `WASM`（保留 `CSILK_BUILD_FULL` 弃用别名） |
| 测试 | Core-Only 160+、Stable 265+（`ctest` 100% 通过；由 `scripts/check_tier_gates.sh` 分层校验） |
| ABI | SOVERSION 3，845 个稳定导出符号 + 1 个 `TEST_OOM` 变体钩子（已清理 46 个未声明内部泄漏符号，并新增 11 个公开插件 SPI 符号，见 [公开符号审查](ABI_SYMBOL_REVIEW.md)） |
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

### v1.4.0 架构收敛（已发布）

`v1.4.0` 汇总了 `v1.3.0` 标签之后的 26 个提交，覆盖结构性收敛与后续硬化：

- 可选模块集中到 `src/modules/`，公开头、测试与文档路径同步对齐。
- workflow 经 `obs_registry` 脱离 `csilk_app`；`csilk.h` 按模块条件包含；移除遗留转发头与兼容目标别名。
- 服务端扩展槽统一（`_csilk_server_set_ext` / `ensure_ext` / `register_teardown`）。
- `curl_common.h`、`wal_common.*`、指针注册表统一；删除死 helper。
- `SOVERSION` 由 2 升至 3；CSV 拆为独立可选模块。
- io_uring `fs_event` 改为真实 `inotify`；logger free pool 修复 TSan ABA 竞态。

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
- [x] 解决 `CSILK_BUILD_FULL` 语义不一致：重命名为 `CSILK_BUILD_STABLE`（保留弃用兼容别名）并新增 `CSILK_BUILD_EXPERIMENTAL`，CI 扩为三变体（`core-minimal`、`stable`、`experimental`）。
- [x] 在 `cmake/modules.manifest` 中记录每个模块的 tier，并由 `check_module_manifest.sh` 强制校验。
- [x] 为 manifest 增加四个策略阈值列——`ext_runtime`、`api_budget`、`coupling_max`、`test_ratio_floor`——并由 `check_tier_gates.sh` 强制校验（实测值与预算比对，含漂移检测）。这使模块治理从人工审查转为量化门禁，并确认 AI/observability 的 include 循环已消除（`ai` 与 `observability` 的耦合度均为 0）。

### 阶段 2 — 软合并（不删除公开 API）

- [x] 将多处 WAL 实现收敛为单一 `_csilk_wal` 原语（`src/modules/common/wal.{h,c}`），MQ / Raft / Workflow 仅保留策略层。
- [x] 将 `obs_registry`、`service_locator`、`tool_registry` 统一为一套 name→vtable 扩展注册表（`src/base/ext_registry.c`）。
- [x] 审查"职责重叠"的中间件组，仅合并真正重复的代码。所列三组实际是互补关系而非重复：`csrf` / `security_headers` / `waf` 分别负责令牌校验 / 响应安全头 / 请求规则；`metrics` / `request_id` / `otlp_trace` 分别负责计数器 / UUID 日志关联 / W3C 分布式追踪；`auth` / `jwt` 分别是通用 Bearer 钩子与结构化校验器（`src/app/middleware/auth.c:22-26`）。删除其公开 API 只会移除不同功能而非消除重复。真正重复的代码已统一：`csrf.c` 与 `otlp_trace.c` 改用 `csilk_crypto_fill_random()`，不再各自实现熵源链，并移除了弱 `rand()` ID 回退。
- [x] 通过 `scripts/check_tier_gates.sh` 强制执行各 tier 最低测试数与覆盖率门禁，并将 `cmake/tooling.cmake` 与 `.github/workflows/coverage.yml` 全局门禁统一为 `74%`。

### 阶段 3 — 硬收敛（下一个 major，SOVERSION 4）

- [x] 外移前置解耦与弃用准备（保持 SOVERSION 3 兼容）：
  - 新增公开不透明插件 SPI（`include/csilk/core/plugin_spi.h`、`csilk_ctx_ref`/`unref`、`csilk_dispatch_try`），使候选外移模块（`ai`、`mcp`、`vector`、`workflow`、`wasm`、`mq/raft`）对 `src/internal/` 私有头引用降为 **0**，并由 `scripts/check_tier_gates.sh` 强制门禁（同步覆盖 `csv`/`grpc`/`permission`，其余 `db`/`mq`/`observability` 仅允许白名单内的宿主机 SPI 桥接头）。
  - 在 `tests/cmake/test_package.cmake` 验证 `vector`、`ai`、`raft`、`workflow` 与 `mcp` 可基于 Core-Only 安装前缀独立完成仓外构建与冒烟运行。
  - 收紧 `cmake/modules.manifest` 剩余松弛预算至实测水位，并为拟在 SOVERSION 4 外移/退场的模块补充 `CSILK_DEPRECATED` 与 Python `DeprecationWarning` 弃用提示。
- [ ] 将低价值密度域移出主仓，改为通过 `plugin_spi.h` / `ext_registry` 挂载的独立插件仓：AI/Workflow/MCP/Vector、Raft 共识。
- [ ] T3 与薄弱模块（HTTP/3、WASM、gRPC 转码、CSV、permission）二选一：补齐真实 CI 与真实测试，或移除公开头与安装目标。
- [ ] 目标：公开 API 从约 970 个声明压缩到 400–500；Full 构建从 12 个模块压缩到 5–6 个。

> **ABI 窗口**：SOVERSION 3 基线尚未随正式版本发布，现在删除公开符号的代价最低；
> 一旦 SOVERSION 3 发布，硬收敛必须升到 SOVERSION 4。

### 阶段 4 — 长期护栏

- [x] 将 `AGENTS.md` 的模块边界规则全部脚本化（`check_sync_primitives.sh`、`check_abi_compatibility.sh`、`check_module_manifest.sh`、`check_tier_gates.sh`、`check_docs_paths.py`、`check_version_sync.sh` —— 含 T2 `internal/` 白名单、`wasm` 零 `internal/`、`llhttp`/`nghttp2` 下层隔离及 T1/T2 单文件 960 / 1100 行上限）。
- [x] 冻结导出符号数量（`check_tier_gates.sh` 强制上限 `<= 845` + `check_abi_compatibility.sh` 双向校验）：新增必须伴随已提交的基线更新。
- [ ] 完成定义：Core `ldd` 零 sqlite/curl、Core/Full/实验变体 CI 全绿、文档路径与版本零漂移、公开符号只减不增。

---

## 4. 不在范围内

- **Windows**：需 IOCP（替代 io_uring）、NDIS/WFP（替代 AF_XDP）与 pthread barrier shim，暂不规划。
- **musl/Alpine**：未测试。
- **Apple Clang / MSVC**：不支持（缺少 C23 `constexpr` 与 POSIX API）。

---

## 5. 相关文档

- [ABI 报告](ABI_REPORT.md) — 不透明句柄 / 3 层 ABI 架构。
- [SOVERSION 3 公开符号审查](ABI_SYMBOL_REVIEW.md) — 外移候选清单与泄漏符号清理。
- `docs/zh-CN/architecture/csilk-codebase-deep-dive-report.md` — 模块深度剖析。
- `SECURITY_ANALYSIS.md` — 漏洞审计快照。
- `README.md` — 公开特性与包清单。
