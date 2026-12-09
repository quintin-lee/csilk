# 你的第一个 csilk 应用

**版本：** 2.0.2  
**语言：** C (C23)  
**预计耗时：** 5 分钟

本指南将带你一步步构建、运行并扩展一个最小的 csilk 服务器。如果你是 csilk 新手，这是推荐的入门路径。

---

## 1. 前置依赖

| 依赖 | 最低版本 | 备注 |
|------|----------|------|
| CMake | 3.11+ | |
| C 编译器 | GCC 13+ 或 Clang 19+ | 必须支持 C23 |
| Git | 任意 | 用于克隆仓库 |
| OpenSSL | 1.1.1+ | TLS、JWT、密码驱动所需 |
| zlib | 任意 | gzip 压缩中间件所需 |
| libyaml-dev | 任意 | YAML 配置解析所需 |

libuv、llhttp、yyjson、nghttp2 会通过 CMake `FetchContent` 自动下载，无需手动安装。

---

## 2. 克隆并编译 csilk

```bash
git clone https://github.com/username/csilk.git
cd csilk

# 配置 Release 版本，构建共享库
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DCSILK_BUILD_SHARED=ON

# 构建 csilk 及所有绑定的示例
cmake --build build -j$(nproc)
```

> **提示：** 如果你打算调试框架代码，请使用 `-DCMAKE_BUILD_TYPE=Debug`。

---

## 3. 运行 Hello World 示例

csilk 自带一个最小示例，位于 `examples/basic/example_hello.c`：

```bash
./build/examples/basic/example_hello
```

输出：

```
csilk server listening on http://localhost:8080/hello
```

在另一个终端中：

```bash
curl http://localhost:8080/hello
# Hello, csilk!
```

按 `Ctrl+C` 停止服务器。

---

## 4. 示例代码逐行解析

下面是完整程序（`examples/basic/example_hello.c`）：

```c
#include <stdio.h>
#include "csilk/csilk.h"

static void
hello_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "Hello, csilk!");
}

int
main(void)
{
    csilk_router_t* router = csilk_router_new();
    if (!router) return 1;

    if (csilk_router_add(router, "GET", "/hello",
                         (csilk_handler_t[]){ hello_handler, NULL }, 1) < 0) {
        csilk_router_free(router);
        return 1;
    }

    csilk_server_t* server = csilk_server_new(router);
    if (!server) {
        csilk_router_free(router);
        return 1;
    }

    int rc = csilk_server_run(server, 8080);
    csilk_server_free(server);
    return rc;
}
```

**逐步说明：**

1. `csilk_router_new()` — 分配一个空的分段前缀树路由器。
2. `csilk_router_add()` — 注册 `GET /hello` → `hello_handler`。处理器数组以 `NULL` 结尾。返回 `0` 表示成功，负值表示失败；调用者**必须**检查返回值。
3. `csilk_server_new(router)` — 创建一个服务器，它接管路由器的所有权。`csilk_server_free()` 也会释放路由器。
4. `csilk_server_run(server, 8080)` — 阻塞在 libuv/io_uring 事件循环上，在 8080 端口接受连接。
5. `csilk_server_free()` — 释放服务器及其拥有的路由器。

---

## 5. 添加中间件

csilk 采用 **洋葱中间件模型**：处理器互相包裹，`csilk_next()` 将控制权传递给下游。`csilk_next()` 之前的代码在请求进入时执行，之后的代码在请求离开时执行。

示例——一个请求日志中间件：

```c
#include "csilk/csilk.h"
#include "csilk/core/middleware.h"

static void
logger_mw(csilk_ctx_t* c, void* user_data)
{
    (void)user_data;
    CSILK_LOG_I("incoming %s %s",
                csilk_ctx_get_method(c), csilk_ctx_get_path(c));

    csilk_next(c);  /* 运行下游处理器 */

    CSILK_LOG_I("completed %s %s",
                csilk_ctx_get_method(c), csilk_ctx_get_path(c));
}

int
main(void)
{
    csilk_app_t* app = csilk_app_new(nullptr);
    csilk_app_use_mw(app, logger_mw, nullptr);

    static void
    hi(csilk_ctx_t* c)
    {
        csilk_string(c, CSILK_STATUS_OK, "hi");
    }
    csilk_app_get(app, "/hi", hi);

    csilk_app_run(app, 8080);
    csilk_app_free(app);
    return 0;
}
```

完整可构建的中间件示例，请参阅 `examples/middleware/example_custom_mw.c`（包含 `csilk_is_aborted()` 的处理）。

---

## 6. 在你自己的项目中使用 csilk

如果 csilk 已安装到系统中，你的 `CMakeLists.txt` 可以这样写：

```cmake
cmake_minimum_required(VERSION 3.11)
project(my_service C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(csilk REQUIRED)

add_executable(my_service main.c)
target_link_libraries(my_service PRIVATE csilk::http csilk::tls)
```

可复制的模板位于 `examples/external-project/`。

可用的链接目标：

| 目标 | 提供 |
|------|------|
| `csilk::base` | Arena、日志、加密、JSON、头部映射 |
| `csilk::runtime` | 配置、路由器、服务器驱动、插件加载器 |
| `csilk::http` | HTTP/1.x、HTTP/2、上下文、响应、TLS、WebSocket |
| `csilk::app` | 高层 `csilk_app_t` API、路由组 |
| `csilk::db` | 数据库连接池、迁移（T2，可选） |
| `csilk::mq` | 消息队列、PubSub、WAL（T2，可选） |
| `csilk::observability` | 指标、追踪、管理仪表盘（T2，可选） |
| `csilk::middleware` | 会话、限流、WAF、CSRF、JWT、熔断器（T2，可选） |
| `csilk::openapi` | OpenAPI 3.0 生成器、Swagger UI（T2，可选） |

---

## 7. 常见陷阱

| 陷阱 | 正确做法 |
|------|----------|
| 忘记检查 `csilk_router_add` 返回值 | 始终检查是否 `< 0` |
| 从非 owner worker 调用 `client_destroy()` | 使用 `csilk_dispatch()` 将任务入队到 owner 循环 |
| 对需要零初始化的内存使用 `csilk_arena_alloc()` | 改用 `csilk_arena_calloc()` |
| 在跨后端代码中直接调用原生 `pthread_*` 或 `uv_*` | 使用 `csilk_thread_*` / `csilk_io_*` 抽象 |
| 在发送响应后仍调用 `csilk_next()` | 自行发送响应的中间件不得再调用 `csilk_next()` |

完整的硬性禁止清单，请参阅 `docs/zh-CN/cheatsheet.md`。

---

## 8. 后续学习

| 目标 | 查阅位置 |
|------|----------|
| 带 JSON、验证、分页的完整 REST API | `examples/basic/example_rest_api.c` |
| 带反射与 Swagger 的高层 `csilk_app_t` | `examples/basic/example_app.c` |
| WebSocket 回声 / 聊天室 | `examples/websocket/example_websocket.c` |
| SQLite 数据库集成 | `examples/database/example_db.c` |
| 自定义中间件 | `examples/middleware/example_custom_mw.c` |
| 编写单元测试 | `tests/core/` + `docs/zh-CN/contributing/test-guide.md` |
| 架构深度剖析 | `docs/zh-CN/architecture.md` |
| 治理、ABI、分层门禁 | `docs/zh-CN/gates.md` |

---

## 9. 需要帮助？

- 在 GitHub 上提 Issue，附带最小可复现示例。
- 查看 `docs/zh-CN/troubleshooting.md` 了解常见构建和运行问题。
- 提交 PR 前请先阅读 `CONTRIBUTING.md`。
