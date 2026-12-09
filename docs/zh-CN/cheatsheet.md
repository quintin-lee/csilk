# csilk 速查表 — 硬性规则与常见陷阱

**版本：** 2.0.2  
**受众：** 应用开发者和贡献者

本速查表列出 csilk 中的硬性禁止事项和惯用模式。违反以下规则可能导致数据竞争、内存损坏或 CI 失败。

---

## 1. 内存与 Arena

| 规则 | 正确做法 | 错误做法 |
|------|---------|----------|
| 零初始化内存 | `csilk_arena_calloc(c->arena, n, sz)` | `csilk_arena_alloc(...)` 后再 `memset` |
| Per-request 堆内存 | 从 `c->arena` 分配，请求结束时 reset | 每个请求 `malloc`/`free` |
| 字符串生命周期 | `csilk_str_view_t` 借用，不得释放 | 释放视图指针 |
| Arena 所有权 | 每个请求一个 arena，不跨线程共享 | 跨线程共享同一个 arena |

---

## 2. 线程与 I/O 后端

| 规则 | 正确做法 | 错误做法 |
|------|---------|----------|
| 线程原语 | `csilk_thread_*`、`csilk_barrier_*` | 原生 `pthread_*` / `<pthread.h>` |
| I/O 调用 | `csilk_io_*` 后端抽象 | 跨后端代码中直接调用 `uv_*` |
| 客户端销毁 | 仅 owner worker；经 `csilk_dispatch()` 入队 | 从其他 worker 调用 `client_destroy()` |
| 客户端回收前置条件 | `client->generation == gen && state == CSILK_CONN_CLOSING` | 未检查状态即回收 |

---

## 3. 中间件与处理器链

| 规则 | 正确做法 | 错误做法 |
|------|---------|----------|
| 响应所有权 | 自行发送响应的中间件不得再调 `csilk_next()` | 发送响应后仍调用 `csilk_next()` |
| 链中断 | `csilk_abort(c)` 短路；`csilk_next()` 后检查 `csilk_is_aborted(c)` | 忽略中止状态 |
| 注册顺序 | 中间件按注册顺序执行 | 假设逆序执行 |
| 处理器中阻塞 | 通过 `csilk_async_op_begin()` / `csilk_dispatch()` 卸载 | 在处理器中同步做 DB/HTTP |

---

## 4. 返回值与错误处理

| 规则 | 正确做法 | 错误做法 |
|------|---------|----------|
| 函数返回 | `int`：`0` 成功，负值 errno 风格失败 | 忽略返回值 |
| Panic 恢复 | `csilk_panic(c)` unwind LIFO defers | 让 panic 传播 |
| 短路 | `csilk_abort(c, status, body)` | 从处理器返回而不发送响应 |

---

## 5. 包含与源码布局

| 规则 | 正确做法 | 错误做法 |
|------|---------|----------|
| 包含位置 | 所有 `#include` 在文件顶部 | 包含散落在文件中部 |
| 文件作用域 static | 第一个函数定义前的顶部块 | 函数定义后声明 static |
| MQ 内部头 | 仅在需要处显式包含 | 通过 `src/internal/internal.h` 传递包含 |
| 内部符号前缀 | 内部帮助函数用 `_csilk_*` | 内部仅用符号用 `csilk_*` |

---

## 6. 测试

| 规则 | 正确做法 | 错误做法 |
|------|---------|----------|
| bcrypt/hash 相等 | 用 `#ifdef TEST_OOM` 保护 | 未加保护直接 assert |
| 测试运行器 | `ctest`（永远不要 `make test`） | 直接调用可执行文件 |
| 内存限制运行 | `scripts/run_tests.sh --mem 8G` | 宿主机上无限制 ctest |
| 压力测试超时 | 每个压力测试 60s | 全局超时覆盖每个测试属性 |

---

## 7. 提交与 ABI

| 规则 | 正确做法 | 错误做法 |
|------|---------|----------|
| 提交信息 | `type(scope): 🎯 subject`（小写祈使式） | `Fixed bug` |
| 新公共符号 | 重新生成 `cmake/abi_baseline_symbols.txt` | 新增 `csilk_*` 却不更新基线 |
| 导出符号 | `cmake/libcsilk.map` 中仅 `csilk_*` | 导出内部符号 |
| 模块清单变更 | 运行 `check_module_manifest.sh` + `check_tier_gates.sh` | 修改 `modules.manifest` 却不验证 |

---

## 8. 快速复制：最小服务器

```c
#include <stdio.h>
#include "csilk/csilk.h"

static void
hello(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "Hello, csilk!");
}

int
main(void)
{
    csilk_router_t* r = csilk_router_new();
    if (!r) return 1;

    if (csilk_router_add(r, "GET", "/hello",
                         (csilk_handler_t[]){ hello, NULL }, 1) < 0) {
        csilk_router_free(r);
        return 1;
    }

    csilk_server_t* s = csilk_server_new(r);
    if (!s) {
        csilk_router_free(r);
        return 1;
    }

    int rc = csilk_server_run(s, 8080);
    csilk_server_free(s);
    return rc;
}
```
