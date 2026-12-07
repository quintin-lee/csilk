# Hook System Design

csilk provides a flexible Hook system that allows developers to listen to server and request lifecycle events. Unlike middleware, Hooks do not intercept the request flow but allow for side-effects like metrics gathering, custom logging, or resource cleanup. Hooks **MUST** be registered before `csilk_server_run()` is called — runtime Hook registration **SHOULD** be limited to event notifications. Hook callbacks **MUST NOT** block — any I/O or heavy computation **MUST** be deferred to the libuv thread pool. Hook execution order **SHOULD** match registration order within the same priority level.

## Lifecycle

```mermaid
%%{init: {'theme': 'base', 'themeVariables': {'background': '#2E3440','primaryColor':'#81A1C1','primaryBorderColor':'#4C566A','primaryTextColor':'#ECEFF4','secondaryColor':'#3B4252','secondaryBorderColor':'#434C5E','secondaryTextColor':'#D8DEE9','lineColor':'#81A1C1','textColor':'#ECEFF4','mainBkg':'#3B4252','nodeBorder':'#4C566A','clusterBkg':'#2E3440','clusterBorder':'#4C566A','titleColor':'#ECEFF4','edgeLabelBackground':'#3B4252','nodeTextColor':'#ECEFF4'}, 'flowchart': {'htmlLabels': true, 'curve': 'basis'}}}%%
graph TB
    START["fa:fa-play CSILK_HOOK_SERVER_START<br/>Just before uv_run()"] --> CONN_OPEN["fa:fa-plug CSILK_HOOK_CONN_OPEN<br/>After TCP accept"]
    CONN_OPEN --> REQ_BEGIN["fa:fa-arrow-right CSILK_HOOK_REQUEST_BEGIN<br/>Headers parsed"]
    REQ_BEGIN --> MIDDLEWARE["fa:fa-shield Middleware chain<br/>csilk_next()"]
    MIDDLEWARE --> REQ_END["fa:fa-check CSILK_HOOK_REQUEST_END<br/>Response sent"]
    REQ_END --> CONN_CLOSE{"fa:fa-question Keep-alive?"}
    CONN_CLOSE -- "yes" --> REQ_BEGIN
    CONN_CLOSE -- "no" --> CLOSE["fa:fa-power-off CSILK_HOOK_CONN_CLOSE<br/>Connection fully closed"]
    CLOSE --> STOP["fa:fa-stop CSILK_HOOK_SERVER_STOP<br/>On csilk_server_stop()"]

    style START fill:#3B4252,stroke:#A3BE8C,color:#ECEFF4
    style CLOSE fill:#3B4252,stroke:#BF616A,color:#ECEFF4
    style STOP fill:#3B4252,stroke:#BF616A,color:#ECEFF4
    style REQ_END fill:#3B4252,stroke:#81A1C1,color:#ECEFF4
```

## Hook Types

| Enum Value | Trigger Point | Callback Type |
|------------|---------------|---------------|
| `CSILK_HOOK_SERVER_START` | Just before `uv_run()` | `csilk_server_hook_handler_t` |
| `CSILK_HOOK_SERVER_STOP` | When `csilk_server_stop()` is called | `csilk_server_hook_handler_t` |
| `CSILK_HOOK_CONN_OPEN` | After TCP connection is accepted | `csilk_ctx_hook_handler_t` |
| `CSILK_HOOK_CONN_CLOSE` | When connection is fully closed | `csilk_ctx_hook_handler_t` |
| `CSILK_HOOK_REQUEST_BEGIN` | When HTTP request headers are parsed | `csilk_ctx_hook_handler_t` |
| `CSILK_HOOK_REQUEST_END` | After response is sent to client | `csilk_ctx_hook_handler_t` |

## Usage Examples

### 1. Connection Monitoring

```c
void on_connect(csilk_ctx_t* c) {
    CSILK_LOG_I("New connection established from IP: %s", csilk_ctx_get_client_ip(c));
}

void on_disconnect(csilk_ctx_t* c) {
    CSILK_LOG_I("Client disconnected");
}

int main() {
    // ... init server ...
    csilk_server_add_hook(server, CSILK_HOOK_CONN_OPEN, on_connect);
    csilk_server_add_hook(server, CSILK_HOOK_CONN_CLOSE, on_disconnect);
    // ... run server ...
}
```

### 2. Request Timing

```c
void on_req_end(csilk_ctx_t* c) {
    const char* req_id = csilk_ctx_get_request_id(c);
    int status = csilk_ctx_get_status(c);
    CSILK_LOG_I("Request %s finished with status %d", req_id, status);
}

int main() {
    // ...
    csilk_server_add_hook(server, CSILK_HOOK_REQUEST_END, on_req_end);
}
```

## Implementation Details

Hooks are stored in the `csilk_server_t` structure as an array of linked lists, one for each hook type. This allows multiple handlers to be registered for the same event.

Handlers are executed in the order they were registered (FIFO).

```c
typedef struct csilk_hook_node_s {
  void* handler;
  struct csilk_hook_node_s* next;
} csilk_hook_node_t;
```
