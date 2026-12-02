# cmake/sources.cmake — source ownership for modular sub-libraries.
#
# Every implementation source belongs to one module list below.  The full
# CSILK_SOURCES list at the end is the only aggregate closure.

# ── Foundation primitives ────────────────────────────────────────────────
set(CSILK_BASE_SOURCES
    src/base/arena.c
    src/base/bounded_buf.c
    src/base/kv_store.c
    src/base/header_map.c
    src/base/url.c
    src/base/ssrf.c
    src/base/ext_registry.c
    src/base/logger.c
)

# ── Crypto and cipher implementations ────────────────────────────────────
set(CSILK_CRYPTO_SOURCES
    src/base/crypto/base64.c
    src/base/crypto/sha1.c
    src/base/crypto/cipher_dispatch.c
    src/base/crypto/uuid.c
    src/base/crypto/crypto.c
    src/base/crypto/bcrypt.c
    src/base/crypto/totp.c
    src/base/crypto/cipher_openssl.c
)

# ── Runtime: protocol-agnostic config, routing, registries and backend glue ──
# Nothing here may reference connection/context/response code; that lives in
# CSILK_SERVER_SOURCES (HTTP layer). scripts/check_layer_deps.py enforces it.
set(CSILK_RUNTIME_SOURCES
    src/runtime/config/config.c
    src/runtime/config/hooks.c
    src/runtime/config/hot_reload.c
    src/runtime/config/secret.c
    src/runtime/ctx_defer.c
    src/runtime/router/router.c
    src/runtime/router/router_simd.c
    src/runtime/router/router_trie.c
    src/runtime/server/connection_state.c
    src/runtime/server/server_driver.c
    src/runtime/server/server_rcu.c
    src/runtime/plugin/loader.c
)

# ── HTTP server engine: workers, connections, request context, responses ──
set(CSILK_SERVER_SOURCES
    src/http/ctx/context.c
    src/http/ctx/ctx_accessors.c
    src/http/ctx/ctx_async.c
    src/http/ctx/ctx_json.c
    src/http/ctx/recovery.c
    src/http/ctx/query.c
    src/http/ctx/response.c
    src/http/ctx/response_stream.c
    src/http/server/connection_pool.c
    src/http/server/timer_lifetime.c
    src/http/server/connection_timer.c
    src/http/server/connection_close.c
    src/http/server/connection_io.c
    src/http/server/server_lifecycle.c
    src/http/server/server_spa.c
    src/http/server/server_shutdown.c
    src/http/server/server_worker.c
)

if(CSILK_USE_URING)
    list(APPEND CSILK_RUNTIME_SOURCES
        src/runtime/uring/uring_buf.c
        src/runtime/uring/uring_sqpoll.c
        src/runtime/uring/uring_thread_pool.c
        src/runtime/uring/uring_fs.c
        src/runtime/uring/uring_loop.c
        src/runtime/uring/uring_handle.c
        src/runtime/uring/uring_tcp.c
        src/runtime/uring/uring_stream.c
        src/runtime/uring/uring_udp.c
        src/runtime/uring/uring_run.c
    )
endif()

# Test helpers are linked only by test executables.
set(CSILK_TEST_SUPPORT_SOURCES
    src/testing/test_utils.c
)

# ── JSON Module (yyjson fast serialization engine) ──────────────────────
set(CSILK_JSON_SOURCES
    src/base/json/json_internal.c
    src/base/json/json_doc.c
    src/base/json/json_access.c
    src/base/json/json_mutate.c
)

# ── WASM Module (WASM VM & WASI sandbox plugin engine) ───────────────────
set(CSILK_WASM_SOURCES
    src/modules/wasm/wasm_plugin.c
    src/modules/wasm/wasm_vm.c
    src/modules/wasm/wasm_wasi.c
)

# ── HTTP/1 Module ─────────────────────────────────────────────────────────
set(CSILK_HTTP_SOURCES
    src/http/h1/http1_parse.c
    src/http/h1/http1_serialize.c
    src/http/h1/http1_write.c
    src/http/h1/http1_pipeline.c
    src/http/h1/http1_zerocopy.c
    src/http/h1/swar_http.c
)

# ── TLS Module (OpenSSL TLS engine & cipher drivers) ─────────────────────
set(CSILK_TLS_SOURCES
    src/http/tls/tls.c
)

# ── HTTP/2 Module (nghttp2 protocol adapter) ──────────────────────────────
set(CSILK_HTTP2_SOURCES
    src/http/h2/h2_callbacks.c
    src/http/h2/h2_session.c
    src/http/h2/h2_response.c
)

