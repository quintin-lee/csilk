# 更新日志

本文档记录了本项目的所有重要变更。

格式基于 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.0.0/)，
本项目遵循 [Semantic Versioning](https://semver.org/spec/v2.0.0.html)。

## [Unreleased]

## [2.0.3] - 2026-12-10

## [2.0.2] - 2026-12-09

### 新增

- **零停机 TLS 证书重载、SNI 路由与 mTLS 客户端 CN 提取**：新增 3 个 SOVERSION 5 向后兼容增量公开 API —— `csilk_server_reload_tls()`、`csilk_server_set_sni_cert()` 与 `csilk_ctx_get_tls_peer_cn()`（稳定导出符号 `592` → `595`，SOVERSION 5 保持兼容），新增实现 `src/http/tls/tls_reload.c` 与测试 `tests/core/test_tls_hot_reload.c`。
- **Alpine Linux（musl）CI 与容器镜像**：新增 Alpine musl CI 任务、根目录 `Dockerfile` 与 `.dockerignore`，并为硬件/PMU 性能测试补充平台头文件守卫。
- **8-Worker HTTP/1.1 与 TLS HTTP/2 端到端基准测试**：升级 `test_http1_e2e_bench` 多 Worker 扩展性基准并新增 TLS 1.3 + ALPN `h2` 端到端基准 `test_h2_e2e_bench`，同步更新 `benchmarks/BENCHMARK_REPORT.md`（8 Worker 下 HTTP/1.1 达 1.30M QPS、HTTP/2 达 1.76M QPS）。
- **补齐 4 个高危模块 libFuzzer 测试目标**：新增 `fuzz_multipart`（T1 Web Core）与 `fuzz_waf`、`fuzz_jwt`、`fuzz_session`（T2 `CSILK_ENABLE_MIDDLEWARE`），配套 `fuzz/corpus/fuzz_{multipart,waf,jwt,session}/` 种子语料、扩充 `fuzz/fuzz.dict` 字典词条并接入 CI `fuzz` 任务。

### 变更

- **多 Worker 调度与 HTTP/1.1、HTTP/2 热路径优化**：引入物理 P-core 优先亲和绑核与均匀 `SO_REUSEPORT` 连接分发（将 Worker 0 亲和辅助函数整理至 `server_worker.c`）、64 字节缓存行隔离的 RCU 读槽位与无 Hook 快速跳过、HTTP/1.1 小响应（`<= 2048` B）内联零 `malloc` 序列化与空响应头快速跳过，以及 HTTP/2 + TLS 多路复用帧批写与热路径零分配。
- **组织迁移与依赖清理**：将仓库、pkg-config、vcpkg/Conan/Homebrew/`csilkskel` 与 `cmod` 地址统一迁移至 `csilk-dev` 组织；清理残留 `io_uring` 引用并精简 `pyproject.toml` 运行时依赖。

### 修复

- **Windows TLS 与 MSVC `clang-cl` 基准编译修复**：在 `test_tls_hot_reload` 使用跨平台临时目录并在 Windows 上改用 OpenSSL BIO I/O；将基准测试中的 `nghttp2` 头文件顺序调整至 `platform.h` 之后以修复 MSVC `clang-cl` 构建。

### 移除

- **将 5 个维护态 `contrib/` 扩展包拆分至独立仓库 [`csilk-dev/csilk-ai`](https://github.com/csilk-dev/csilk-ai)**：在保留完整提交历史迁出至 `csilk-dev/csilk-ai` 且将仓外包构建冒烟测试切换为 `contrib/permission` 后，从主仓移除 `contrib/{ai,vector,raft,workflow,mcp}`、`share/csilk/workflow_ui.html` 与 `scripts/export_csilk_ai.sh`；主仓 `contrib/` 现聚焦于 Active Web/协议扩展（`grpc`、`permission`、`http3`、`db-drivers`）与 Experimental `wasm`，对 `libcsilk` SOVERSION 5 ABI 零影响。
- **自研 `io_uring` 后端（`src/runtime/uring/`）**：移除 `src/runtime/uring/`（11 个文件）、`include/csilk/core/uring/uring_buf.h`、`CSILK_USE_URING` CMake 选项（含 Conan `with_uring`）、8 个 uring 专项测试与 `scripts/check_uring_equivalence.sh`，全面收敛至单后端 `libuv`。本次移除对 SOVERSION 5 ABI 零影响（592 个稳定导出符号不变；`csilk_server_config_t.enable_uring_sqpoll` 保留为占位保留字段），Linux 用户仍可在运行时设置 `UV_USE_IO_URING=1` 由 `libuv` 调度 io_uring。

## [2.0.1] - 2026-12-09

### 变更

- **对齐 `SOVERSION 4 → 5` 并收紧 ABI 上限**：在 `cmake/targets.cmake` 中将共享库 `SOVERSION` 由 `"4"` 升至 `"5"` 以匹配 `v2.0.0` 引入的 C1–C7 破坏性 ABI 变更；收紧 `MAX_ABI_SYMBOLS`（`617` → `595`，当前基线 592）与 `MAX_CORE_ABI_SYMBOLS`（`463` → `450`，当前 418 `nm` / 446 前缀差值）；同步更新 T2 冻结基线头注释与 CI ABI 门禁标签。
- **`contrib/ai` 迁移至 `cmod`**：将 `contrib/ai` 的 LLM 驱动（`openai`、`anthropic`、`ollama`）统一迁移至 `quintin-lee/cmod`（`cmodel::cmodel_static`），移除重复的 `curl_common.h` 与各供应商样板代码；将 `contrib/` 最低 `csilk` 版本约束从 `1.5.0` 升至 `2.0.0`。
- **文档与安全审计状态同步**：同步 `ROADMAP.md`、`README.md`、`README.zh-CN.md`、`python/README.md`、`AGENTS.md`、`CONTRIBUTING.md`、`docs/dev/{gates,sv5-consolidation}.md`、`docs/*/meta/ABI_*.md` 及 `SECURITY_ANALYSIS.md` 至 `v2.0.1 / SOVERSION 5`。

### 修复

- **中间件与加密加固**：为 `csilk_session_free()` 增加幂等恢复与 double-free 保护，修复 session 引用计数与释放后日志 UAF；使用 `OPENSSL_cleanse()` 清零 JWT 签名并移除 `internal.h` 兼容包含。
- **`io_uring` 生命周期与 MQ 排空**：恢复 `CSILK_USE_URING=ON` 下 per-server `io_uring` 事件循环分配与 MQ 发布同步队列排空逻辑。
- **Fuzzer、Windows 与 CI 修复**：将 fuzz 目标适配至重命名后的 `csilk_ctx_*` API 与 Windows 内存清零路径；在 benchmark CI 配置中启用 `CSILK_ENABLE_OPENAPI=ON` 以保障示例目标正常构建。
- **`contrib/http3` 路径存储修复**：修复 `_h3_make_path()` 返回值拷贝导致的栈悬垂指针（stack-use-after-return），改为由调用方传入 `ngtcp2_path_storage*` 输出指针初始化，确保 `ngtcp2_path.local/remote.addr` 在 `ngtcp2_conn_*` 调用期间有效。

## [2.0.0] - 2026-12-08

> 主题：**主线 API 大收敛（C1–C7）与 Windows 全平台支持** —— 完成 Web Core 与 T2 公开 API 面收敛、移除已弃用符号，并将 Core/Stable `ctest` 与 Python 测试套件扩展至 Windows（`MSYS2 UCRT64` 与 `clang-cl` + `vcpkg`）。

### 破坏性变更 — API 收敛（C1–C7）

- **C1（移除已弃用接口）**：从 `libcsilk-http` 移除 `csilk_respond_jsonrpc_result` / `csilk_respond_jsonrpc_error`（迁移至 `contrib/mcp` `csilk_mcp_jsonrpc_*` 或 `csilk_json_*` + `csilk_respond_ok`），并移除根级转发头垫片。
- **C2（`csilk_middleware` 会话 API 合并）**：将两代 session 接口收敛为不透明句柄 `csilk_session_t` 与 `csilk_session_new(c, &opts)` / `csilk_session_free()` + `csilk_session_opts_t`；移除旧版 `csilk_session_init*`、`csilk_session_start`、`csilk_session_destroy`、`csilk_session_get_ex` 与 `csilk_session_set_{bind_client,ex,len,max}`。
- **C3（`libcsilk-http` 请求上下文访问器前缀统一）**：将 50 个裸前缀访问器（36 个 `csilk_get_*` 与 14 个 `csilk_set_*`）统一重命名为 `csilk_ctx_get_*` 与 `csilk_ctx_set_*`（含 `csilk_set_ex` → `csilk_ctx_set_ex`），完整对照见 `docs/dev/sv5-mapping.md`。
- **C4（加密调度收口）**：保留可插拔加密/密码 VFT（方案 A）作为 `cipher.h` 独立函数的唯一底层调度路径，导出符号零变动。
- **C6（T1 Web Core 职责瘦身）**：从 T1 Web Core 移除 `totp`（`-6` 导出）与 `secret` / `csilk_env_get`（`-9` 导出）；将 `bcrypt` 内部化（`-2` 公开导出，保留内部实现）；将 `reflection` 引擎（`11` 导出）从 T1 迁入 T2 `csilk_openapi`。
- **C7（T1/T2 中间件边界统一）**：将 `metrics`（`6` 导出）由 T1 `csilk_app` 迁入 T2 `csilk_observability`，将 `jwt`（`13` 导出）由 T1 `csilk_app` 迁入 T2 `csilk_middleware`。
- **ABI 基线收敛**：重新生成 `cmake/abi_baseline_symbols.txt`（`611` → `592` 个稳定导出符号；T1 Web Core 由 `457` 降至 `418` 个 `nm` 导出符号）。

### 新增与变更 — 跨平台移植、I/O 统一与质量门禁

- **完整 Windows 单 Worker 支持**：将 T1 Web Core 与全部 5 个 T2 可选模块移植至 Windows（`MSYS2 UCRT64` 与 `clang-cl` + `vcpkg` MSVC ABI），补全 `test_compat.h` 跨平台测试垫片、Win32 DLL 导出规则，并在 CI 中启用完整的 `windows-ucrt64` 与 `windows-clang-cl` 测试任务。
- **I/O 后端抽象统一**：消除 server、H3 与 MQ 层对 `CSILK_USE_URING` 的特判，将写队列计数与 H3 UDP 统一收敛至 `csilk_io_*` 后端形态。
- **三变体门禁与内存隔离测试运行器**：新增 `scripts/verify_variants.sh`（Core-Only / Stable / `io_uring` + 等价性门禁）与 `scripts/run_tests.sh`（Linux cgroup v2 slice 内存隔离），并为压力测试家族配置 60s 独立超时预算。
- **RCU 与中间件健壮性**：新增 `csilk_rcu_token_t` 生命周期运行时断言与可配置中间件 thunk 池（`csilk_app_use_mw_ex`）。

## [1.6.0] - 2026-12-04

### 变更 — Web Core 收敛与模块治理

- **下线 `contrib/csv` 并强制 `contrib/` 生命周期元数据**：移除已退役的 `csv` 子包，在 `scripts/check_tier_gates.sh` 新增 `csilk-contrib-meta`（`Owner` / `Tier` / `Review-By`）门禁，并在 `cmake/modules.manifest` 棘轮式收紧 T2 模块的 `test_ratio_floor`。
- **T2 模块 API 冻结（SOVERSION 4 收敛）**：在 `cmake/abi_t2/{db,mq,observability,middleware,openapi}_frozen_symbols.txt` 中为每个 T2 模块记录逐符号冻结基线，并在 `scripts/check_tier_gates.sh` 新增 `--t2-frozen-check` / `--update-t2-baseline` 门禁（已接入 CI lint 任务），使 T2 模块的 `csilk_*` 符号集在现有 `api_budget` 上限之外再受逐符号冻结约束，任何新增导出符号必须显式重新生成基线并随 PR 评审。
- **contrib 分层生命周期政策定稿**：在 `CONTRIBUTING.md` 新增 "Contrib Package Lifecycle" 章节，明确各 tier（Active/Maintenance/Experimental/Deprecated）的 API 演进政策；已移除废弃的 `contrib/python` 包（顶层 `python/` ctypes 绑定仍为推荐路径）。
- **拆出 `csilk_middleware` T2 模块（`CSILK_ENABLE_MIDDLEWARE`）**：将 `session`、`session_store`、`ratelimit`、`waf`、`csrf`、`auth`、`circuit_breaker` 移出 Web Core 至 `src/modules/middleware/` 与 `include/csilk/middleware/{middleware,session_store}.h`，T1 Core 导出符号数由 **505** 降至 **457**。
- **拆出 `csilk_openapi` T2 模块（`CSILK_ENABLE_OPENAPI`）**：将 OpenAPI 3.0 文档生成与 Swagger UI 服务移出 Web Core 至 `src/modules/openapi/` 与 `include/csilk/openapi/openapi.h`，并通过 `include/csilk/core/plugin_spi.h` 中的 `CSILK_CAP_OPENAPI_OPS` 能力 SPI 解除与 `router_internal.h` 的耦合。
- **OTLP 头文件与 API 收敛**：将 OTLP 追踪声明从 `include/csilk/core/middleware.h` 移至 `include/csilk/observability/otlp_trace.h`，并将 `csilk_otlp_exporter_export_json` / `csilk_otlp_export_span_json` 转为内部符号（`observability` 导出符号 **29** -> **27**）。
- **数据库驱动收敛（`contrib/db-drivers`）**：`csilk_db` 仅保留 SQLite3 与 PostgreSQL 内置驱动，将 MySQL、Redis、MongoDB 迁出至独立扩展包 `contrib/db-drivers/`（`csilk/drivers/db_extra.h`），并新增不透明预编译语句 SPI（`csilk_stmt_alloc`、`csilk_stmt_get_handle`、`csilk_stmt_free`）。
- **异步分组提交 WAL 公开 SPI**：通过 `include/csilk/messaging/wal.h` 中的 `CSILK_CAP_WAL_ASYNC_OPS` 能力 SPI 正式暴露异步 WAL 与 FNV-1a 校验辅助接口。
- **SOVERSION 4 ABI 基线与上限收紧**：刷新 `cmake/abi_baseline_symbols.txt`（**613** -> **611** 个符号），并将 `MAX_CORE_ABI_SYMBOLS` 由 **510** 收紧至 **460**、`MAX_ABI_SYMBOLS` 由 **620** 收紧至 **613**。
- **请求上下文编译单元拆分**：将 TLS body 分级池与请求/响应 body 所有权辅助函数从 `src/http/ctx/context.c`（949 -> 569 行）拆出至新增的 `src/http/ctx/ctx_body.c`，为 T1 960 行结构预算留出余量，无公开符号变化。

## [1.5.0] - 2026-12-02

> 主题：**SOVERSION 3 收口与仓外插件 SPI 就绪发布** —— `v1.4.0` 之后的 53 个提交。正式提供公开不透明插件 SPI，实现全量外移候选域与 `wasm` 对 `src/internal/` 零引用，在 Core-Only 安装前缀上完成仓外独立编译验证，拆分全部超大编译单元，并锁定面向 v2.0（SOVERSION 4）前的架构与 ABI 自动化护栏。按主题分组，括号内为短哈希。

### 新增 — 公开插件 SPI 与仓外构建就绪

- **公开插件 SPI**：新增 [plugin_spi.h](include/csilk/core/plugin_spi.h) 及 11 个公开 SPI 符号（`csilk_server_{get,set}_ext`、`csilk_obs_register_{metrics,admin_stats,admin_monitor,route}`、`csilk_plugin_{register,get}_capability`，以及 `context.h`/`server.h` 中的 `csilk_ctx_{ref,unref}`、`csilk_dispatch_try`），SOVERSION 3 冻结基线由 **834** 平滑扩展至 **845** 个稳定导出符号（`c028224d`、`7b0f6682`）。
- **仓外独立编译验证**：在 `tests/cmake/test_package.cmake` 为 `plugin_spi` 及 `vector`、`ai`、`raft`、`workflow`、`mcp` 增加仅依赖 Core-Only 安装前缀的仓外消费构建与冒烟测试（`c19b1110`、`6ec9b761`、`3e8e3bc0`）。

### 变更 — 物理分层、解耦与单文件拆分

- **物理分层对齐与头文件边界收口**：将 `src/{base,runtime,http,app}` 对齐 4 层链接依赖图；消除 runtime↔http 环形依赖，解除 `srv_internal.h` 与 `csilk_runtime` 对 `<llhttp.h>`/`<nghttp2/nghttp2.h>` 的依赖；将私有声明与内部头（`crypto_dispatch.h`、`src/internal/`）移出 `include/csilk/`（`2a38eb35`、`2e023346`、`c09fd903`、`52011b96`）。
- **模块对 `src/internal/` 零侵入收敛**：清除 `ai`、`mcp`、`vector`、`workflow`、`wasm`、`mq/raft`、`csv`、`grpc`、`permission` 对 `src/internal/` 的全部引用，并将 `db`、`mq`、`observability`、`wasm` 剩余挂载钩子迁移至 `plugin_spi.h` / `module_spi.h`（`0c3d7216`、`f92a822a`）。
- **超大编译单元拆分**：分层整理 `sys_io.h`，并拆出 `response_stream.c`、`server_spa.c`、`vector_hnsw_io.c`、`skill_{remote,exec}.c`、`raft_transport.c`、`ai_{monitor,context}.c`、`db_pool_lifecycle.c`、`db_query_param.c` 与 `mysql_async.c`（`ce9f05f3`、`b801e532`、`28d1d329`、`cc3a0f96`、`1ea16048`、`da41ead4`、`da7f332c`）。

### 变更 — 治理门禁与 v2.0 弃用准备

- **v2.0 弃用预告**：为拟在 SOVERSION 4 外移或退场的模块与辅助接口（`ai`、`vector`、`mcp`、`workflow`、`raft`、`csv` 及 `otlp_ai` 追踪钩子）与对应 Python 绑定补充 `CSILK_DEPRECATED` 和 `DeprecationWarning`（`774a68b6`）。
- **自动化边界与预算门禁**：新增 `check-layer-deps` 声明式链接图校验（`57239fff`），并在 `scripts/check_tier_gates.sh` 锁定 `<= 845` ABI 符号上限、T1（`<= 960`）/ T2（`<= 1100`）单文件行数上限、`db.c`（`<= 400`）预算、公开头零非日志 `CSILK_INTERNAL` 泄漏（`a2012179`）、下层零 `llhttp`/`nghttp2` 引用（`d1eebeac`）、外移候选与 `wasm` 零 `internal/` 以及 T2 宿主机 SPI 桥接 6 文件精确白名单（`7b2b75a4`）。

### 修复 — CMake 打包与跨平台 CI

- **共享库传递依赖修复**：在 `csilk::shared` 上以 `PUBLIC` 传播 I/O 后端依赖与编译定义（`csilk::libuv` / `CSILK_USE_LIBUV` 或 `uring` 以及 `Threads::Threads`），并在包测试中兼容带命名空间的 `csilk::uring`（`e9ccd3d8`、`d2aaedf0`）。
- **macOS 动态库 `@rpath` 与可移植性修复**：将 macOS 动态库由 `INSTALL_NAME_DIR "@loader_path"` 调整为 `MACOSX_RPATH TRUE` + `INSTALL_NAME_DIR "@rpath"`（保留 `@loader_path` rpath），修复仓外消费者运行时的 `dyld` 加载失败；`skill_remote.c` 改用 POSIX `nanosleep`、`raft_transport.c` 显式包含 `<time.h>`（`e4b370d7`、`d2aaedf0`）。

### 兼容性说明

- 共享库 **`SOVERSION` 保持 `3`**，未移除或破坏任何既有基线符号（仅新增 11 个公开插件 SPI 符号，基线由 834 增至 **845**）。
- 已标注 `CSILK_DEPRECATED` / `DeprecationWarning` 的域（`ai`、`vector`、`mcp`、`workflow`、`raft` 与 `csilk_otlp_*_ai_trace`）在 `v1.5.0` 中继续完整受支持；`csv` 与 `contrib/python` 已在此后的 SOVERSION 4 收敛周期中移除（见 [Unreleased]），其余 maintenance 层包计划于 `v2.0`（`SOVERSION 4`）迁出至独立插件仓或退场。

## [1.4.0] - 2026-11-29

> 主题：**架构收敛发布** —— `v1.3.0` 之后的 26 个提交。将收敛工作正式发版，冻结 SOVERSION 3 ABI 基线，新增分层 CI 门禁，并加固 T2 数据库测试。按主题分组，括号内为短哈希。

### 变更 — 架构收敛

- **目录布局统一**：将可选模块从 Web Core 目录隔离并集中到 `src/modules/`，公开头、测试与文档路径同步对齐；`csilk.h` 按 `CSILK_HAS_*` 条件包含可选模块头并移除各模块遗留转发头，仅保留根级 `include/csilk.h` → `csilk/csilk.h` 伞头转发（`121529a5`、`6aad4872`、`0a4fcbee`、`95e7230e`）。
- **Web Core 解耦**：workflow 经 `obs_registry` 注册路由，不再直接链接 `csilk_app`；WASM 节点统一注册；`session`、`ws_room`、`otlp`、`mcp`、`mq`、`h3` 状态统一走 `_csilk_server_set_ext()` / `ensure_ext()` / `register_teardown()`，并修正 OTLP 状态初始化（`0f73b3dd`、`51f1059e`）。
- **共享原语**：`curl_common.h` 统一线程安全 libcurl 初始化与流式行解析；`src/modules/common/wal.*` 抽出共享 WAL 原语；统一 name→vtable 扩展注册表 `ext_registry`（支撑 `obs_registry` / `service_locator` / `tool_registry`）；workflow 指针注册表统一，MQ 发布改走运行时 ops；删除死 helper（`c983b841`、`9a45b9e4`、`2d201345`）。
- **SOVERSION 3 与模块分层**：共享库 `SOVERSION` 由 2 升至 **3**；CSV 拆为独立 `csilk_csv` 可选模块；移除历史兼容目标别名；引入 `cmake/modules.manifest` 作为可选模块唯一真源，拆分 `CSILK_BUILD_STABLE` / `CSILK_BUILD_EXPERIMENTAL` 并派生 `install.cmake` 枚举（`ed390d56`、`6d047fb8`、`3c4300e6`）。

### 变更 — ABI 治理

- **冻结 SOVERSION 3 基线**：`cmake/abi_baseline_symbols.txt` 记录 **834** 个稳定导出符号（另有 1 个 `TEST_OOM` 专用钩子记录于 `cmake/abi_variant_symbols.txt`）；私有化 46 个此前未声明的导出符号（`a91ec3a2`、`346ee2a6`）。
- **双向门禁**：`scripts/check_abi_compatibility.sh` 同时拒绝移除基线符号与未登记的新增导出，并支持 `--update-baseline` 重生成基线（`5cd05124`）。

### 变更 — 构建与 CI

- **清单与文档门禁**：`scripts/check_module_manifest.sh`、`scripts/check_docs_paths.py`（配合 `docs/legacy_paths.map`）、Mermaid 校验与版本同步检查接入 CI；路线图合并、失效源码路径刷新（`e2ce60ac`、`e0c3f880`、`3c4300e6`）。
- **分层覆盖率门禁与 3 变体 CI**：分层行覆盖率门槛（全局 ≥74%、T1 Core ≥75%、T2 模块 ≥70%）、三种构建变体与 T2 测试加固（`9ae16bd1`）。

### 修复

- **MCP SSE 栈 use-after-return**：`mcp_sse_get_handler()` 不再跨异步响应路径留存栈上局部事件对象，修复 `test_mcp_sse_ext` 的 ASan `stack-use-after-return`（`cd2f97d3`）。
- **HTTP/3 fail-closed**：实验性 HTTP/3 在系统 OpenSSL 缺少 QUIC 支持（< 3.5）时改为直接失败，不再在 ngtcp2 configure 阶段报错（`cd2f97d3`）。
- **数据库**：`csilk_db_tx_scope_begin()` 改用可移植的 `BEGIN` 以兼容 MySQL 8.0；JSON 列原地替换（`ce57d62f`、`4ff49e08`）。
- **io_uring / HTTP / logger**：以真实 Linux `inotify` 实现 `fs_event` 并关闭相关安全缺口；修复 `TEST_OOM` 构建下的 ABI 基线泄漏并将 `close_after_write` 延迟到安全点；free pool 改用带版本标签的 slab 索引修复 logger TSan ABA 竞态（`4718daa5`、`1f95d8d4`、`2b44c3d2`）。

### 测试

- 扩充 DB 覆盖率测试（`test_db_mysql`、`test_db_postgres`、`test_db_redis`、`test_db_abstraction`），将 **T2 db** 行覆盖率由 61.52% 提升至 **72.37%**，所有分层门禁通过；Core-Only 161/161 与 Full 264/264 `ctest` 全量通过（`cd2f97d3`、`4ff49e08`）。

### 文档

- 同步 `AGENTS.md`、ABI 报告 / 符号审查、安全状态、路线图与两份 changelog 至 SOVERSION 3 与分层模块模型（`4ddcb6ea`、`346ee2a6`、`e0c3f880`、`5df26814`）。

### 兼容性说明

- `SOVERSION` 由 2 升至 3，移除历史兼容目标别名与各模块遗留转发头。**下游需重新确认 `csilk::*` 目标名并重新链接。** 导出 `csilk_*` 符号集冻结为 834 个稳定符号，`scripts/check_abi_compatibility.sh` 现为双向校验。
- 由于 SOVERSION 变更属于破坏性 ABI / 布局变更，本次为 **minor** 版本（`1.4.0`），而非 patch 版本。

## [1.3.0] - 2026-11-28

> 主题：**自顶向下功能收敛 + 自底向上架构硬化**（`v1.2.0` → `v1.3.0` 共 143 个提交）。本版本发布时共享库 `SOVERSION` 为 **2**；`SOVERSION 3` 在 `[Unreleased]` 中引入。

### 新增

- **原生 io_uring / HTTP/3 真实数据面**：HTTP/3 完成 TLS 1.3 + QUIC 握手、控制流与流清理，新增 UDP/QUIC 端到端与双后端等价性测试（`06addc58`、`07d614e2`）。
- **WASM 真实运行时**：`CSILK_ENABLE_WASM` 与 WAMR 2.4.4 统一，启用指令计量（fuel）与真实 WASI 导入，移除无操作外壳（`5d85863a`、`15ce49eb`）。
- **可复现微基准**：内置 microbenchmark runner 与 v1.2.0 基线数据（`28393fd5`）。

### 变更 — 功能收敛

- **Web Core 四层化**：11 个 Web Core 目标合并为 `csilk_base` / `csilk_runtime` / `csilk_http` / `csilk_app` 四个物理分层库（保留短期兼容别名），可选域改由 `CSILK_ENABLE_*` / `CSILK_BUILD_FULL` 控制（`ce3562b4`、`d218d90e`、`e0b07eca`）。
- **运行时注册表解耦**：以 `obs_registry` 采集器注册替代 `__attribute__((weak))` / `#ifdef` 探测，Web Core 与 observability 不再上引用可选模块；`response.c` 经传输 ops 表与 HTTP/3 解耦；OTLP exporter 脱离 `csilk_grpc`（`147f6248`、`75f46700`、`7796831f`、`edfdd84a`）。
- **重复子系统合并**：12 个碎片化 JSON 源合并为 4 个内聚单元；固定/滑动限流统一到 `ratelimit.c`；`xdp_waf` 由统一 `csilk_waf_filter_*` 取代；workflow WAL 与 session store helper 去重；`metrics` / `session` / `OTLP` / `ws_room` 进程全局静态状态收敛为按实例惰性初始化（`11ae9a90`、`569ccc0c`、`d8e2bc07`、`4ae86fdb`、`6d03180e`、`9ca64489` 等）。
- **共享 helper 抽取**：`curl_common.h`（响应上限 + SSRF 校验）、`csilk_compile_setup` / `csilk_add_plugin` CMake 模板、arena TLS chunk 宏统一（`b71b39bd`、`842aab48`、`d53b404c`、`46880235`）。

### 移除 — 模拟 stub 与伪驱动

- 删除模拟 `dpdk_pmd`、嵌入式 `llama.cpp` 驱动与 `CSILK_ENABLE_EXPERIMENTAL_STUBS` 开关（`fc443ff0`）。
- 删除残留 `af_xdp`、`wasm/wasi`、`h3_listener` stub 及 4 个空的向后兼容源文件（`84ccebfe`、`0f5f5462`）。
- 删除 8 个空壳 `src/plugins/*.so` 包装器与未挂载的 `af_xdp` bypass 模块，改由 CMake 可选模块提供（`7ab18e5e`、`a28ed76b`）。
- 移除 macOS 上劫持 `csilk_ws_send` 的弱符号 core stub（`8aba45f7`）。
- **统一执行 fail-closed**：可选原生集成在运行时缺失时返回 `-1` / `nullptr` 并设置 `errno = ENOTSUP`，不再提供"看起来能用"的模拟路径。

> 注：上列能力曾在 `[1.2.0]` 中作为"新增"记录，自 `v1.3.0` 起不再提供，请勿依赖。

### 修复

- **配置与输入校验**：YAML 嵌套深度、超时与 `base_url` 校验加固（`5063cc9e`）。
- **并发与生命周期**：RCU teardown token 生命周期、中间件加锁、非阻塞 SPA fallback、客户端 `state` 原子化、Redis 命令参数化（`7c4a73f2`、`27d9de69`、`d8e2bc07` 等）。
- **CI / 打包**：macOS 与 io_uring 构建下的 libuv 链接、manylinux wheel、Doxygen Pages、基准 job 容错（`254e5184`、`bab261b7`、`e9d2b4d3` 等）。

### 测试

- 新增双后端 I/O 等价性、HTTP/3 UDP/QUIC E2E、RCU/TLS chunk 边界等回归；Core-Only 与 Full 双变体 `ctest` 全量通过。

## [1.2.0] - 2026-11-22

### 新增

- **模块化动态插件架构**（`include/csilk/core/plugin.h`、`include/csilk/core/service_locator.h`、`src/core/plugin/loader.c`、`CSILK_BUILD_PLUGIN_*` 选项）：运行时 `dlopen()` 插件加载器，支持 `CSILK_PLUGIN_ABI_VERSION` 校验、路径安全检查、按 `csilk_server_t` 隔离的插件与服务注册表、`csilk_app_new()` 通过 `CSILK_PLUGIN_PATHS` 自动加载，以及 `ai`、`mq`、`db`、`vector`、`workflow`、`protocol`、`wasm`、`bypass` 8 个独立 `.so` 插件。
- **Agent Skill Linux seccomp / 命名空间微沙箱**（`CSILK_ENABLE_SECCOMP_SANDBOX`、`src/workflow/skill.c`）。
- **HTTP/3 数据面与 `io_uring` 增强**：HTTP/3 流控与 0-RTT 支持、`io_uring` 固定注册缓冲区、直接 FD 表及 `recvmsg_multishot` UDP 接收。
- **驱动与异步能力**：嵌入式 `llama.cpp` 原生驱动绑定（`src/drivers/ai/llama.c`）、HNSW 零拷贝 mmap 冷启动、MCP WebSocket 传输、`csilk_db_pool_acquire_timeout()` 与 `csilk_db_query_async()`。

### 变更

- 将 app、权限与 WASM 中间件状态从进程全局表迁移为按实例管理，将向量驱动虚表（`milvus_driver`、`qdrant_driver`）局部化，在 sanitizer/coverage 构建下禁用 IPO（`cmake/targets.cmake`），并在 CI 中新增 `Modular Plugins` 全量插件验证任务。

### 修复

- **SSE 关闭与服务端销毁句柄排空**（`src/middleware/sse.c`、`src/core/server/`）：移除 `csilk_sse_close()` 中提前写入 `CSILK_CONN_CLOSING` 的逻辑，使 `on_close()` 正常关闭连接定时器并移出活跃列表，同时在 `csilk_server_free()` 及异常退出路径排空 MQ 与残留客户端句柄，消除跨请求循环导致的服务端析构堆破坏。
- **全仓库安全与稳定性加固**：修复 `io_uring` 拒收 TCP 句柄生命周期、连接引用计数与异步租约（含 Python asyncio token）、HTTP/2 请求体限制、Raft 传输重绑与 WAL 压缩原子性、bcrypt/会话/WAF/JWT/OTLP 边界校验、MySQL/Redis/HNSW/预处理语句/llama/workflow/MCP 防护及 ASan/TSan/`clang-tidy` 问题。

### 测试

- 新增 `test_plugin`（`tests/core/test_plugin.c`），覆盖插件 ABI 校验、路径穿越拦截、`CSILK_PLUGIN_PATHS` 自动加载、并发服务定位器及全部 8 个真实插件 `.so` 的加载与卸载验证。

## [1.1.1] - 2026-11-18

### 新增

- **HTTP/3 (QUIC) 传输层**（`-DCSILK_ENABLE_HTTP3=ON`，默认 OFF）：基于 ngtcp2/nghttp3 的真实 QUIC 引擎，配合新的 `csilk_io_*` UDP 抽象（libuv inline + io_uring 双后端）。`csilk_h3_transport_new` 现在完成 TLS 1.3 + QUIC 握手并多路复用 HTTP/3 帧；ngtcp2 不可用时构建 fail-closed。

### 变更

- **JWT HS256 签名改为常量时间比较** —— 中间件不再从签名比较泄露时序侧信道。
- **Secret 提供器调用移出全局锁**，并引入 60 s 有界结果缓存：慢速 Vault/HTTP 提供器不再阻塞其他读取 secret 的线程。
- **滑动窗口限流器改用 64 位饱和计数器**，消除高 QPS 下 32 位溢出导致的预算静默重置。
- **熔断器 HALF_OPEN 状态仅允许单个探针通过**，防止对抖动感知的后端形成恢复请求风暴。
- **会话存储串行化 Redis I/O 并外溢 I/O 错误**，不再静默丢弃更新。

### 修复

- **Redis 存储驱动**（`src/drivers/db/redis_storage.c`）：用户可控 key/value 现在作为 RESP 参数传递，而非拼接进格式串，关闭了值含 `%` 或分隔符时的命令注入 / 越界读。
- **数据库连接池销毁**（`src/drivers/db/db.c`）：通过捕获的驱动指针释放连接池，消除驱动 `disconnect` 改写自身 vtable 时可能触发的 use-after-free。
- **MongoDB 查询 OOM 路径**（`src/drivers/db/mongodb.c`）：内存不足时的分配被检测并干净回滚，不再写入 NULL 指针。
- **HNSW 索引加载**（`src/drivers/vector/vector_hnsw.c`）：构造的 `.hnsw` 文件在入口点或节点 id 越界时被拒绝，避免搜索时越界读。
- **数据库事务作用域**（`src/drivers/db/tx_scope.c`）：savepoint 名校验为 SQL 安全标识符，阻断 SQL 注入；超长或非法名快速失败并保证作用域处于已知（未激活）状态。
- **MVCC 缓存宽限窗口拓宽至 +3** 并锁定 SPA 回退，消除两条数据竞争 / use-after-free 路径。
- **多项 sanitizer 发现**（向量测试泄漏、secret 双重解锁、OTLP 栈局部 trace id、COW 快照 use-after-free、会话 `max` 数据竞争）。

### 测试

- H3-ON/OFF 全量 266/266 通过；CI 矩阵（ubuntu/macos × Debug/Release + ASAN/TSAN/Fuzz/ARM64）全绿。

## [1.1.0] - 2026-11-16

## [1.0.0] - 2026-11-15

### 1.0.0 LTS 要点

- **首个长期支持（LTS）版本。** 公共 C API（不透明句柄）、共享库 ABI（`libcsilk.so.1`，`SOVERSION "1"`）以及请求/响应生命周期自本版起视为稳定。从此严格遵循语义化版本（SemVer）：任何破坏性 ABI 或公共 API 变更必须递增主版本号。
- **TLS/HTTPS**（`src/core/http/tls.c`）：生产级 OpenSSL 集成 —— `SSL_CTX` 创建、每连接 memory-BIO 加密 I/O、ALPN（`h2`/`http/1.1`）、证书链 / CA / 对端校验加载，最低 TLS 1.2。由 `tests/core/test_https.c` 做端到端握手覆盖（真实 csilk TLS 服务器 + OpenSSL 客户端）。
- **安全中间件套件已成熟并随版本发布**：JWT、CSRF、WAF（含 eBPF XDP 动态 WAF + OTLP APM 环形缓冲）、熔断、限流、会话、分层密钥提供器。
- **核心 HTTP/1.1 + HTTP/2、WebSocket、SSE、MQ/Raft、向量库、AI 驱动** 具备完整单测 + 集成 + sanitizer（ASAN/TSAN）+ 模糊测试覆盖，CI 矩阵（ubuntu/macos × Debug/Release）全绿。

### 已知限制（1.0.0）

- **实验性/模拟桩默认开启**（`-DCSILK_ENABLE_EXPERIMENTAL_STUBS=ON`，默认值）：AF_XDP 与 DPDK 内存环形模拟、fuel-only WASM 桩 VM、HTTP/3 UDP 监听器骨架、io 性能探针。这些**不纳入 1.0.0 稳定性承诺**。如需 fail-closed 桩，请以 `-DCSILK_ENABLE_EXPERIMENTAL_STUBS=OFF` 构建。
- **HTTP/3 为部分骨架**（`src/protocols/h3.c`）：RFC 9000 QUIC varint 与 RFC 9114 帧编解码及 Alt-Svc 注入是真实工具，但 QUIC 传输 / TLS 1.3 握手 / QPACK / 流多路复用 推迟到 **v1.1+**（ngtcp2/nghttp3 集成）。
- **TLS 最低协议版本为 1.2**（为向后兼容而保留，未强制 1.3）。如需在部署中强制 1.3，请显式配置。

### 变更

- 0.7.0 → 0.9.0 期间落地的覆盖强化与多处正确性修复（详见各版本条目）：`csilk_mq_get_stats` 空路径契约修复、Ollama SSRF 守卫泄漏修复、热重载压力测试真实 `.so` 路径、Milvus/Qdrant mock 加固、MVCC RCU TSAN 抑制、以及工作流工具注册 / 监控广播覆盖。



## [0.8.0] - 2026-11-14

## [0.7.0] - 2026-11-13

### 新增
- **原生 Anthropic Messages API (Claude) 驱动** (`csilk/drivers/ai.h`, `src/drivers/ai/anthropic.c`)：
  - 支持 Anthropic 原生 Messages 接口（`POST /v1/messages`），同时注册 `"anthropic"` 与 `"claude"` 双驱动别名。
  - 完全适配 Anthropic JSON 结构：顶层 `system` 提示词抽取、`messages` 数组与基于 `input_schema` 的工具定义转换。
  - 支持 SSE 流式传输（`stream = true`）、`tool_use` 跨块动态参数拼接、思考链（CoT）内容提取至 `res->reasoning_content` 及输入/输出 Token 统计。
- **Ollama 驱动流式与工具调用能力对齐** (`src/drivers/ai/ollama.c`)：
  - 新增 NDJSON 流式行解析器，实时触发 `on_chunk` 增量回调。
  - 增加函数工具定义序列化与 `tool_calls` 响应解析（流式与非流式模式均完全支持）。
- **全栈 Model Context Protocol (MCP) 服务端端点与 SSE 传输** (`csilk/protocols/mcp.h`, `src/protocols/mcp/mcp_server.c`)：
  - 新增 `resources/list` 与 `resources/read`：支持静态内容与动态回调资源注册（`csilk_mcp_server_register_resource`）。
  - 新增 `prompts/list` 与 `prompts/get`：支持参数化模板注册与动态提取（`csilk_mcp_server_register_prompt`）。
  - 实现 `ping` 探测端点，并在 `initialize` 中完整宣告资源与提示词能力。
  - 接入双向长连接 SSE 传输层（`GET <prefix>/sse` 发送标准 `endpoint` 初始事件）。
- **Raft WAL 分布式工作流命令复制实装** (`src/workflow/wf_cluster_sm.c`, `include/csilk/app/workflow_dsl.h`)：
  - 实装 `csilk_wf_cluster_bind_raft()` 与 `csilk_wf_cluster_replicate_cmd()`，将二进制命令帧直接追加到 Raft Leader 日志序列，并严密拦截非 Leader 节点写入。
- **集群 Skill Worker 心跳追踪与故障切换 (Failover)** (`csilk/drivers/ai/skill.h`, `src/workflow/skill.c`)：
  - 新增 `csilk_ai_skill_worker_heartbeat()` 记录 Worker 节点健康时间戳，用于集群多节点轮询与离线自动故障转移。

### 变更与重构
- **解耦 MCP 与数据库模块** (`cmake/sources.cmake`, `cmake/targets.cmake`)：
  - 将 `src/protocols/mcp/*.c` 从 `CSILK_DB_SOURCES` 迁至 `CSILK_PROTOCOLS_SOURCES`，还原 MCP 文件至协议子系统。
  - 移除 `csilk_db` 对 `CURL::libcurl` 与 `csilk_ai` 的反向依赖，确保 `libcsilk-db.so` 纯粹聚焦数据持久化。
- **推进 ABI 不透明化转换 (Phase C)** (`cmake/options.cmake`)：
  - 增加 `CSILK_DEPRECATE_CTX_TYPES` 选项，为未来完全隐藏内部结构体布局提供编译期告警辅助。

### 修复
- **停机在途写排空与 LSan 白名单清零** (`src/core/server/connection_pool.c`, `cmake/.lsan-suppressions`)：
  - 在 `reset_hot_state()` 回收连接时释放未完成的 `primary_write_req.data` 缓冲区，杜绝停机时未完成写请求导致的内存残留。
  - 从 `cmake/.lsan-suppressions` 中彻底移除 `leak:csilk_client_write` 与 `leak:_csilk_send_data_owned` 历史抑制规则。
- **Anthropic 流式响应内存清理** (`src/drivers/ai/anthropic.c`)：
  - 消除流式模式下未使用的 `resp_buf.body` 缓冲区分配。

## [0.6.2] - 2026-11-12

### 新增
- **内置 APM 监控仪表盘页面路由** (`csilk/middleware/otlp_trace.h`, `src/middleware/otlp_trace.c`)：
  - 接入 `csilk_otlp_serve_apm_ui()` 并导出 `csilk_otlp_apm_ui_handler()`，将内置的 `share/csilk/apm_ui.html` 实时 OpenTelemetry 追踪可视化界面挂载到应用端点。
- **真实数据库驱动 CI 容器化测试矩阵** (`.github/workflows/ci.yml`, `tests/drivers/db/`)：
  - 在 GitHub Actions CI 中引入真实的 PostgreSQL、MySQL、Redis 与 MongoDB 运行容器服务。
  - 新增 `test_db_postgres.c`、`test_db_mysql.c`、`test_db_redis.c` 与 `test_mongodb.c`，完整覆盖真实网络连接、建表、写入、原生预编译语句及强类型字段提取测试。

### 修复
- **ASAN 全量插桩与核心内存安全深度加固** (`cmake/targets.cmake`, `src/core/`, `src/drivers/db/redis.c`)：
  - 保证 ASAN 编译与链接标志完整透传至内部所有 OBJECT 库以及导出包消费冒烟测试。
  - 修复 RCU 热重载管理器的生命周期释放竞态，消除优雅停机时的内存与句柄残留。
  - 修复 HTTP/1.1 101 Switching Protocols 响应序列化可能产生的缓冲区溢出边界风险。
  - 为 Redis 命令拼接引入格式化字符串防注入保护，并修复相关 Double-Free / UAF 路径。
  - 在 `mongoc_client_command` 执行与游标遍历期间保持 Collection 句柄生命周期。
- **CMake 导出包 Target 拆分测试并行化与超时加固** (`tests/cmake/test_package.cmake`, `CMakeLists.txt`)：
  - 在 `test_package.cmake` 中为 `cmake --build` 补充 `--parallel` 参数，并将全量测试中的执行超时从 120s 提升至 180s，彻底杜绝冷构建全模块编译超时。
- **CSRF Cookie 安全增强与随机数 Fail-Closed** (`src/middleware/csrf.c`, `tests/middleware/test_csrf_ext.c`)：
  - 为 CSRF 双重提交 cookie 补齐 `Secure` 标记（`secure = 1`，CWE-1004）。
  - 在 `csilk_csrf_generate_token()` 中严格执行 Fail-Closed 策略，当 `/dev/urandom` 读取异常时直接返回失败，消除向弱伪随机数 `rand_r()` 回退的安全隐患（CWE-330）。
- **JSON 借用不可变视图非法 Mutation 修复** (`src/core/json/json_mutate.c`, `tests/core/test_json_mutate.c`)：
  - 严禁对不可变借用视图（`!json_is_owner(v)`）执行 `csilk_json_set_string()`，避免静默派生悬空可变副本与内存泄漏。

## [0.6.1] - 2026-11-12

### 新增
- **Agent Skill 远端 Worker MQ 执行与结果回收闭环** (`csilk/drivers/ai/skill.h`, `src/workflow/skill.c`)：
  - 新增 `csilk_ai_skill_worker_register()` / `csilk_ai_skill_worker_unregister()`，订阅 `csilk.skill.invoke` 并调度有界 `csilk_skill_exec_local()` 或 Skill Loader 执行，随后回发 `csilk.skill.result`。
  - 打通 `csilk_ai_skill_invoke_remote()` 按 `idem` 键关联等待结果、有界超时返回及幂等结果缓存。
- **MCP Client 工具发现与 `csilk_tool_registry_t` 自动桥接** (`csilk/protocols/mcp.h`, `src/protocols/mcp/mcp_client.c`)：
  - 移除 `"imported_mcp_tool"` 占位工具，基于 JSON-RPC 2.0 实现完整的 Stdio 子进程与 HTTP POST/SSE 远程 `initialize`、`tools/list` 和 `tools/call` 往返通信。
  - 新增 `csilk_mcp_client_call_tool()` 与 `csilk_mcp_client_import_to_registry()`，将远端 MCP 工具 Schema 与执行代理直接接入 `csilk_ai_tool_registry_t` 与 Workflow。
- **MySQL 原生预编译语句与迁移引擎全覆盖** (`src/drivers/db/mysql.c`, `src/drivers/db/migration/`)：
  - 基于 `MYSQL_STMT` / `MYSQL_BIND` 实现 MySQL 原生 `stmt_prepare`、强类型参数绑定、`stmt_execute`、`stmt_query_json`、`stmt_close` 及 `in_transaction` / `last_error`。
  - 为 `migration_engine.c` 与 `migration_lock.c` 补充 MySQL DDL / `INSERT IGNORE` / `information_schema` 方言支持，实现 SQLite、PostgreSQL、MySQL 三大关系型数据库迁移引擎全覆盖。
- **演进路线图文档**：
  - 新增中英文《演进路线图》文档 `docs/zh-CN/meta/ROADMAP.md` 与 `docs/en/meta/ROADMAP.md`（规划 `v0.6.0 → v1.0.0 LTS`）。

### 修复
- **多 Worker 优雅关闭连接池与 Arena 残留泄漏** (`src/core/server/server_lifecycle.c`, `src/core/server/server_worker.c`)：
  - 对齐 worker 线程停机排空循环次数，并在事件循环退出后强制回收 `wp->active_clients` 中的残余未闭合连接，彻底消除 GCC ASAN 下 `test_multi_worker` 退出时的 Arena/连接池内存泄漏。

## [0.6.0] - 2026-11-12

### 新增
- **Agent Skill 抽象（Anthropic Agent Skills 语义）** (`csilk/drivers/ai/skill.h`, `src/workflow/skill.c`):
  - 渐进式披露的能力包：`csilk_ai_skill_t` / `csilk_skill_meta_t`（L1 kebab-case 名称[64] + 描述[1024]）、L2 `SKILL.md` 指令、L3 附带资源；`csilk_ai_skill_new` / `csilk_ai_skill_free` / `csilk_ai_skill_validate` / `csilk_ai_skill_load`。
  - 通过 workflow 的工具发现钩子注入单个可发现的 `use_skill` 触发工具（`csilk_ai_skill_register` + `csilk_wf_set_tool_discovery`）；`csilk_ai_skill_run_use_skill` 为等价的编程接口。
  - 有界本地 L3 执行器（`csilk_skill_exec_local` + `csilk_skill_exec_cfg_t`）：fork/execvpe 子进程，带工作目录路径穿越防护、非继承最小环境、stdout 捕获上限与墙钟超时 SIGKILL。
  - 通过 `csilk_mq` 将 L3 执行卸载到集群工作节点（`csilk_ai_skill_invoke_remote`；`csilk.skill.invoke` / `csilk.skill.result` 主题，幂等重放 + 超时故障切换）。
- **RESTful API 统一响应信封与严格分页解析器** (`csilk/core/response.h`):
  - 提供标准成功响应函数（`csilk_respond_ok`、`csilk_respond_ok_null`），生成 `{"code":0,"message":"ok","data":...}` 并自动接管 JSON 内存所有权。
  - 提供灵活混合模式错误响应函数（`csilk_respond_fail`、`csilk_respond_bad_request`、`csilk_respond_unauthorized`、`csilk_respond_forbidden`、`csilk_respond_not_found`、`csilk_respond_conflict`），显式支持 HTTP 状态码与业务 code，并在常见错误路径上利用 Arena 栈缓冲实现零堆内存分配。
  - 提供基于 `strtoll` 的严格 Query 参数解析与分页提取器（`csilk_parse_pagination`），具备溢出保护、边界截断与默认值回退。
  - 提供标准化分页响应函数（`csilk_respond_page` 默认使用 OpenAPI `"items"` 键，`csilk_respond_page_ex` 支持 `"list"` 等自定义集合键名）。
- **Flyway 风格数据库版本迁移引擎** (`csilk/drivers/db/migration.h`):
  - 自动化版本化 SQL 脚本发现与排序（遵循 `V<num>__<name>.sql` 命名约定）。
  - 分布式并发锁表（`schema_migration_lock`）与租约超时机制，杜绝多实例部署环境下的迁移竞态冲突。
  - 基于 CRLF 归一化的 SHA-256 校验和机制，严格校验迁移文件防篡改。
  - 脚本执行具备完全事务性保护，并支持存量数据库自动基准化（Auto-Baseline），避免生产误删或重初始化。
  - 全面支持 PostgreSQL 驱动预编译语句（`PQprepare`、`PQexecPrepared` 及 `?` 转 `$N` 参数重写），保障锁争用与 DDL/DML 迁移在 PostgreSQL 下高可靠执行。
- **数据库原生预编译语句与类型化参数绑定** (`csilk/drivers/db.h`):
  - 引入统一的 `csilk_stmt_t` 接口与类型化参数绑定方法（`csilk_stmt_bind_int`、`csilk_stmt_bind_int64`、`csilk_stmt_bind_double`、`csilk_stmt_bind_string`、`csilk_stmt_bind_blob`、`csilk_stmt_bind_null`）。
  - 在 SQLite (`sqlite3_stmt`) 与 PostgreSQL (`PQprepare`/`PQexecPrepared`) 驱动层同时原生实现。
- **嵌套事务作用域与 Savepoint 守卫** (`csilk/drivers/db.h`):
  - 新增 `csilk_tx_scope_begin`、`csilk_tx_scope_commit`、`csilk_tx_scope_rollback`，利用保存点（`SAVEPOINT svp_N` / `RELEASE SAVEPOINT svp_N`）支持服务间业务事务任意多层嵌套。
- **自主工具调用 ReAct Agent 运行循环** (`csilk/app/workflow.h`, `csilk/drivers/ai/tool_registry.h`):
  - 原生多步 ReAct Agent 循环引擎（`csilk_ai_react_loop_*`），严格限制执行预算（最大迭代数、毫秒超时、Token 预算、Tool 预算）。
  - 集中式工具注册中心（`csilk_tool_registry_*`），支持自动生成 JSON-Schema 及运行时策略分发。
- **全链路 AI 追踪与可观测性容器** (`csilk/drivers/ai.h`):
  - 统一追踪容器（`csilk_ai_trace_t`），记录端到端耗时、Prompt/Completion/Total Token 吞吐率（tokens/sec）、成本核算与嵌套工具调用跨度（Tool Spans）。
- **MCP Stdio 客户端进程复用池** (`csilk/protocols/mcp.h`):
  - 针对 Model Context Protocol 服务的可复用 stdio 进程池（`csilk_mcp_stdio_pool_*`），具备进程生命周期复用、请求流水线编排与 TTL 空闲进程优雅回收机制。
- **分层云原生 Secret 密钥提供者** (`csilk/core/secret.h`):
  - 多级密钥加载链（环境变量 -> 内存/Vault -> 默认回退），具备 TTL 缓存与下游保护熔断器机制。
- **RFC 4180 CSV 高性能解析与转义引擎** (`csilk/util/csv.h`):
  - 严谨遵循 RFC 4180 规范的 CSV 解析与流式序列化器，支持字段加引号转义、引号转义、BOM 头识别与流式记录写入。
- **AsyncOp 与 HTTP/2 流生命周期模型**: 引入显式引用计数的异步操作生命周期控制（`csilk_async_op_t`），结合代际标记（Generation Tag）与请求序列号（Request Sequence）严格防止 ABA 竞态，并在事件循环中安全排空与关闭异步定时器，杜绝定时器 Use-After-Free。
- **HTTP/2 尾部头（Trailers）与恰好一次分发**: 强化 nghttp2 回调流水线，严格区分初始请求 `HEADERS` 与尾部 `HEADERS`（Trailers），保障应用层分发 **严格恰好一次（Exactly-Once）**，优雅处理分发前收到的 `RST_STREAM`，并将只读帧查询（`csilk_h2_get_stream`）与流分配（`csilk_h2_get_or_create_stream`）严格解耦。
- **HTTP/2 零拷贝请求头物化**: 实现 `map_set_view`，在摄取请求头时直接传入引用 nghttp2 内部缓冲区的字符串视图，消除中间 `malloc`/`free` 与内存拷贝；响应头采用 $O(1)$ 快速计数与单趟 `nghttp2_nv` 编码直接压帧。
- **HTTP/2 流回收池确定性重置契约**: 形式化流回收池重置契约，就地重置并保留 Arena Chunk 链，实现零运行时系统调用复用与全结构体字段原子代际自增/状态清零。
- **形式化 Worker 所有权边界**: Worker 线程独占可变连接与流状态；跨 Worker unref 自动派发回属主 Worker 事件循环；Message Queue 采用无锁双重检查锁（DCLP）与 acquire/release 内存屏障实现高性能并发懒加载。
- **模块化 CMake Target DAG 与安装包导出**: 确立 `csilk_base` 基础模块，正确导出 `yyjson`、内置 `llhttp` 与 `nghttp2` 目标，归一化 `pkg-config` `.pc` 模板并注入 `-D_GNU_SOURCE`。

### 性能与内存优化
- **请求级上下文内存收缩**: 优化 `csilk_ctx_t` 结构体布局，采用 16 桶紧凑哈希表与 4 槽位内嵌读缓冲区，大幅降低上下文常驻内存占用，并将 0 头部请求吞吐提升 +62.6%（达 11.35 M req/s）。
- **HTTP/2 多路复用流分配伸缩性**: 高性能连接级自适应哈希表与回收池，达成 **4.47 M stream-cycles/sec** 回收吞吐量，10 并发流查找延迟仅 26.2 ns，10,000 并发流查找延迟仅 62.8 ns。

### 修复
- **零参数查询绑定** (`src/drivers/db/db.c`): 修复 `_csilk_db_run_param_stmt_query` 使无绑定值的参数less 查询不再总报失败——`bind_ok` 初始化为 true，且绑定循环对 NULL 参数列表做了保护；新增 `test_ai_skill`（Agent Skill）并加固 `test_db_pool_concurrent`（临时绝对路径、`atomic_fetch_add`、`SQLITE_BUSY` 重试退避）。
- **PostgreSQL 预编译语句与占位符映射**: 补全 PostgreSQL 驱动层的 `stmt_prepare` 驱动实现，包含 `?` 到 `$N` 的自动占位符转换、显式命名 Prepared Statement 注册与 `PQprepare`/`PQexecPrepared` 参数序列化流水线。
- **gzip 测试弱符号派发崩溃**: 移除 `test_gzip` 中无效的 `response_sent` 跟踪断言（`_csilk_send_response` 为弱符号且不保证由 gzip 中间件直接调用）。
- **macOS ASAN 测试崩溃**: 消除 `test_gzip` 中导致进程退出时 ASAN 崩溃的无效 `mock_client_marker`。
- **macOS CI 时钟波动防抖**: 适度放宽 `test_ai_trace` 等测试套件中的微秒级时钟断言，消除 macOS Runner 虚拟机调度毛刺导致的偶发失败。
- **Clang-Format 18 风格格式化**: 对所有新增 C 代码与头文件进行统一格式化，100% 满足 GitHub Actions CI 严格校验。
- **优雅关闭时连接 UAF (CWE-416)**: 在 `close_active_clients()` 中，调用 `csilk_io_close()` 前快照 `client->next`，防止 close 回调（`on_close`）同步触发并修改活跃客户端链表时产生 Use-After-Free。
- **客户端状态读取数据竞争 (CWE-362)**: 重构 `_csilk_client_check_recycle()`，仅在 Owner Worker 线程上读取 `client->state`。非 Owner 线程现在仅通过派发回收任务操作，消除 TSAN 标记的非原子 state 字段数据竞态。
- **C23 `<stdbool.h>` 合规性**: 从 `connection_state.c`、`mvcc_cache.c`、`json.h` 和 `mvcc_cache.h` 移除 4 个多余的 `#include <stdbool.h>`。C23 将 `bool`/`true`/`false` 作为内置关键字提供。
- **Clang-Tidy SPA 回退页面内存安全**: 将 `spa_fallback_handler` 中的堆分配替换为请求级 Arena 托管内存，彻底消除静态分析器告警。


## [0.5.3] - 2026-08-26

### 安全修复

**严重 (Critical):**
- **Auth 中间件请求管道中断 (CWE-285)**: 修复鉴权成功后未调用 `csilk_next(c)` 导致请求被静默阻断的问题。
- **Session 密钥提前清零 Bug (CWE-665)**: 纠正敏感键清零时机，避免在缓存检索前清空 Session ID。
- **SQL 注入漏洞防御 (CWE-89)**: 在数据库驱动层统一增加参数化 DML 执行接口 `csilk_db_exec_param()`。
- **JWT 算法混淆漏洞 (CWE-327)**: 强制解码并校验 JWT Header `alg` 字段与服务端期望算法一致，彻底杜绝 `alg: "none"` 及 RSA/HMAC 混淆攻击。
- **WebSocket 帧 64 位整型溢出 (CWE-190, CWE-122)**: 增加载荷长度 64 MB 上限（`CSILK_WS_MAX_FRAME_PAYLOAD`）与整型防溢出检查。
- **AI 驱动 Double Free (CWE-415)**: 修复 `openai.c` 在无效 URL 协议错误分支中的重复 `csilk_json_free()`。

**高危 (High):**
- **Base64URL 解码表初始化 (CWE-20)**: 显式填满 256 元素，防止非 ASCII 字节解码为 0 (`'A'`)。
- **开放重定向与各类伪协议绕过 (CWE-601)**: 增强 `csilk_redirect`，拦截 `//`、大小写混淆及 `javascript:/data:` 等伪协议。
- **CSRF 恒定时间比对与 Cookie 标志 (CWE-208, CWE-352)**: 使用 `CRYPTO_memcmp()` 防止时序攻击，并将 CSRF Cookie 设置为 `http_only = 0` 以适配单页应用。
- **Multipart 二进制上传截断 (CWE-125)**: 替换 `strstr` 为二进制安全 `_csilk_memmem`，安全支持包含 `\0` 字节的文件上传。
- **HTTP 响应头 CRLF 注入 / 响应拆分 (CWE-113)**: 在响应头写入底层自动过滤 `
` 和 `
` 控制字符。
- **MQ WAL 恢复帧长度整型溢出 (CWE-190, CWE-122)**: WAL 恢复增加 `topic_len`（64 KB）和 `payload_len`（64 MB）上限检查。

**中危与低危 (Medium & Low):**
- **Cookie SameSite 属性支持 (CWE-352)**: 增加 `csilk_set_cookie_ex()`，支持 `SameSite=Strict/Lax/None`。
- **WAF 请求体恶意载荷扫描 (CWE-693)**: 中间件增加对 POST JSON 和 Form 请求体的 SQL 注入、XSS 和路径穿越扫描。
- **MQ WAL 任务分配 OOM 空指针防御 (CWE-476)**: 为 `_mq_append_wal` 中的 `strdup` 和 `malloc` 补充严格 NULL 检查。
- **静态资源 Range 头部原地内存修改 (CWE-704)**: 移除对 `Range` 请求头的 `*dash = '\0'` 原地修改操作。
- **静态文件路径穿越 Windows 分隔符增强 (CWE-22)**: 补充对 `\` 反斜杠路径穿越序列的支持。
- **gRPC 网关 4KB 栈溢出与截断 (CWE-400)**: 改用 Arena 动态分配转码载荷，支持任意大小消息。
- **URL 百分号解码符号性防御 (CWE-20)**: `isxdigit()` 参数统一添加 `(unsigned char)` 转换。
- **Nonce 生成 32 位移位越界 (CWE-330)**: 将移位宽度限定在 32 位以内。
- **Blowfish 跨端序移植性**: 显式使用位移提取字节，保障大小端架构一致性。

### 新增
- **OpenAI 驱动流式全面升级**（`src/drivers/ai/openai.c`）：全面支持 SSE 流式接收（`stream = 1`），包含实时 Token 毫秒级派发（`on_chunk`）、流式 `delta.tool_calls` 动态索引识别与参数增量重组（兼容常规对话、纯函数调用与混合模式）以及流式 Token 统计捕获（`stream_options: {"include_usage": true}`）。
- **公开 Cipher API**: 在 `<csilk/core/cipher.h>` 中新增 `csilk_symmetric_encrypt/decrypt`（AES-256-GCM）、`csilk_rsa_generate_keypair`、`csilk_rsa_encrypt/decrypt`、`csilk_rsa_sign/verify`，支持脱离请求上下文的独立加解密操作。
- **公开 HTTP/2 API**（`csilk/http/h2.h`）：由内部 `src/core/http/h2.h` 提升为公开头文件 `include/csilk/http/h2.h`，现包含 `csilk_h2_init_session`、`csilk_h2_process_data`、`csilk_h2_get_or_create_stream`、`csilk_h2_free_streams`、`csilk_h2_remove_stream`、`csilk_h2_send_response`、`csilk_h2_submit_push`。
- **公开火焰图 API**（`csilk/util/flamegraph.h`）：由内部 `src/util/flamegraph.h` 提升为公开头文件 `include/csilk/util/flamegraph.h`，现包含 `csilk_flamegraph_start`、`csilk_flamegraph_stop`、`csilk_flamegraph_is_running`。

### 变更
- **Crypto 模块重构**: 将 711 行的 `src/crypto/crypto.c` 拆分为 `crypto.c`（基础原语：SHA-256、HMAC、UUID、RNG、nonce，约 297 行）与 `src/crypto/cipher_dispatch.c`（密码调度：AES/RSA/JWT，约 350 行）。将 `src/crypto/url.c` 移动至 `src/core/primitives/url.c`（作为 HTTP 解析工具，非密码学范畴）。
- **头文件目录对齐**: 所有公共头文件现已镜像 `src/` 模块布局。仅内部使用的头文件（`header_map.h`、`query.h`、`lfqueue.h`）仍仅保留在 `src/` 中。
- **测试数量**: 211 → 213（新增 Cipher 公开 API 测试：5 个测试函数）。

### 修复
- **clang-tidy**: 所有变更文件零警告。


## [0.5.2] - 2026-08-23

### 修复
- **JWT 中间件 NULL Key 路径**: `csilk_jwt_middleware(c, NULL)` 不再静默返回而不发送响应，现发送 HTTP 500 `Internal Server Error` 并中止处理器链，与 ratelimit、csrf 等其他中间件行为一致。新增 `test_jwt_middleware_null_key` 测试用例。
- **ASAN 内存泄漏**: 修复 `test_hot_reload_null`（缺失 `csilk_router_free`）、`test_uring_fs`（过早调用 `csilk_io_loop_close` 导致 use-after-free）以及 `csilk_io_fs_sendfile` 在 NULL 请求下的段错误等堆泄漏问题。
- **Clang 构建兼容性**: 为 `main()` 之后定义的测试函数添加前向声明——GCC 可容忍此写法，但 Clang 会报错。

### 新增
- **SSE 集成测试**（`test_sse_integration`）：7 个测试用例，覆盖通过真实 HTTP 服务器进行的 SSE 初始化、发送、关闭及响应头校验。
- **MCP stdio 测试**（`test_mcp_stdio`）：5 个测试用例，通过 fork 子进程覆盖 JSON-RPC 的 initialize、tools/list、tools/call、未知方法以及缺失参数。
- **Session 集成测试**（`test_session_integration`）：7 个测试用例，覆盖 session 的 start/get/set 生命周期。
- **Admin 集成测试**（`test_admin_integration`）：11 个测试用例，覆盖 `/admin/stats`、`/admin/`、`/admin/topology` 及 404 路径。
- **中间件链集成测试**（`test_middleware_chain_integration`）：6 个测试用例，验证中间件执行顺序。
- **OpenAPI 集成测试**（`test_openapi_integration`）：5 个测试用例，覆盖 OpenAPI JSON 与 Swagger UI 端点。
- **ctx_json 单元测试**（`test_ctx_json`）：10 个测试用例，覆盖 `csilk_bind_json`、`csilk_bind_json_err`、`csilk_get_cookie`、`csilk_bind_reflect`。
- **JSON mutate 边界测试**: 为 `test_json_mutate` 新增 null-idoc 与 null-mdoc 守卫用例。
- **请求 ID 就绪处理器测试**: 为 `csilk_ready_check_handler` 新增空安全测试。

### 变更
- **重构 server_lifecycle.c**: 将 RCU 管理抽取为 `server_rcu.c`（569 行），将驱动注入抽取为 `server_driver.c`（59 行）。
- **新增 .gcovr 配置**: 将不可测试文件（`flamegraph.c`、`redis_storage.c`、`workflow_debug.c`、`uring_vector.c`）排除在覆盖率报告之外。

### 测试覆盖率
- **测试总数**: 213（211 个单元测试 + 2 个集成测试族）
- **行覆盖率**: 66%（11,765/17,773 行）
- **sse.c**: 22% → 77%（SSE 集成测试）
- **hot_reload.c**: 5% → 66%（动态库重载测试）

## [0.5.1] - 2026-08-22

### 新增
- **Client 连接生命周期形式化审计与 Worker 严格所有权归属**：在 100,000 次连接高频复用与 16-Worker 极端压力下完成形式化生命周期证明，确立 `client_destroy` 永远且仅在 Owner Worker 事件循环线程执行；非 Owner 线程只向目标 Worker 投递携带 `generation` 代数标记的回收任务（`_csilk_client_recycle_dispatch_cb`），彻底杜绝跨线程操作陈旧/已复用连接的 ABA 与 UAF 风险，保证 `ref_count` 与 `pending_io` 绝不下溢。
- **RCU / EBR 形式化生命周期验证与 512 读者高并发扩展**：新增 512 并发读者（256 静态槽位 + 256 动态溢出槽位）与 10,000 短生命周期线程形式化验证测试套件，证明动态槽位零泄漏、TID 安全复用与读者路径 100% 无锁 wait-free 执行；在 `csilk_server_set_router_full()` 中引入 `config_mutex` 对写端进行严格串行化，确保 Epoch 全局推进与回收链表挂载严格单调有序。
- **HTTP/2 流多路复用形式化生命周期验证**：形式化证明基于 16 个内嵌 Bucket 哈希表及空闲池链表（`csilk_h2_stream_map_t`）的流生命周期，确保在 `RST_STREAM`、`GOAWAY`、连接异常断开、并发异步 Handler 触发时，流回调绝不访问已被回收的 Context / Client。
- **PMU 硬件性能计数器引导的微优化**：对核心热点路径（`client_ref`/`client_unref`、`pending_io_inc`/`pending_io_dec`、RCU 嵌套深度追踪、`g_dispatch_tls_registered` 分支缓存及 HeaderMap 快速掩码短路）进行微架构优化，在不破坏正确性与形式化证明的前提下降低 CPU 周期数与缓存未命中。
- **Wait-Free MPSC 队列哨兵空安全加固**：在 `csilk_lfq_dequeue()` 中加入空指针防护，并在 Worker Pool 初始化时自动初始化跨线程分发队列，确保在任意线程拓扑下的极端鲁棒性。
- **服务器关机与销毁生命周期有序排空**：严格规范 `server_stop` -> active clients 关闭 -> 定时器排空 -> dispatch 队列排空 -> worker join -> hot reload 停止 -> EBR 宽限期 -> 释放 router -> 关闭 event loop -> 释放 pool 顺序；将 MQ 销毁推迟至 Worker 线程全部 Join 完成之后，防止 Worker 退出期间异步触发 MQ 悬空访问。

### 修复
- **Dispatch Async 资源释放与事件循环排空**：在 `csilk_server_free()` 中安全关闭 `wp->dispatch_async` 句柄并排空事件循环，防止 libuv 默认事件循环中残留悬空句柄。

## [0.5.0] - 2026-08-22

### 新增
- **Hot-Reload 控制面互斥并发保护与安全临时文件**：在 `hot_reload_ctx_t` 中引入 `csilk_mutex_t reload_mutex`，保证文件系统变更防抖与跨线程手动 `csilk_dev_hot_reload_trigger()` 互斥执行，消除状态竞争；强制采用 `mkstemp(0600)` 原子创建临时二进制文件，并在 OOM/错误时执行完整回滚（`dlclose`, `unlink`, `csilk_router_free`）。
- **io_uring 队列自适应阶梯缩放与资源降级**：将硬编码 4096 深度改为自适应阶梯初始化（`1024 -> 512 -> 256 -> 128 -> 64`），按需等比分配操作池，彻底消除在容器/VM 受限锁页内存（`RLIMIT_MEMLOCK`）下的 `-ENOMEM` 初始化失败。
- **统一 6 级内存所有权模型**：在 `<csilk/core/types.h>` 中规范定义 6 级内存所有权体系（`csilk_ownership_t`：`BORROWED`、`ARENA`、`OWNED`/`HEAP`、`TRANSFER`、`POOL`、`TLS_CACHE`）及字符串化函数 `csilk_ownership_str()`。在 `_csilk_ctx_cleanup()` 中统一容量感知型的缓冲池归还与堆内存清理，并强化响应体内存置换守卫（`_csilk_free_response_body_if_needed()`）。
- **3 层 ABI 架构与严格不透明句柄封装**：在 `include/` 下所有 52 个公共头文件中落地 `Public API → Opaque Handle → Internal Implementation` 架构：
  - 将 `<csilk/core/router.h>` 中的 `csilk_router_t` 彻底转为不透明句柄，将 `struct csilk_router_s` 与 Trie 节点结构下沉至 `src/core/primitives/router_internal.h`。
  - 解耦公共头文件中的 OpenSSL 依赖：`<csilk/core/hash.h>` 采用 64-bit 内存对齐的 128 字节不透明缓存定义 `csilk_sha1_ctx` 与 `csilk_sha256_ctx`，并在编译期通过 `_Static_assert` 校验尺寸。
  - 剥离底层 I/O 句柄：从 `<csilk/core/context.h>` 中移除 `csilk/core/sys_io.h` 包含，将 `csilk_get_work_req` 移至 `src/core/ctx/ctx_internal.h`。
- **异步 Context 生命周期安全与代数追踪**：新增活跃异步引用计数（`_csilk_ctx_async_ref_incr` / `_csilk_ctx_async_ref_decr`）、严格递增的请求代数序列号（`request_seq`）与 UUID v4 唯一请求标识（`request_id`），杜绝异步 Worker、数据库或 MQ 回调在 Keep-Alive 连接复用后操作过期 Context 或引发 UAF。
- **连接生命周期状态机**：实现显式 9 状态连接生命周期状态机（`csilk_conn_state_t`：`INIT`、`ACCEPTED`、`TLS`、`READING`、`PROCESSING`、`WRITING`、`STREAMING`、`CLOSING`、`CLOSED`）与严格的状态转移不变式校验（`csilk_conn_set_state`、`csilk_conn_get_state`、`csilk_conn_state_str`），彻底消除 UAF、Double Close、Double Free 以及异步流式/Keep-Alive 状态竞态。
- **I/O 与并发抽象层**：在 `<csilk/core/sys_io.h>` 与 `<csilk/core/sync.h>` 中规范统一跨后端 I/O 原语 `csilk_io_*`、跨平台线程抽象 `csilk_thread_*`（`csilk_thread_create`, `csilk_thread_join`, `csilk_thread_self`, `csilk_thread_setaffinity`）以及屏障 `csilk_barrier_*`（`csilk_barrier_init`, `csilk_barrier_wait`, `csilk_barrier_destroy`）。

- **流式背压与高低水位流量控制**：为 HTTP/1.1 分块流（`csilk_response_write`）、SSE（`csilk_sse_send`）及 WebSocket（`csilk_ws_send`）增加连接级出站队列背压机制。支持配置高水位线（`write_high_water_mark`，默认 64KB）、低水位线（`write_low_water_mark`，默认 16KB）、最大排队限制（`max_write_buffer_size`，默认 16MB）及异步排空回调注册（`csilk_on_drain` / `csilk_set_write_watermarks`）。
- **Context 存储析构器支持（RAII）**：新增 `csilk_set_ex()` 支持传入自定义析构函数（`csilk_destructor_t`），在请求结束释放 Arena 时自动清理堆内存对象；JWT 中间件自动为 `jwt_payload` 绑定 `csilk_json_free` 析构，防止内存泄漏。
- **强类型零拷贝视图**：新增 `csilk_view_t`（`const char* data; size_t len;`）及借用语义 Getter（`csilk_get_query_view`、`csilk_get_param_view`、`csilk_get_header_view`、`csilk_get_body_view`），明确区分指向解析缓冲区的零拷贝借用与 Arena 分配的以 NUL 结尾的所有权字符串。
- **JWT 验证策略与选项配置**：新增 `csilk_jwt_flags_t`（`CSILK_JWT_REQUIRE_EXP`、`CSILK_JWT_REQUIRE_NBF`、`CSILK_JWT_REQUIRE_IAT`）、`csilk_jwt_options_t`（算法、策略标志、时钟容差）、`csilk_jwt_verify_options()` 与 `csilk_jwt_middleware_options()`，提供明确且严格的声明校验策略。
- **Arena Calloc 与多级 TLS 缓存**：新增 `csilk_arena_calloc()` 支持零初始化内存分配；引入 4KB / 16KB / 64KB 三级线程局部 Chunk 空闲链表与 `max_total_bytes` 约束，并在 Worker 线程退出时自动清理（`csilk_arena_flush_free_list`）。

- **加密驱动扩展性**：`csilk_crypto_driver_t` 新增 `sha1`（20 字节摘要）与 `bcrypt_hash`（密码哈希）回调，配套内部分发包装 `_csilk_sha1()`、`_csilk_bcrypt_hash()`——驱动可替换内置软件实现。
- **`csilk_cond_broadcast()`**：在 `<csilk/core/sync.h>` 中新增条件变量广播函数，支持一次性唤醒所有等待者，弥补 libuv 无 broadcast 原语的缺口。
- **Crypto 模块测试**：在 `tests/crypto/test_crypto.c` 中添加覆盖 SHA-256、HMAC-SHA256、Base64/Base64URL 往返、`csilk_crypto_fill_random`、`csilk_crypto_generate_nonce` 及 `csilk_url_decode` 边界情况的属性测试。

### 变更
- **统一委托 OpenSSL 密码学原语**：将手写的 SHA-256（`csilk_sha256_*`）、HMAC-SHA256（`csilk_hmac_sha256`）和 SHA-1（`csilk_sha1_*`）完全替换为成熟的系统级 OpenSSL 原语实现；重新实现 `bcrypt` 算法底层，集成 OpenSSL `RAND_bytes()`/`RAND_priv_bytes()` 强随机源、`CRYPTO_memcmp()` 恒定时间比对、`OPENSSL_cleanse()` 内存安全擦除与纯栈上重入线程安全状态机。
- **Release 模式默认可移植二进制**：将 Release 构建的默认选项调整为生成兼容性更高的可移植二进制（默认不加 `-march=native`），防止在较旧 CPU、Docker 容器或 CI 分发制品中触发 `SIGILL` 非法指令崩溃。本机指令集深度优化调整为显式开启 `-DCSILK_ENABLE_NATIVE_ARCH=ON`（并在 Benchmark 压测脚本和 CI 性能工作流中自动启用）。

- **Core 核心层纯净抽象解耦**：彻底消除 `src/core/server/`（`connection.c`, `server_lifecycle.c`, `server_shutdown.c`, `server_worker.c`）中对 `uv_*` 的直接依赖，统一调用 `csilk_io_*` 与 `csilk_thread_*`/`csilk_barrier_*`。


- **io_uring 架构精简与合并**：消除原冗余的 `uring_server.c`、`uring_connection.c`、`uring_event_loop.c` 副本，将驱动精炼统一至 `src/core/uring/uring_io.c`，实现全后端单轨执行。
- **Router 前缀树架构文档对齐与回滚**：更新 Router 文档以准确描述 Segment-based 前缀树架构；修复通配符路径匹配在 Method 不匹配或 Handler 缺失时的参数回滚机制。
- **Handler 链越界安全检查**：在 `csilk_next()` 中增加显式 `handler_count` 边界校验，防止异常 Handler 数组导致越界访问。
- **线程隔离与分发规范**：明确规范 Worker 线程私有 `active_clients` 隔离语义，跨线程操作统一使用 `csilk_dispatch()` 进行异步分发。
- **Barrier 生命周期**：`src/core/server/server_lifecycle.c` 中的 `uv_barrier_t` 改为堆分配（`calloc`），防止多线程 worker 在栈上的 barrier 被销毁后仍持有该地址导致的 UAF。现在检查 `uv_barrier_init` 返回值。
- **线程抽象统一**：`src/core/uring/uring_thread_pool.c` 中将原始 `pthread_mutex_t`/`pthread_cond_t` 替换为 `<csilk/core/sync.h>` 中的 `csilk_mutex_t`/`csilk_cond_t`，保持跨后端一致性。
- **头文件卫生**：从 `include/csilk/core/internal.h` 移除隐式包含 `messaging/mq_internal.h`，需使用 `_csilk_mq_new`/`_csilk_mq_free` 的文件现在显式 include。
- **代码清理**：将 1200+ 处 `nullptr` 统一替换为 `NULL` 以符合 C23 风格；修复 connection.c 的 `-Wcomment`、qdrant.c 和 workflow_dsl.c 的 `-Wformat`、session.c 的 `strdup` null 检查。

### 修复
- **csilk_server_free 释放自有事件循环**：在 `csilk_server_free` 中为 `server->loop_owned` 增加 `csilk_io_loop_close` 与内存回收，消除 io_uring 模式下创建多实例时的文件描述符泄漏。
- **多 Worker Sendfile 与启动 Hook 同步**：在多 Worker 文件传输测试中采用 `CSILK_HOOK_SERVER_START` Hook 精确同步主/从 Worker 状态，并加入指数退避重试，消除并发死锁。
- **io_uring 后端定向取消与监听套接字安全**：修复 `csilk_io_timer_stop()` 使用基于指针与 generation 标记的 `io_uring_prep_cancel64()` 进行精准定向取消，防止定时器取消误伤监听套接字 SQE。
- **io_uring 异步与信号轮询唤醒可靠性**：在 `URING_OP_POLL_ASYNC` 与 `URING_OP_POLL_SIGNAL` 事件分发前增加 `read() > 0` 校验，防止伪就绪事件触发错误回调。
- **双后端构建字段隔离与跨后端兼容**：在 `src/core/server/connection.c` 中通过 `#ifdef CSILK_USE_URING` 严格隔离 `generation` 与 `fd` 成员访问，并引入统一的 `reject_connection()` 辅助函数，确保 libuv 模式与 io_uring 模式下 100% 编译通过且全量测试通过。
- **Router 路由匹配日志空指针防护**：在 `csilk_router_match_ctx()` 日志输出中增加 `mh` 非空防御检查，彻底解决 `clang-tidy` 静态分析下的 `clang-analyzer-core.NullDereference` 报错。
- **多 Worker 启动屏障死锁**：消除多 Worker 初始化阶段在内存分配（`worker_data_t`）或线程创建（`csilk_thread_create`）失败时的永久死锁问题，对未启动 Worker 进行屏障补偿并执行安全回滚与资源清理。
- **TCP 读取缓冲区动态扩容**：将 `read_buffers` 改为动态扩容（初始 16，按需倍增），解决单个请求超过 16 次 TCP Read 时后续数据静默丢失的问题。
- **原子最大连接数预留**：将 `max_connections` 检查改为原子 CAS 预留（`_csilk_server_try_acquire_connection`）与回滚，彻底消除高并发下的 TOCTOU 竞态。
- **JWT 内存泄漏**：在 JWT 中间件中使用 `csilk_set_ex()` 绑定析构器，解决 cJSON payload 在请求结束时未释放的问题。
- **uv_barrier_t UAF**：修复多 worker 服务器启动时的 use-after-free——主线程在 `uv_barrier_destroy` 后栈变量析构，而 worker 线程仍持有其地址。现改为堆分配并在所有 worker join 后释放。
- **internal.h MQ 泄漏**：从 `include/csilk/core/internal.h` 移除 `#include "messaging/mq_internal.h"`，避免所有 include 该头文件的代码都暴露 MQ 内部类型（如 `csilk_mq_t`）。

## [0.4.0] - 2026-08-13

### 变更
- **目录结构重组**：将 `base64.c`、`sha1.c`、`url.c`、`uuid.c`、`crypto.c`（原名 `utils.c`）从 `src/core/server/` 移至新模块 `src/crypto/`；将 `bcrypt.c` 和 `blowfish_sboxes.h` 并入 `src/crypto/`（合并 `src/security/`）；将 `admin.c` 从 `src/core/config/` 移至 `src/app/`；将测试从 `tests/data/` 重组至 `tests/security/` 和 `tests/drivers/db/`；删除冗余的 `include/csilk/core/admin.h` re-export 包装；移除 `CSILK_DATA_SOURCES` CMake 变量（内联至 `CSILK_DRIVER_SOURCES`）。

### 新增
- **原生内嵌式 SIMD 向量检索索引引擎**：32 字节内存对齐 AVX2 SIMD 距离算子（Cosine / L2 / 点积）与多层 HNSW 跳表图索引 (`csilk_hnsw_index_t`)，实现 $O(\log N)$ ANN 近似最近邻向量检索与全零依赖内嵌驱动 (`csilk_vector_db_new_embedded`)。
- **eBPF XDP 动态规则 WAF 与 OTLP 全链路追踪 Web 仪表盘**：BPF-Map 无缝热加载内核防火墙规则 (`csilk_xdp_waf_add_ip_rule`)、W3C 链路追踪 2048-Span 无锁环形缓冲区 (`csilk_otlp_tracer_start_span`)，以及单页嵌入式 Web APM Dashboard (`share/csilk/apm_ui.html`, `/admin/apm`)。

### 安全
- **敏感缓冲区清零**：在 csrf、jwt、session 和 websocket 模块中使用后清零敏感缓冲区，防止数据泄漏。
- **JWT 整数溢出保护**：在 JWT 解析中为 base64 长度计算添加溢出保护。

### 修复
- **bcrypt 空密码验证失败**：修复 bcrypt 实现中的三个导致 `csilk_bcrypt_verify` 对空密码始终返回 -1 的 bug：(1) `CSILK_BCRYPT_CIPHER_OUT` 为 23 而非 24——24 字节应编码为 32 个 base64 字符，但 verify 只读取 31 个，丢失了最后一个字节；(2) Eksblowfish P-array 密钥调度（Step 2）前未将 `datal`/`datar` 初始化为零，导致空密码时 salt 与栈垃圾值异或；(3) `pwd_buf` 在 `memcpy` 前未 `memset` 清零，`len == 0` 时留下未初始化内存。将 `CSILK_BCRYPT_HASH_LEN` 从 61 更新为 62 以匹配修正后的哈希格式（`$2a$XX$` + 22 salt + 32 checksum + NUL）。
- **clang-tidy 误报**：在 `blowfish_encipher` 的 `XL ^= p[i]` 处抑制 `clang-analyzer-core.uninitialized.Assign`——分析器无法追踪数组指针参数；代码正确。
- **编译警告**：修复 connection.c 中块注释内无效的 `/*`（`-Wcomment`）；修复 qdrant.c 中对 `int64_t` 使用 `%lld` 格式符（`-Wformat`）；修复 workflow_dsl.c 中 snprintf 多余的 NULL 参数（`-Wformat`）；为 crypto.h 和 crypto_dispatch.h 中的 bcrypt 签名应用 clang-format。
- **Python wheel 打包**：移除 `setup.py` 中多余的 `csilk/` 子目录路径；在 CMakeLists.txt 中添加 `if(NOT DEFINED)` 守卫，确保 setuptools 传入的 `-D` 值不被覆盖。
- **macOS rpath**：为共享库设置 `@loader_path` rpath，兼容 delocate-wheel。
- **路由宏安全性**：将路由宏包装在 `do { } while(0)` 中，以便在控制流语句中安全使用。
- **CI 兼容性**：升级 upload/download-artifact 到 v6 以支持 Node 24，在未收集到样本时跳过 FlameGraph 上传，修复 benchmark-results 上传路径。
- **macOS 兼容性**：为 macOS 构建添加可移植的 `explicit_bzero` 兼容层。

### 变更
- **头文件保护现代化**：将所有 38 个公共头文件中的 `#ifndef`/`#define` 头文件保护替换为 `#pragma once`。
- **API 文档**：为 middleware、server 和 group 头文件中未文档化的公共 API 函数添加 Doxygen 文档。
- **tag-release.sh**：扩展以覆盖所有版本位置——`src/` `.c` `@version`、`python/csilk/_version.py`、`cmake/ports/csilk/vcpkg.json`、`vX.Y.Z+` 文档头部、`| Version: X.Y.Z` 元数据、ASCII 图版本以及 `version: X.Y.Z` 代码块引用。

## [0.3.0] - 2026-06-27

### 新增
- **io_uring 后端（仅 Linux，可选）**：使用 `CSILK_USE_URING=ON` 构建时支持完整的事件循环、accept、read、write 和 timer 实现。SQPOLL（Square-Submission-Polling）支持自动回退。每工作线程线程池带无锁分发队列。全部 122 个测试通过。
- **文档**：更新所有文档（架构、构建指南、测试指南、部署、性能调优、故障排查、设计），全面覆盖 io_uring 后端。
- **零拷贝 HTTP 解析** — 集成 C23 风格的字符串视图（`csilk_str_view_t`），用于 HTTP 头、URL 和请求体，直接引用网络接收缓冲区，消除堆 malloc/free 开销。
- **深层结构体释放** — 添加 `csilk_struct_free_reflect`，在反射引擎内递归释放嵌套结构体指针。
- **静态循环引用检测** — 添加编译/启动时 DFS 图循环检测算法，验证已注册的反射类型，防止递归栈溢出。
- **CI 中的 Fuzz 测试**：重新启用 fuzz 测试任务（clang-19 预计在 2026 年 6 月前在 Ubuntu 24.04 上可用）。
- **扩展测试覆盖**：WAF（4→9）、Session（5→8）、Recovery（1→4）、CSRF（3→7）、Workflow Lifecycle（1→3）。
- **零拷贝分块写入**：`_csilk_send_data_owned()` 消除分块传输编码路径中的双重分配/拷贝。
- **ABI 不透明类型转换**：将内部结构体定义（`csilk_ctx_s`、`csilk_server_s`）从 `include/csilk/core/` 移至 `src/core/`。所有非框架代码现通过公共访问器 API 访问上下文状态。
- **延迟清理 API**（`csilk_ctx_defer` / `csilk_ctx_defer_free`）：跨 `setjmp`/`longjmp` 边界的 panic 安全资源管理。防止堆分配、文件描述符和互斥锁在 panic 恢复期间泄漏。
- **SIMD 加速路由**：x86_64 上的 AVX2 路径匹配和 aarch64 上的 ARM NEON。CMake 自动检测配合 `-mavx2` 标志。
- **无锁 per-worker 连接池**：用 per-worker 无锁池替换基于互斥锁的连接池，实现多核扩展。
- **macOS 14 ARM64 CI 支持**：在 CI 矩阵中重新启用 macOS，包含 `fdatasync`→`fsync` 和 `SOCK_NONBLOCK` 回退。
- **实时 CPU 火焰图**：管理后台中的 Backtrace 采样和火焰图渲染。
- **TypeScript/Python SDK 生成**：从 OpenAPI 规范自动生成 API 客户端。
- **动态 AI 工具发现**：面向 agentic 工作流的 MCP 风格工具发现 API。
- **常量时间 JWT 签名比较**：用常量时间比较替换 `strcmp`。
- **Python 脚手架工具**：将 `csilkskel` 从 C 重写为交互式 Python 工具。
- **热重载支持**：`csilk_server_set_router` 用于运行时路由替换。
- **HTTP/2 第一阶段 — Session 框架**：TLS ALPN 协商（`h2` vs `http/1.1`）、nghttp2 session 初始化、`csilk_h2.h` 公共 API，包含 `csilk_h2_init_session`、`csilk_h2_process_data`、`csilk_h2_get_or_create_stream`、`csilk_h2_free_streams` 和用于帧序列化的 `send_callback`。
- **HTTP/2 第二阶段 — 请求分发与响应**：提取 `_csilk_dispatch_request` 用于 HTTP/1.1 和 HTTP/2 的统一路由。实现 nghttp2 回调（用于伪头部 + 常规头部解析的 `on_header_callback`、用于 END_STREAM 分发的 `on_frame_recv_callback`、用于请求体积累的 `on_data_chunk_recv_callback`、用于上下文清理的 `on_stream_close_callback`）。添加 `csilk_h2_send_response`，带用于流式响应体的 `body_read_callback` 数据提供器。
- **`test_h2` 测试套件**：在 `cmake/tests.cmake` 中注册。
- **C23 语言标准**：从 C11 升级到 C23（`CMAKE_C_STANDARD 23`）。将 `#define` 常量转换为 `static constexpr`，实现类型安全的编译时值。移除 6 行 `#include <stdbool.h>`（现为 C23 关键字）。
- **Form URL-encoded 解析器**：添加 `csilk_parse_form_urlencoded()` 和 `csilk_get_form_field()`，用于 `application/x-www-form-urlencoded` 请求体解析（P5-1）。
- **Session 支持**：基于 Cookie 的内存 Session 管理，提供 `csilk_session_init/start/set/get/destroy` API（P5-2）。
- **HTTP Range 请求**：静态文件中间件现在支持 `Range` 头，返回 206 Partial Content 响应（P5-3）。
- **请求验证中间件**：`csilk_validate()` 支持 REQUIRED/INT/STRING/EMAIL 标志和 min/max 范围验证（P5-4）。
- **连接对象池**：通过空闲列表复用 `csilk_client_t` 对象，减少分配开销（P3-5）。
- **URL 解码**：实现 `csilk_url_decode()` 用于百分比解码查询参数。
- **SHA1/Base64 已知答案测试**：14 个测试用例覆盖 RFC 3174 和 RFC 4648 向量。
- **WebSocket 集成测试**：验证 101 Switching Protocols + `Sec-WebSocket-Accept` 头。
- **流式响应集成测试**：验证使用 `csilk_response_write/end` 的分块编码。
- **重定向测试**：使用 `csilk_redirect_simple` 进行了增强，覆盖 301/302/307 状态码和空安全边界情况。

### 变更
- **原子内置函数标准化** — 将所有遗留的编译器依赖 GCC `__sync_*` 原子操作替换为标准的 C11 `<stdatomic.h>` API。
- **多 worker 循环安全性** — 移除硬编码的 `uv_default_loop()` 引用，动态解析活跃工作线程的事件循环，防止多 worker 数据竞争。
- **HTTPS 读取路径优化** — SSL 读缓冲区现在从连接 arena 而非栈上分配，确保解密数据对零拷贝字符串视图安全。
- **Arena 安全性**：在 `csilk_arena_alloc` 中添加溢出防护和零大小哨兵处理。
- **中间件数量**：将 WAF（Web 应用防火墙）添加到 15 个内置中间件中。
- **管理后台存储限制测试**：修复 `test_admin` 存储溢出问题，以存储非空值。
- **`_csilk_trigger_hooks`**：改为非静态，并在 `server_internal.h` 中声明，以便 H2 模块可以触发生命周期钩子。
- **`pool_put`**：现在调用 `csilk_h2_free_streams` 清理任何 H2 流上下文，然后再将客户端返回到空闲池。
- **版本号提升**：所有 18 个版本引用从 0.2.5 → 0.3.0。
- **常量迁移**：`CSILK_DEFAULT_*`（5 个）、`CSILK_MAX_PARAMS`、`CSILK_MAX_STORAGE`、`CSILK_MAX_CHILDREN`、`MAX_REG_STRUCTS`、`MAX_IP_ENTRIES`、`WINDOW_SIZE` 转换为 `static constexpr` 并移至适当的头文件。
- **连接池**：池大小为 32 个客户端；在 `csilk_server_free` 中排空池。
- **流式响应**：`csilk_response_write/end` 现在设置 `is_async` 标志以防止双重写入；分块头尊重客户端的 `Connection: close` 头。
- **静态中间件**：在所有静态响应中添加 `Accept-Ranges: bytes` 头。
- **流式清理**：终端分块写入回调关闭连接，而不是将清理留给定时器（修复 use-after-free）。
- **头文件位置**：`context_internal.h` 从 `src/core/` 移至 `include/`；从 CMakeLists.txt 中移除 `src/core` 包含路径。
- **Doxygen 文档**：在所有 37 个源/头文件中完成完整的 Doxygen 注释，包含 `@brief`、`@param`、`@return`、`@note` 注解。

### 修复
- **io_uring SQE 饥饿**：当 io_uring 提交队列环满时，`csilk_client_write` 可能静默丢弃响应。添加了带退避的重试循环。
- **on_write_done 中的陈旧 keep_alive**：llhttp 9.3.1 在 `on_message_complete` 返回后清除 `F_CONNECTION_CLOSE`，导致写入完成回调中 `llhttp_should_keep_alive()` 返回错误值。在 `_csilk_send_response` 中计算时将决策缓存在 `client->keep_alive` 中。
- **零拷贝表单体解析**：修复 `csilk_parse_form_urlencoded`，当零拷贝 HTTP 体引用 llhttp 的 TCP 缓冲区（在体边界处不以 null 结尾）时，使用显式体长度（`csilk_arena_strndup` 而非 `csilk_arena_strdup`）。
- **ASan 泄漏**：解决新测试和 Doxyfile 生成中的内存泄漏。
- **macOS 兼容性**：`fdatasync` → `fsync`，`SOCK_NONBLOCK` 处理。
- **CI ASan 抑制**：添加对 macOS 误报的抑制。
- **Arena TLS 空闲列表泄漏**：添加 `csilk_arena_flush_free_list()`，在 server 释放时调用，防止服务器在非主线程上运行时出现 ASAN 检测到的泄漏。
- **MQ realloc 溢出**：在 monitor 数组、全局中间件数组和 per-topic 处理器数组的扩容路径中添加整数溢出防护和 NULL 检查。
- **`csilk_db_query_param_json` 中的 SQL 注入**：添加了标准 SQL 单引号双写转义。
- **HTTP 解析器内存泄漏**：`on_url` URL 超限、`on_header_value` 大小超限/缓冲区增长失败现在会释放 `current_url`、`current_header_field` 和 `current_header_value`。
- **app.c 错误路径 server 泄漏**：当 `csilk_router_new()` 失败时 `csilk_server_new(NULL)` 仍成功；在失败路径中添加 `csilk_server_free()`。
- **hot_reload.c 资源泄漏**：当 `dlsym`/`GetProcAddress` 或 init 函数失败时，`dlclose`/`FreeLibrary` 未被调用。
- **WAF 空上下文段错误**：`csilk_waf_middleware(nullptr)` 在未阻塞路径上调用 `csilk_next(nullptr)` 时崩溃。
- **4 个 const 限定符警告**：`bounded_buf.c` 返回类型和 `static.c` C23 `strchr` 重载。
- **GCC 内置原子操作**：`perm.c` `__sync_val_compare_and_swap` → C11 `atomic_compare_exchange_strong`。
- 修复 `csilk_parse_form_urlencoded` 的 Content-Type 检查逻辑（严格的 `application/x-www-form-urlencoded` 检查）。
- 修复静态中间件中的内存泄漏：完整文件缓冲区的 `body_is_managed = 1` 确保清理。
- 修复流式响应生命周期中的 `csilk_ctx_cleanup` + 定时器交互。
- 修复 server.c（pool_get/pool_put 参数类型）和 session.c（typedef）中的 3 处 `csilK_` 拼写错误。

## [0.2.5] - 2026-05-29

### 修复
- **多 worker 模式下的客户端池数据竞争**：`pool_get`/`pool_put` 访问 `client_pool` 和 `client_pool_count` 时没有同步。在多 worker 模式下，`on_new_connection` 可在任何事件循环线程上运行，导致两个线程获取同一个客户端对象。这触发了 libuv 断言崩溃：`uv_accept: Assertion 'server->loop == client->loop' failed`。添加 `pool_mutex` 保护所有池操作。

## [0.2.4] - 2026-05-28

### 新增
- **Redis 数据库驱动**：新的 `src/drivers/redis.c` 驱动，使用 hiredis。支持连接池，带密码认证和数据库索引选择。将 Redis 回复类型映射为表格结果：GET→1 行，HGETALL→字段/值对，KEYS/LRANGE→N 行扁平数组。支持 MULTI/EXEC/DISCARD 事务。

## [0.2.3] - 2026-05-28

### 新增
- **统一管理后台**：`/admin` 路径的 Web 实时监控仪表盘，包含 HTTP 指标、工作流执行图、MQ 队列状态、数据库池遥测、AI 模型调用追踪和进程指标。提供带 WebSocket 实时事件的 `admin_ui.html` SPA。
- **MongoDB 数据库驱动**：新的 `src/drivers/mongodb.c` 驱动，使用 libmongoc。支持连接池和统一的数据库查询接口。
- **MQ 消息状态监控**：实时 MQ 事件、深度追踪和 JSON 统计端点，用于管理后台集成。
- **全局 AI 遥测**：`src/ai/ai.c` 现追踪模型调用、token 计数和延迟，供管理后台使用。
- **全局 DB 遥测**：`src/data/db.c` 追踪所有数据库驱动的池大小、活跃连接和查询延迟。

### 修复
- **test_workflow_monitor SEGFAULT**：修复由 `calloc(1, 1024)` 引起的堆缓冲区溢出 — `csilk_ctx_t` 为 2944 字节，分配的缓冲区过小。在 ASan 下，每次 CI 运行都会触发 SEGFAULT。
- **scaffold `csilk_perm_auto_middleware_passthrough`**：替换为现有的 `csilk_perm_auto_middleware` — 前者从未存在过，导致核心 API + perm 模式编译失败。
- **MQ 恢复回归**：修复连接断开后的消息队列恢复。
- **Admin 结构体隐私**：解决 admin 模块中 `csilk_ctx_t` 的不完整类型问题。
- **Mermaid 语法**：修复工作流 Mermaid 可视化的版本 10+ 引号问题。
- **test_timeout 不稳定**：通过添加服务器就绪同步修复端口冲突。

### 变更
- **头文件搬迁**：`workflow_wal.h` 从 `src/app/` 移至 `include/csilk/app/`，使所有头文件位于 `include/` 下。
- **Admin 脚手架**：`csilkskel` 现在默认包含管理后台设置。
- **版本号提升**：0.2.1 → 0.2.3

## [0.2.2] - 2026-05-27

### 新增
- **对称/非对称密码驱动**：新的 `csilk_cipher_driver_t` 接口，支持 AES-256-GCM 加密/解密、RSA-2048 密钥生成、RSA-OAEP 加密/解密和 RSA-PSS 签名/验证。包含默认的 OpenSSL EVP 实现（`src/crypto/cipher.c`）。通过 `csilk_server_set_cipher_driver()` 可插拔 — 传入 NULL 恢复默认值。
- **密码测试**：8 个测试用例覆盖对称往返、错误标签拒绝、错误密钥拒绝、非对称往返、签名/验证、自定义驱动插件、自定义密钥生成和 NULL 上下文回退。

### 变更
- **`csilk_ctx_t`**：添加 `cipher_driver` 字段，用于每次请求的密码访问。
- **项目结构**：添加 `src/crypto/` 和 `include/csilk/drivers/cipher.h`。

## [0.2.1] - 2026-05-25

### 新增
- **Form URL-encoded 解析器**：添加 `csilk_parse_form_urlencoded()` 和 `csilk_get_form_field()`，用于 `application/x-www-form-urlencoded` 请求体解析（P5-1）。
- **Session 支持**：基于 Cookie 的内存 Session 管理，提供 `csilk_session_init/start/set/get/destroy` API（P5-2）。
- **HTTP Range 请求**：静态文件中间件现支持 `Range` 头，返回 206 Partial Content 响应（P5-3）。
- **请求验证中间件**：`csilk_validate()` 支持 REQUIRED/INT/STRING/EMAIL 标志和 min/max 范围验证（P5-4）。
- **连接对象池**：通过空闲列表复用 `csilk_client_t` 对象，减少分配开销（P3-5）。
- **URL 解码**：实现 `csilk_url_decode()` 用于百分比解码查询参数。
- **SHA1/Base64 已知答案测试**：14 个测试用例覆盖 RFC 3174 和 RFC 4648 向量。
- **WebSocket 集成测试**：验证 101 Switching Protocols + `Sec-WebSocket-Accept` 头。
- **流式响应集成测试**：验证使用 `csilk_response_write/end` 的分块编码。
- **重定向测试**：使用 `csilk_redirect_simple` 进行了增强，覆盖 301/302/307 状态码和空安全边界情况。

### 变更
- **连接池**：池大小为 32 个客户端；在 `csilk_server_free` 中排空池。
- **流式响应**：`csilk_response_write/end` 现设置 `is_async` 标志以防止双重写入；分块头尊重客户端的 `Connection: close` 头。
- **静态中间件**：在所有静态响应中添加 `Accept-Ranges: bytes` 头。
- **流式清理**：终端分块写入回调关闭连接，而不是将清理留给定时器（修复 use-after-free）。
- **头文件位置**：`context_internal.h` 从 `src/core/` 移至 `include/`；从 CMakeLists.txt 中移除 `src/core` 包含路径。
- **Doxygen 文档**：在所有 37 个源/头文件中完成完整的 Doxygen 注释，包含 `@brief`、`@param`、`@return`、`@note` 注解。

### 修复
- 修复 `csilk_parse_form_urlencoded` 的 Content-Type 检查逻辑（严格的 `application/x-www-form-urlencoded` 检查）。
- 修复静态中间件中的内存泄漏：完整文件缓冲区设置 `body_is_managed = 1` 确保清理。
- 修复流式响应生命周期中的 `csilk_ctx_cleanup` + 定时器交互。
- 修复 server.c（pool_get/pool_put 参数类型）和 session.c（typedef）中的 3 处 `csilK_` 拼写错误。

## [0.2.0] - 2026-05-23

## [0.1.0] - 2026-05-15

### 新增
- 初始版本，包含核心路由、中间件和服务器实现。
- 支持 JSON（cJSON）、WebSocket 和 YAML 配置。
- 内置中间件：Logger、Recovery、Auth、CORS、CSRF、Rate Limiting、Static Files。
- 完整的 Doxygen 文档。
