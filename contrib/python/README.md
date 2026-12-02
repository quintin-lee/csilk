# contrib/python — Deprecated Python Wrappers

<!-- csilk-contrib-meta
Owner: quintin
Tier: deprecated
Review-By: 2027-06-30
-->

This directory holds the experimental/deprecated `ctypes` Python bindings extracted from the main `csilk` Python package alongside their C modules (`ai`, `vector`, `workflow`, `worker`, `mcp`, `permission`).

## Status

These modules are kept as reference bindings for teams that build the corresponding shared libraries (`libcsilk_ai.so`, `libcsilk_vector.so`, `libcsilk_workflow.so`, `libcsilk_mcp.so`, `libcsilk_permission.so`) from `contrib/` with `-DCSILK_BUILD_SHARED=ON`.

## Layout

- `csilk_contrib/ai.py{,i}` — LLM client bindings (`AI`, `AIContext`)
- `csilk_contrib/vector.py{,i}` — Vector DB bindings (`VectorDB`)
- `csilk_contrib/workflow.py{,i}` — Workflow DAG / ReAct / Skill bindings
- `csilk_contrib/worker.py{,i}` — Distributed workflow worker bindings
- `csilk_contrib/mcp.py{,i}` — MCP stdio/SSE bridge bindings
- `csilk_contrib/perm.py{,i}` — RBAC permission bindings (`Perm`)
- `tests/` — Corresponding unit tests (`test_ai.py`, `test_ai_safety.py`, `test_vector.py`, `test_workflow.py`, `test_workflow_distributed.py`, `test_workflow_sse.py`, `test_mcp.py`)