# ── HTTP/3 Module (ngtcp2 & nghttp3 QUIC adapter, optional) ───────────────
set(CSILK_HTTP3_SOURCES
    src/modules/http3/h3.c
    src/modules/http3/h3_session.c
    src/modules/http3/http3.c
)

# ── Vector Module (HNSW + vector DB drivers) ───────────────────────────
set(CSILK_VECTOR_SOURCES
    src/modules/vector/vector.c
    src/modules/vector/vector_hnsw.c
    src/modules/vector/vector_hnsw_io.c
    src/modules/vector/vector_simd.c
    src/modules/vector/milvus.c
    src/modules/vector/qdrant.c
)

# ── Database Module ───────────────────────────────────────────────────────
set(CSILK_DB_SOURCES
    src/modules/db/db.c
    src/modules/db/db_pool.c
    src/modules/db/db_pool_lifecycle.c
    src/modules/db/db_query.c
    src/modules/db/db_query_param.c
    src/modules/db/db_stmt.c
    src/modules/db/sqlite.c
    src/modules/db/tx_scope.c
    src/modules/db/migration/migration_checksum.c
    src/modules/db/migration/migration_engine.c
    src/modules/db/migration/migration_lock.c
)

# ── Web Protocol Module (WebSocket, OpenAPI, Swagger — Web Core) ─────────
set(CSILK_PROTOCOLS_SOURCES
    src/http/ws/websocket.c
    src/http/ws/ws_room.c
    src/http/openapi/openapi_gen.c
    src/http/openapi/swagger_serve.c
    src/app/middleware/sse.c
)

# ── MCP Module (Model Context Protocol, optional) ────────────────────────
set(CSILK_MCP_SOURCES
    src/modules/mcp/mcp_jsonrpc.c
    src/modules/mcp/mcp_server.c
    src/modules/mcp/mcp_client.c
    src/modules/mcp/mcp_stdio_pool.c
)

# ── gRPC Module (gRPC wire codec & gateway, optional) ────────────────────
set(CSILK_GRPC_SOURCES
    src/modules/grpc/grpc.c
    src/modules/grpc/grpc_gateway.c
)

# ── Permission Module ─────────────────────────────────────────────────────
set(CSILK_PERMISSION_SOURCES
    src/modules/permission/perm.c
    src/modules/permission/simple.c
)

# ── Middleware Module ─────────────────────────────────────────────────────
set(CSILK_MIDDLEWARE_SOURCES
    src/app/middleware/auth.c
    src/app/middleware/circuit_breaker.c
    src/app/middleware/cors.c
    src/app/middleware/csrf.c
    src/app/middleware/gzip.c
    src/app/middleware/jwt.c
    src/app/middleware/logger.c
    src/app/middleware/metrics.c
    src/app/middleware/multipart.c
    src/app/middleware/ratelimit.c
    src/app/middleware/request_id.c
    src/app/middleware/security_headers.c
    src/app/middleware/session.c
    src/app/middleware/session_store.c
    src/app/middleware/static.c
    src/app/middleware/validate.c
    src/app/middleware/waf.c
)

# ── Reflection Module ────────────────────────────────────────────────────
set(CSILK_REFLECTION_SOURCES
    src/base/reflection/reflect.c
    src/base/reflection/reflect_marshal.c
    src/base/reflection/reflect_unmarshal.c
    src/base/reflection/reflect_free.c
)

# ── Application Module ───────────────────────────────────────────────────
set(CSILK_APP_SOURCES
    src/app/app.c
    src/app/app_routes.c
    src/app/group.c
)

# ── Observability & Admin Module (optional) ──────────────────────────────
set(CSILK_OBSERVABILITY_SOURCES
    src/modules/observability/otlp_exporter.c
    src/modules/observability/otlp_trace.c
    src/modules/observability/flamegraph.c
    src/modules/observability/admin.c
)

# ── CSV Module (RFC 4180 CSV parser/serializer, optional) ────────────────
set(CSILK_CSV_SOURCES
    src/modules/csv/csv.c
)

# ── AI Module (LLM client drivers) ───────────────────────────────────────
set(CSILK_AI_SOURCES
    src/modules/ai/ai.c
    src/modules/ai/ai_monitor.c
    src/modules/ai/ai_context.c
    src/modules/ai/ai_trace.c
    src/modules/ai/openai.c
    src/modules/ai/ollama.c
    src/modules/ai/anthropic.c
    src/modules/ai/tool_registry.c
)

# ── MQ Module (Message queue & Raft consensus) ───────────────────────────
set(CSILK_MQ_SOURCES
    src/modules/mq/mq_context.c
    src/modules/mq/mq_core.c
    src/modules/mq/mq_dispatch.c
    src/modules/mq/mq_offload.c
    src/modules/mq/mq_pubsub.c
    src/modules/mq/mq_wal.c
    src/modules/common/wal.c
    src/modules/common/wal_uring.c
    src/modules/mq/raft/raft_wal.c
    src/modules/mq/raft/raft_consensus.c
    src/modules/mq/raft/raft_transport.c
    src/modules/mq/raft/raft_rpc.c
    src/modules/mq/raft/raft_snapshot.c
    src/modules/mq/raft/raft_membership.c
)

# ── Workflow & MCP Module (Agent scheduler, DSL, MCP protocols) ──────────
set(CSILK_WORKFLOW_SOURCES
    src/modules/workflow/dag/wf_graph.c
    src/modules/workflow/policy/wf_distributed.c
    src/modules/workflow/dag/wf_grid.c
    src/modules/workflow/policy/wf_monitor.c
    src/modules/workflow/agent/wf_ai_utils.c
    src/modules/workflow/agent/wf_ai_nodes.c
    src/modules/workflow/agent/wf_ai_agents.c
    src/modules/workflow/agent/wf_ai_react_loop.c
    src/modules/workflow/agent/skill.c
    src/modules/workflow/agent/skill_remote.c
    src/modules/workflow/agent/skill_exec.c
    src/modules/workflow/agent/wf_tools.c
    src/modules/workflow/wf_ctx.c
    src/modules/workflow/dag/wf_node.c
    src/modules/workflow/dag/wf_run.c
    src/modules/workflow/dag/wf_resume.c
    src/modules/workflow/policy/wf_trace.c
    src/modules/workflow/dag/workflow_loader.c
    src/modules/workflow/policy/workflow_wal.c
    src/modules/workflow/dag/workflow_dsl.c
    src/modules/workflow/dag/workflow_manager.c
    src/modules/workflow/policy/workflow_debug.c
    src/modules/workflow/policy/wf_cluster_sm.c
)

# ── Combined Source List (Built conditionally from enabled modules) ──────
set(CSILK_SOURCES
    ${CSILK_BASE_SOURCES}
    ${CSILK_CRYPTO_SOURCES}
    ${CSILK_JSON_SOURCES}
    ${CSILK_RUNTIME_SOURCES}
    ${CSILK_SERVER_SOURCES}
    ${CSILK_TLS_SOURCES}
    ${CSILK_HTTP_SOURCES}
    ${CSILK_HTTP2_SOURCES}
    ${CSILK_PROTOCOLS_SOURCES}
    ${CSILK_MIDDLEWARE_SOURCES}
    ${CSILK_REFLECTION_SOURCES}
    ${CSILK_APP_SOURCES}
)
if(CSILK_ENABLE_HTTP3)
  list(APPEND CSILK_SOURCES ${CSILK_HTTP3_SOURCES})
endif()
if(CSILK_ENABLE_MCP)
  list(APPEND CSILK_SOURCES ${CSILK_MCP_SOURCES})
endif()
if(CSILK_ENABLE_GRPC)
  list(APPEND CSILK_SOURCES ${CSILK_GRPC_SOURCES})
endif()
if(CSILK_ENABLE_PERM)
  list(APPEND CSILK_SOURCES ${CSILK_PERMISSION_SOURCES})
endif()
if(CSILK_ENABLE_DB)
  list(APPEND CSILK_SOURCES ${CSILK_DB_SOURCES})
endif()
if(CSILK_ENABLE_VECTOR)
  list(APPEND CSILK_SOURCES ${CSILK_VECTOR_SOURCES})
endif()
if(CSILK_ENABLE_AI)
  list(APPEND CSILK_SOURCES ${CSILK_AI_SOURCES})
endif()
if(CSILK_ENABLE_MQ)
  list(APPEND CSILK_SOURCES ${CSILK_MQ_SOURCES})
endif()
if(CSILK_ENABLE_WORKFLOW)
  list(APPEND CSILK_SOURCES ${CSILK_WORKFLOW_SOURCES})
endif()
if(CSILK_ENABLE_WASM)
  list(APPEND CSILK_SOURCES ${CSILK_WASM_SOURCES})
endif()
if(CSILK_ENABLE_OBSERVABILITY)
  list(APPEND CSILK_SOURCES ${CSILK_OBSERVABILITY_SOURCES})
endif()
if(CSILK_ENABLE_CSV)
  list(APPEND CSILK_SOURCES ${CSILK_CSV_SOURCES})
endif()
