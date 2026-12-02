# Verify that an installed csilk package exposes the expected module targets,
# CMake configuration flags, and pkg-config manifests.

if(NOT DEFINED CSILK_BUILD_DIR OR NOT DEFINED CSILK_TEST_BINARY_DIR)
  message(FATAL_ERROR "CSILK_BUILD_DIR and CSILK_TEST_BINARY_DIR are required")
endif()

set(_prefix "${CSILK_TEST_BINARY_DIR}/prefix")
set(_consumer "${CSILK_TEST_BINARY_DIR}/consumer")
file(REMOVE_RECURSE "${CSILK_TEST_BINARY_DIR}")
file(MAKE_DIRECTORY "${_consumer}")

set(_install_targets
    csilk_base
    csilk_runtime
    csilk_http
    csilk_app
    yyjson)

if(CSILK_ENABLE_HTTP3)
  list(APPEND _install_targets csilk_h3)
endif()
if(CSILK_ENABLE_MCP)
  list(APPEND _install_targets csilk_mcp)
endif()
if(CSILK_ENABLE_GRPC)
  list(APPEND _install_targets csilk_grpc)
endif()
if(CSILK_ENABLE_WASM)
  list(APPEND _install_targets csilk_wasm)
endif()
if(CSILK_ENABLE_PERM)
  list(APPEND _install_targets csilk_permission)
endif()
if(CSILK_ENABLE_DB)
  list(APPEND _install_targets csilk_db)
endif()
if(CSILK_ENABLE_VECTOR)
  list(APPEND _install_targets csilk_vector)
endif()
if(CSILK_ENABLE_AI)
  list(APPEND _install_targets csilk_ai)
endif()
if(CSILK_ENABLE_MQ)
  list(APPEND _install_targets csilk_mq)
endif()
if(CSILK_ENABLE_WORKFLOW)
  list(APPEND _install_targets csilk_workflow)
endif()
if(CSILK_ENABLE_OBSERVABILITY)
  list(APPEND _install_targets csilk_observability)
endif()
if(CSILK_ENABLE_CSV)
  list(APPEND _install_targets csilk_csv)
endif()

if(CSILK_USE_URING)
  list(APPEND _install_targets uring)
endif()

if(CSILK_BUILD_SHARED)
  list(APPEND _install_targets
      csilk_shared
      csilk_base_shared
      csilk_runtime_shared
      csilk_http_shared
      csilk_app_shared)
  if(CSILK_ENABLE_HTTP3)
    list(APPEND _install_targets csilk_h3_shared)
  endif()
  if(CSILK_ENABLE_MCP)
    list(APPEND _install_targets csilk_mcp_shared)
  endif()
  if(CSILK_ENABLE_GRPC)
    list(APPEND _install_targets csilk_grpc_shared)
  endif()
  if(CSILK_ENABLE_WASM)
    list(APPEND _install_targets csilk_wasm_shared)
  endif()
  if(CSILK_ENABLE_PERM)
    list(APPEND _install_targets csilk_permission_shared)
  endif()
  if(CSILK_ENABLE_DB)
    list(APPEND _install_targets csilk_db_shared)
  endif()
  if(CSILK_ENABLE_VECTOR)
    list(APPEND _install_targets csilk_vector_shared)
  endif()
  if(CSILK_ENABLE_AI)
    list(APPEND _install_targets csilk_ai_shared)
  endif()
  if(CSILK_ENABLE_MQ)
    list(APPEND _install_targets csilk_mq_shared)
  endif()
  if(CSILK_ENABLE_WORKFLOW)
    list(APPEND _install_targets csilk_workflow_shared)
  endif()
  if(CSILK_ENABLE_OBSERVABILITY)
    list(APPEND _install_targets csilk_observability_shared)
  endif()
  if(CSILK_ENABLE_CSV)
    list(APPEND _install_targets csilk_csv_shared)
  endif()
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${CSILK_BUILD_DIR}" --parallel --target ${_install_targets}
    RESULT_VARIABLE _build_result
    OUTPUT_VARIABLE _build_output
    ERROR_VARIABLE _build_error
)
if(NOT _build_result EQUAL 0)
  message(FATAL_ERROR "csilk install target build failed:\n${_build_output}\n${_build_error}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${CSILK_BUILD_DIR}" --prefix "${_prefix}"
    RESULT_VARIABLE _install_result
    OUTPUT_VARIABLE _install_output
    ERROR_VARIABLE _install_error
)
if(NOT _install_result EQUAL 0)
  message(FATAL_ERROR "csilk install failed:\n${_install_output}\n${_install_error}")
endif()

# Verify installed headers are scoped to enabled modules and exclude .in templates.
if(EXISTS "${_prefix}/include/csilk/version.h.in")
  message(FATAL_ERROR "unexpected uninstalled template leaked: version.h.in")
endif()
if(NOT EXISTS "${_prefix}/include/csilk/version.h")
  message(FATAL_ERROR "missing generated header: version.h")
endif()
if(NOT EXISTS "${_prefix}/include/csilk/drivers/cipher.h")
  message(FATAL_ERROR "missing Web Core header: drivers/cipher.h")
endif()
if(NOT EXISTS "${_prefix}/include/csilk/core/plugin_spi.h")
  message(FATAL_ERROR "missing Web Core header: core/plugin_spi.h")
endif()
if(CSILK_ENABLE_VECTOR)
  if(NOT EXISTS "${_prefix}/include/csilk/drivers/vector.h")
    message(FATAL_ERROR "missing enabled optional header: drivers/vector.h")
  endif()
else()
  if(EXISTS "${_prefix}/include/csilk/drivers/vector.h")
    message(FATAL_ERROR "disabled optional header leaked into install prefix: drivers/vector.h")
  endif()
endif()
if(NOT CSILK_ENABLE_WORKFLOW AND EXISTS "${_prefix}/include/csilk/workflow/workflow.h")
  message(FATAL_ERROR "disabled optional header leaked into install prefix: workflow/workflow.h")
endif()
if(NOT CSILK_ENABLE_HTTP3 AND EXISTS "${_prefix}/include/csilk/protocols/h3.h")
  message(FATAL_ERROR "disabled optional header leaked into install prefix: protocols/h3.h")
endif()

# Verify pkg-config manifests for all enabled modules and core isolation.
set(_pc_dir "")
file(GLOB _pc_dir_candidates LIST_DIRECTORIES true "${_prefix}/lib*/pkgconfig")
foreach(_cand IN LISTS _pc_dir_candidates)
  if(IS_DIRECTORY "${_cand}" AND EXISTS "${_cand}/csilk.pc")
    set(_pc_dir "${_cand}")
    break()
  endif()
endforeach()
if(NOT _pc_dir)
  message(FATAL_ERROR "missing installed pkgconfig directory with csilk.pc under ${_prefix}")
endif()

set(_expected_pc_modules
    csilk
    csilk-base
    csilk-runtime
    csilk-http
    csilk-app
)
set(_optional_pc_flags
    CSILK_ENABLE_HTTP3
    CSILK_ENABLE_MCP
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_WASM
    CSILK_ENABLE_MQ
    CSILK_ENABLE_DB
    CSILK_ENABLE_VECTOR
    CSILK_ENABLE_AI
    CSILK_ENABLE_PERM
    CSILK_ENABLE_WORKFLOW
    CSILK_ENABLE_OBSERVABILITY
    CSILK_ENABLE_CSV
)
set(_optional_pc_names
    csilk-h3
    csilk-mcp
    csilk-grpc
    csilk-wasm
    csilk-mq
    csilk-db
    csilk-vector
    csilk-ai
    csilk-permission
    csilk-workflow
    csilk-observability
    csilk-csv
)

foreach(_mod IN LISTS _expected_pc_modules)
  if(NOT EXISTS "${_pc_dir}/${_mod}.pc")
    message(FATAL_ERROR "missing expected pkg-config file: ${_pc_dir}/${_mod}.pc")
  endif()
endforeach()

file(READ "${_pc_dir}/csilk.pc" _csilk_pc_content)
if(NOT _csilk_pc_content MATCHES "Requires:([^\n]*)")
  message(FATAL_ERROR "csilk.pc is missing Requires line:\n${_csilk_pc_content}")
endif()
set(_csilk_pc_requires "${CMAKE_MATCH_1}")

foreach(_flag _pc_name IN ZIP_LISTS _optional_pc_flags _optional_pc_names)
  if(${_flag})
    if(NOT EXISTS "${_pc_dir}/${_pc_name}.pc")
      message(FATAL_ERROR "missing enabled module pkg-config file: ${_pc_dir}/${_pc_name}.pc")
    endif()
    if(NOT _csilk_pc_requires MATCHES "(^|[ \t])${_pc_name}([ \t]|$)")
      message(FATAL_ERROR "csilk.pc Requires missing enabled module '${_pc_name}': Requires:${_csilk_pc_requires}")
    endif()
  else()
    if(EXISTS "${_pc_dir}/${_pc_name}.pc")
      message(FATAL_ERROR "unexpected disabled module pkg-config file: ${_pc_dir}/${_pc_name}.pc")
    endif()
    if(_csilk_pc_requires MATCHES "(^|[ \t])${_pc_name}([ \t]|$)")
      message(FATAL_ERROR "csilk.pc Requires contains disabled module '${_pc_name}': Requires:${_csilk_pc_requires}")
    endif()
  endif()
endforeach()

if(NOT CSILK_ENABLE_DB)
  if(_csilk_pc_content MATCHES "sqlite3")
    message(FATAL_ERROR "csilk.pc must not reference sqlite3 when CSILK_ENABLE_DB=OFF:\n${_csilk_pc_content}")
  endif()
endif()
if(NOT CSILK_ENABLE_AI AND NOT CSILK_ENABLE_VECTOR AND NOT CSILK_ENABLE_MCP)
  if(_csilk_pc_content MATCHES "curl")
    message(FATAL_ERROR "csilk.pc must not reference curl when AI/Vector/MCP are OFF:\n${_csilk_pc_content}")
  endif()
endif()
if(CSILK_ENABLE_CSV)
  if(NOT _csilk_pc_content MATCHES "-DCSILK_HAS_CSV=1")
    message(FATAL_ERROR "csilk.pc missing -DCSILK_HAS_CSV=1 when CSILK_ENABLE_CSV=ON:\n${_csilk_pc_content}")
  endif()
else()
  if(_csilk_pc_content MATCHES "CSILK_HAS_CSV")
    message(FATAL_ERROR "csilk.pc must not define CSILK_HAS_CSV when CSILK_ENABLE_CSV=OFF:\n${_csilk_pc_content}")
  endif()
endif()

file(GLOB _installed_csilk_pcs "${_pc_dir}/csilk*.pc")
foreach(_pc_file IN LISTS _installed_csilk_pcs)
  file(READ "${_pc_file}" _pc_body)
  if(_pc_body MATCHES "@[A-Za-z0-9_]+@")
    message(FATAL_ERROR "unexpanded CMake placeholder in ${_pc_file}:\n${_pc_body}")
  endif()
endforeach()

find_program(_pkg_config_exe pkg-config)
if(_pkg_config_exe AND NOT CSILK_USE_URING)
  execute_process(
      COMMAND "${CMAKE_COMMAND}" -E env "PKG_CONFIG_PATH=${_pc_dir}" "${_pkg_config_exe}" --cflags --libs csilk
      RESULT_VARIABLE _pc_res
      OUTPUT_VARIABLE _pc_out
      ERROR_VARIABLE _pc_err
  )
  if(NOT _pc_res EQUAL 0)
    message(FATAL_ERROR "pkg-config --cflags --libs csilk failed:\n${_pc_out}\n${_pc_err}")
  endif()
  execute_process(
      COMMAND "${CMAKE_COMMAND}" -E env "PKG_CONFIG_PATH=${_pc_dir}" "${_pkg_config_exe}" --static --libs csilk
      RESULT_VARIABLE _pc_static_res
      OUTPUT_VARIABLE _pc_static_out
      ERROR_VARIABLE _pc_static_err
  )
  if(NOT _pc_static_res EQUAL 0)
    message(FATAL_ERROR "pkg-config --static --libs csilk failed:\n${_pc_static_out}\n${_pc_static_err}")
  endif()
endif()

if(NOT CSILK_ENABLE_VECTOR AND DEFINED CSILK_SOURCE_DIR)
  file(GLOB _vec_ext_srcs
      "${CSILK_SOURCE_DIR}/src/modules/vector/*.c"
      "${CSILK_SOURCE_DIR}/src/modules/vector/*.h")
  file(MAKE_DIRECTORY
      "${_consumer}/ext_vector/src"
      "${_consumer}/ext_vector/modules/common"
      "${_consumer}/ext_vector/include/csilk/drivers")
  file(COPY ${_vec_ext_srcs} DESTINATION "${_consumer}/ext_vector/src")
  file(COPY "${CSILK_SOURCE_DIR}/src/modules/common/curl_common.h"
      DESTINATION "${_consumer}/ext_vector/modules/common")
  file(COPY "${CSILK_SOURCE_DIR}/include/csilk/drivers/vector.h"
      DESTINATION "${_consumer}/ext_vector/include/csilk/drivers")
endif()

if(NOT CSILK_ENABLE_MQ AND NOT CSILK_ENABLE_AI AND DEFINED CSILK_SOURCE_DIR)
  file(GLOB _raft_ext_srcs
      "${CSILK_SOURCE_DIR}/src/modules/mq/raft/*.c"
      "${CSILK_SOURCE_DIR}/src/modules/mq/raft/*.h")
  file(MAKE_DIRECTORY
      "${_consumer}/ext_raft/src"
      "${_consumer}/ext_raft/modules/common"
      "${_consumer}/ext_raft/include/csilk/messaging"
      "${_consumer}/ext_raft/include/csilk/workflow"
      "${_consumer}/ext_raft/include/csilk/drivers/ai")
  file(COPY ${_raft_ext_srcs} DESTINATION "${_consumer}/ext_raft/src")
  file(COPY
      "${CSILK_SOURCE_DIR}/src/modules/common/wal.h"
      "${CSILK_SOURCE_DIR}/src/modules/common/wal.c"
      "${CSILK_SOURCE_DIR}/src/modules/common/wal_uring.c"
      DESTINATION "${_consumer}/ext_raft/modules/common")
  file(COPY
      "${CSILK_SOURCE_DIR}/include/csilk/messaging/raft.h"
      "${CSILK_SOURCE_DIR}/include/csilk/messaging/raft_wal.h"
      "${CSILK_SOURCE_DIR}/include/csilk/messaging/wal_uring.h"
      DESTINATION "${_consumer}/ext_raft/include/csilk/messaging")
  file(COPY
      "${CSILK_SOURCE_DIR}/include/csilk/workflow/dsl.h"
      "${CSILK_SOURCE_DIR}/include/csilk/workflow/workflow.h"
      "${CSILK_SOURCE_DIR}/include/csilk/workflow/grid.h"
      DESTINATION "${_consumer}/ext_raft/include/csilk/workflow")
  file(COPY
      "${CSILK_SOURCE_DIR}/include/csilk/drivers/ai.h"
      "${CSILK_SOURCE_DIR}/include/csilk/drivers/vector.h"
      DESTINATION "${_consumer}/ext_raft/include/csilk/drivers")
  file(COPY "${CSILK_SOURCE_DIR}/include/csilk/drivers/ai/tool_registry.h"
      DESTINATION "${_consumer}/ext_raft/include/csilk/drivers/ai")

  file(GLOB _ai_ext_srcs
      "${CSILK_SOURCE_DIR}/src/modules/ai/*.c"
      "${CSILK_SOURCE_DIR}/src/modules/ai/*.h")
  file(GLOB _ai_ext_hdrs "${CSILK_SOURCE_DIR}/include/csilk/drivers/ai/*.h")
  file(MAKE_DIRECTORY
      "${_consumer}/ext_ai/src"
      "${_consumer}/ext_ai/modules/common"
      "${_consumer}/ext_ai/include/csilk/drivers/ai")
  file(COPY ${_ai_ext_srcs} DESTINATION "${_consumer}/ext_ai/src")
  file(COPY "${CSILK_SOURCE_DIR}/src/modules/common/curl_common.h"
      DESTINATION "${_consumer}/ext_ai/modules/common")
  file(COPY "${CSILK_SOURCE_DIR}/include/csilk/drivers/ai.h"
      DESTINATION "${_consumer}/ext_ai/include/csilk/drivers")
  file(COPY ${_ai_ext_hdrs} DESTINATION "${_consumer}/ext_ai/include/csilk/drivers/ai")
endif()

if(CSILK_ENABLE_MQ AND DEFINED CSILK_SOURCE_DIR)
  file(GLOB _stack_vec_srcs
      "${CSILK_SOURCE_DIR}/src/modules/vector/*.c"
      "${CSILK_SOURCE_DIR}/src/modules/vector/*.h")
  file(GLOB _stack_ai_srcs
      "${CSILK_SOURCE_DIR}/src/modules/ai/*.c"
      "${CSILK_SOURCE_DIR}/src/modules/ai/*.h")
  file(GLOB _stack_mcp_srcs
      "${CSILK_SOURCE_DIR}/src/modules/mcp/*.c"
      "${CSILK_SOURCE_DIR}/src/modules/mcp/*.h")
  file(MAKE_DIRECTORY
      "${_consumer}/ext_ai_stack/vector"
      "${_consumer}/ext_ai_stack/ai"
      "${_consumer}/ext_ai_stack/workflow"
      "${_consumer}/ext_ai_stack/mcp"
      "${_consumer}/ext_ai_stack/modules/common")
  file(COPY ${_stack_vec_srcs} DESTINATION "${_consumer}/ext_ai_stack/vector")
  file(COPY ${_stack_ai_srcs} DESTINATION "${_consumer}/ext_ai_stack/ai")
  file(COPY "${CSILK_SOURCE_DIR}/src/modules/workflow/"
      DESTINATION "${_consumer}/ext_ai_stack/workflow"
      FILES_MATCHING PATTERN "*.c" PATTERN "*.h")
  file(COPY ${_stack_mcp_srcs} DESTINATION "${_consumer}/ext_ai_stack/mcp")
  file(COPY
      "${CSILK_SOURCE_DIR}/src/modules/common/curl_common.h"
      "${CSILK_SOURCE_DIR}/src/modules/common/wal.h"
      DESTINATION "${_consumer}/ext_ai_stack/modules/common")
endif()

file(WRITE "${_consumer}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.17)
project(csilk_package_consumer C)
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(csilk CONFIG REQUIRED)

foreach(_cfg_flag IN ITEMS
    CSILK_BUILD_SHARED
    CSILK_USE_URING
    CSILK_ENABLE_DB
    CSILK_ENABLE_MQ
    CSILK_ENABLE_AI
    CSILK_ENABLE_VECTOR
    CSILK_ENABLE_MCP
    CSILK_ENABLE_WORKFLOW
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_WASM
    CSILK_ENABLE_PERM
    CSILK_ENABLE_HTTP3
    CSILK_ENABLE_OBSERVABILITY
    CSILK_ENABLE_CSV
    CSILK_NEED_CURL)
  if(NOT DEFINED ${_cfg_flag})
    message(FATAL_ERROR "csilk-config.cmake did not define ${_cfg_flag}")
  endif()
  if(DEFINED CSILK_EXPECTED_${_cfg_flag})
    if((${_cfg_flag} AND NOT CSILK_EXPECTED_${_cfg_flag}) OR (NOT ${_cfg_flag} AND CSILK_EXPECTED_${_cfg_flag}))
      message(FATAL_ERROR "csilk-config.cmake ${_cfg_flag}='${${_cfg_flag}}' != expected '${CSILK_EXPECTED_${_cfg_flag}}'")
    endif()
  endif()
endforeach()

set(_required_targets
    csilk::csilk
    csilk::base
    csilk::runtime
    csilk::http
    csilk::app)
if(CSILK_BUILD_SHARED)
  list(APPEND _required_targets
      csilk::base_shared
      csilk::runtime_shared
      csilk::http_shared
      csilk::app_shared
      csilk::shared)
endif()

set(_optional_flags
    CSILK_ENABLE_PERM
    CSILK_ENABLE_DB
    CSILK_ENABLE_VECTOR
    CSILK_ENABLE_AI
    CSILK_ENABLE_MQ
    CSILK_ENABLE_WORKFLOW
    CSILK_ENABLE_HTTP3
    CSILK_ENABLE_MCP
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_WASM
    CSILK_ENABLE_OBSERVABILITY
    CSILK_ENABLE_CSV)
set(_optional_aliases
    permission
    db
    vector
    ai
    mq
    workflow
    h3
    mcp
    grpc
    wasm
    observability
    csv)

foreach(_flag _alias IN ZIP_LISTS _optional_flags _optional_aliases)
  if(${_flag})
    list(APPEND _required_targets csilk::${_alias})
    if(CSILK_BUILD_SHARED)
      list(APPEND _required_targets csilk::${_alias}_shared)
    endif()
  else()
    if(TARGET csilk::${_alias})
      message(FATAL_ERROR "unexpected disabled module target exposed: csilk::${_alias}")
    endif()
    if(TARGET csilk::${_alias}_shared)
      message(FATAL_ERROR "unexpected disabled shared module target exposed: csilk::${_alias}_shared")
    endif()
  endif()
endforeach()

if(CSILK_ENABLE_HTTP3)
  list(APPEND _required_targets csilk::ngtcp2 csilk::nghttp3)
endif()
if(CSILK_ENABLE_WASM)
  list(APPEND _required_targets csilk::vmlib vmlib)
endif()

foreach(_target IN LISTS _required_targets)
  if(NOT TARGET ${_target})
    message(FATAL_ERROR "missing exported target: ${_target}")
  endif()
endforeach()

if(CSILK_BUILD_SHARED)
  get_target_property(_shared_iface_libs csilk::csilk_shared INTERFACE_LINK_LIBRARIES)
  get_target_property(_shared_iface_defs csilk::csilk_shared INTERFACE_COMPILE_DEFINITIONS)
  if(CSILK_USE_URING)
    if(NOT _shared_iface_libs MATCHES "(^|;)(csilk::)?uring($|;)")
      message(FATAL_ERROR "csilk::shared missing PUBLIC uring in INTERFACE_LINK_LIBRARIES: ${_shared_iface_libs}")
    endif()
  else()
    if(NOT _shared_iface_libs MATCHES "(^|;)csilk::libuv($|;)")
      message(FATAL_ERROR "csilk::shared missing PUBLIC csilk::libuv in INTERFACE_LINK_LIBRARIES: ${_shared_iface_libs}")
    endif()
    if(NOT _shared_iface_defs MATCHES "(^|;)CSILK_USE_LIBUV($|;)")
      message(FATAL_ERROR "csilk::shared missing PUBLIC CSILK_USE_LIBUV in INTERFACE_COMPILE_DEFINITIONS: ${_shared_iface_defs}")
    endif()
  endif()
endif()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/consumer.c" [==[
#include <stddef.h>
#include "csilk/core/server/server.h"

int main(void) {
    csilk_arena_t *arena = csilk_arena_new(0);
    if (arena == NULL) {
        return 1;
    }
    void *memory = csilk_arena_alloc(arena, sizeof(size_t));
    csilk_arena_free(arena);
    return memory == NULL;
}
]==])

add_executable(csilk_package_consumer "${CMAKE_CURRENT_BINARY_DIR}/consumer.c")
target_link_libraries(csilk_package_consumer PRIVATE csilk::base)
if(USE_ASAN)
  target_compile_options(csilk_package_consumer PRIVATE -fsanitize=address)
endif()

if(CSILK_ENABLE_VECTOR)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/plugin_vector.c" [==[
#include <stddef.h>
#include <stdlib.h>
#include "csilk/drivers/vector.h"

static void* smoke_init(const char* endpoint, const char* api_key) {
    (void)api_key;
    return endpoint ? malloc(1) : NULL;
}
static int smoke_upsert(void* s, const char* c, const csilk_vector_point_t* p, size_t n) {
    (void)s; (void)c; (void)p; (void)n;
    return 0;
}
static int smoke_search(void* s, const char* c, const float* v, size_t d, int l, csilk_vector_search_response_t* r) {
    (void)s; (void)c; (void)v; (void)d; (void)l; (void)r;
    return 0;
}
static void smoke_free(void* s) {
    free(s);
}

static const csilk_vector_db_driver_t g_smoke_driver = {
    .name = "smoke_ext",
    .init = smoke_init,
    .upsert = smoke_upsert,
    .search = smoke_search,
    .free = smoke_free,
};

int main(void) {
    csilk_vector_db_register_driver(&g_smoke_driver);
    csilk_vector_db_t* db = csilk_vector_db_new("smoke_ext", "http://127.0.0.1", NULL);
    if (!db) {
        return 1;
    }
    csilk_vector_db_free(db);
    return 0;
}
]==])
  add_executable(csilk_vector_plugin_consumer "${CMAKE_CURRENT_BINARY_DIR}/plugin_vector.c")
  target_compile_definitions(csilk_vector_plugin_consumer PRIVATE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
  target_link_libraries(csilk_vector_plugin_consumer PRIVATE csilk::vector)
  if(USE_ASAN)
    target_compile_options(csilk_vector_plugin_consumer PRIVATE -fsanitize=address)
  endif()
endif()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/plugin_spi_consumer.c" [==[
#include <assert.h>
#include <stddef.h>
#include "csilk/core/ctx/context.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/server/server.h"

static int g_spi_teardown_calls = 0;

static void spi_metrics_cb(csilk_ctx_t* c, csilk_metrics_emit_fn emit, void* writer) {
    (void)c; (void)emit; (void)writer;
}
static csilk_json_t* spi_admin_stats_cb(csilk_ctx_t* c) {
    (void)c;
    return NULL;
}
static void spi_admin_mon_cb(csilk_ctx_t* c) {
    (void)c;
}
static void spi_route_cb(csilk_ctx_t* c) {
    (void)c;
}
static void spi_teardown_cb(csilk_server_t* server) {
    (void)server;
    g_spi_teardown_calls++;
}

int main(void) {
    static const int v1 = 11;
    static const int v2 = 22;

    assert(csilk_plugin_register_capability("ext.pkg.cap", &v1) == 0);
    assert(csilk_plugin_get_capability("ext.pkg.cap") == &v1);
    assert(csilk_plugin_register_capability("ext.pkg.cap", &v2) == 0);
    assert(csilk_plugin_get_capability("ext.pkg.cap") == &v2);
    assert(csilk_plugin_register_capability("ext.pkg.cap", NULL) == 0);
    assert(csilk_plugin_get_capability("ext.pkg.cap") == NULL);

    assert(csilk_obs_register_metrics("ext_pkg_mod", spi_metrics_cb) == 0);
    assert(csilk_obs_register_admin_stats("ext_pkg_mod", spi_admin_stats_cb) == 0);
    assert(csilk_obs_register_admin_monitor("ext_pkg_mod", spi_admin_mon_cb, spi_admin_mon_cb) == 0);
    assert(csilk_obs_register_route("ext_pkg_route", "GET", "/_ext_pkg", spi_route_cb) == 0);

    csilk_server_t* srv = csilk_server_new(NULL);
    assert(srv != NULL);
    int payload = 99;
    assert(csilk_server_set_ext(srv, "ext.pkg.slot", &payload, spi_teardown_cb) == 0);
    assert(csilk_server_get_ext(srv, "ext.pkg.slot") == &payload);
    csilk_server_free(srv);
    assert(g_spi_teardown_calls == 1);

    assert(csilk_ctx_ref(NULL) == -1);
    csilk_ctx_unref(NULL);
    assert(csilk_dispatch_try(NULL, NULL, NULL) == -1);
    return 0;
}
]==])
add_executable(csilk_plugin_spi_consumer "${CMAKE_CURRENT_BINARY_DIR}/plugin_spi_consumer.c")
if(CSILK_BUILD_SHARED)
  target_link_libraries(csilk_plugin_spi_consumer PRIVATE csilk::shared)
  if(DEFINED CSILK_TEST_PREFIX)
    set_target_properties(csilk_plugin_spi_consumer PROPERTIES
        BUILD_RPATH "${CSILK_TEST_PREFIX}/lib;${CSILK_TEST_PREFIX}/lib64")
  endif()
else()
  target_link_libraries(csilk_plugin_spi_consumer PRIVATE csilk::http)
endif()
if(USE_ASAN)
  target_compile_options(csilk_plugin_spi_consumer PRIVATE -fsanitize=address)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ext_vector")
  find_package(CURL QUIET)
  if(TARGET CURL::libcurl)
    file(GLOB EXT_VECTOR_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/ext_vector/src/*.c")
    add_library(ext_csilk_vector STATIC ${EXT_VECTOR_SRCS})
    target_compile_definitions(ext_csilk_vector
        PRIVATE _GNU_SOURCE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
    target_include_directories(ext_csilk_vector
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/ext_vector"
        PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/ext_vector/include")
    target_link_libraries(ext_csilk_vector
        PUBLIC csilk::base
        PRIVATE csilk::runtime CURL::libcurl)
    if(NOT APPLE AND NOT WIN32)
      target_link_libraries(ext_csilk_vector PRIVATE m)
    endif()
    if(USE_ASAN)
      target_compile_options(ext_csilk_vector PRIVATE -fsanitize=address)
    endif()

    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ext_vector_smoke.c" [==[
#include <assert.h>
#include <stddef.h>
#include <string.h>
#include "csilk/drivers/vector.h"

int main(void) {
    csilk_vector_db_t* db = csilk_vector_db_new_embedded(3, 1);
    assert(db != NULL);

    float vec[3] = {1.0f, 0.0f, 0.5f};
    csilk_vector_point_t pt = {
        .id = "ext_vec_1",
        .vector = vec,
        .dimension = 3,
        .payload = NULL,
    };
    assert(csilk_vector_db_upsert(db, "default", &pt, 1) == 0);

    csilk_vector_search_response_t res;
    memset(&res, 0, sizeof(res));
    assert(csilk_vector_db_search(db, "default", vec, 3, 1, &res) == 0);
    assert(res.count == 1);
    assert(res.results != NULL);
    assert(strcmp(res.results[0].id, "ext_vec_1") == 0);

    csilk_vector_search_response_free(&res);
    csilk_vector_db_free(db);
    return 0;
}
]==])
    add_executable(csilk_ext_vector_smoke "${CMAKE_CURRENT_BINARY_DIR}/ext_vector_smoke.c")
    target_compile_definitions(csilk_ext_vector_smoke PRIVATE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
    target_link_libraries(csilk_ext_vector_smoke PRIVATE ext_csilk_vector)
    if(USE_ASAN)
      target_compile_options(csilk_ext_vector_smoke PRIVATE -fsanitize=address)
    endif()
  endif()
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ext_raft")
  file(GLOB EXT_RAFT_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/ext_raft/src/*.c")
  list(APPEND EXT_RAFT_SRCS
      "${CMAKE_CURRENT_SOURCE_DIR}/ext_raft/modules/common/wal.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/ext_raft/modules/common/wal_uring.c")
  add_library(ext_csilk_raft STATIC ${EXT_RAFT_SRCS})
  target_compile_definitions(ext_csilk_raft
      PRIVATE _GNU_SOURCE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
  target_include_directories(ext_csilk_raft
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/ext_raft"
      PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/ext_raft/include")
  target_link_libraries(ext_csilk_raft
      PUBLIC csilk::base
      PRIVATE csilk::runtime Threads::Threads)
  if(NOT APPLE AND NOT WIN32)
    target_link_libraries(ext_csilk_raft PRIVATE m)
  endif()
  if(USE_ASAN)
    target_compile_options(ext_csilk_raft PRIVATE -fsanitize=address)
  endif()

  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ext_raft_smoke.c" [==[
#include <assert.h>
#include <stddef.h>
#include "csilk/messaging/raft.h"

int main(void) {
    csilk_raft_config_t cfg = {
        .node_id = 1,
        .cluster_size = 1,
        .wal_dir = NULL,
    };
    csilk_raft_node_t* node = csilk_raft_node_new(&cfg);
    assert(node != NULL);
    csilk_raft_node_free(node);
    return 0;
}
]==])
  add_executable(csilk_ext_raft_smoke "${CMAKE_CURRENT_BINARY_DIR}/ext_raft_smoke.c")
  target_compile_definitions(csilk_ext_raft_smoke PRIVATE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
  target_link_libraries(csilk_ext_raft_smoke PRIVATE ext_csilk_raft)
  if(USE_ASAN)
    target_compile_options(csilk_ext_raft_smoke PRIVATE -fsanitize=address)
  endif()
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai")
  find_package(CURL QUIET)
  if(TARGET CURL::libcurl)
    file(GLOB EXT_AI_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai/src/*.c")
    add_library(ext_csilk_ai STATIC ${EXT_AI_SRCS})
    target_compile_definitions(ext_csilk_ai
        PRIVATE _GNU_SOURCE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
    target_include_directories(ext_csilk_ai
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai"
        PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai/include")
    target_link_libraries(ext_csilk_ai
        PUBLIC csilk::http csilk::base
        PRIVATE csilk::runtime CURL::libcurl)
    if(NOT APPLE AND NOT WIN32)
      target_link_libraries(ext_csilk_ai PRIVATE m ${CMAKE_DL_LIBS})
    endif()
    if(USE_ASAN)
      target_compile_options(ext_csilk_ai PRIVATE -fsanitize=address)
    endif()

    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ext_ai_smoke.c" [==[
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "csilk/drivers/ai/tool_registry.h"

static char* smoke_echo_tool(const char* args_json, void* user_data) {
    (void)args_json;
    (void)user_data;
    return strdup("{\"ok\":true}");
}

int main(void) {
    csilk_ai_tool_registry_t* reg = csilk_ai_tool_registry_new();
    assert(reg != NULL);
    assert(csilk_ai_tool_registry_register(reg, "echo", "Echo smoke tool", NULL, smoke_echo_tool, NULL) == 0);
    assert(csilk_ai_tool_registry_get_count(reg) == 1);
    char* out = csilk_ai_tool_dispatch(reg, "echo", "{}");
    assert(out != NULL && strcmp(out, "{\"ok\":true}") == 0);
    free(out);
    assert(csilk_ai_tool_registry_unregister(reg, "echo") == 0);
    csilk_ai_tool_registry_free(reg);
    return 0;
}
]==])
    add_executable(csilk_ext_ai_smoke "${CMAKE_CURRENT_BINARY_DIR}/ext_ai_smoke.c")
    target_compile_definitions(csilk_ext_ai_smoke PRIVATE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
    target_link_libraries(csilk_ext_ai_smoke PRIVATE ext_csilk_ai)
    if(USE_ASAN)
      target_compile_options(csilk_ext_ai_smoke PRIVATE -fsanitize=address)
    endif()
  endif()
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai_stack")
  find_package(CURL QUIET)
  if(TARGET CURL::libcurl AND TARGET csilk::mq AND TARGET csilk::yaml)
    file(GLOB_RECURSE EXT_AI_STACK_SRCS
        "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai_stack/vector/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai_stack/ai/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai_stack/workflow/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai_stack/mcp/*.c")
    add_library(ext_csilk_ai_stack STATIC ${EXT_AI_STACK_SRCS})
    target_compile_definitions(ext_csilk_ai_stack
        PRIVATE _GNU_SOURCE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
    target_include_directories(ext_csilk_ai_stack
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/ext_ai_stack")
    target_link_libraries(ext_csilk_ai_stack
        PUBLIC csilk::app csilk::http csilk::runtime csilk::base csilk::mq
        PRIVATE csilk::yaml CURL::libcurl)
    if(NOT APPLE AND NOT WIN32)
      target_link_libraries(ext_csilk_ai_stack PRIVATE m ${CMAKE_DL_LIBS})
    endif()
    if(USE_ASAN)
      target_compile_options(ext_csilk_ai_stack PRIVATE -fsanitize=address)
    endif()

    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ext_ai_stack_smoke.c" [==[
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "csilk/app/app.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/drivers/ai/tool_registry.h"
#include "csilk/drivers/vector.h"
#include "csilk/protocols/mcp.h"
#include "csilk/workflow/workflow.h"

static char* stack_tool(const char* args_json, void* user_data) {
    (void)args_json; (void)user_data;
    return strdup("{\"stack\":true}");
}
static csilk_data_t* stack_node(csilk_wf_ctx_t* ctx, csilk_data_t* in, void* ud) {
    (void)ctx; (void)ud;
    return in;
}

int main(void) {
    /* 1. Vector */
    csilk_vector_db_t* vdb = csilk_vector_db_new_embedded(3, 1);
    assert(vdb != NULL);
    float vec[3] = {1.0f, 0.0f, 0.5f};
    csilk_vector_point_t pt = {.id = "p1", .vector = vec, .dimension = 3, .payload = NULL};
    assert(csilk_vector_db_upsert(vdb, "default", &pt, 1) == 0);
    csilk_vector_search_response_t vres;
    memset(&vres, 0, sizeof(vres));
    assert(csilk_vector_db_search(vdb, "default", vec, 3, 1, &vres) == 0);
    assert(vres.count == 1 && strcmp(vres.results[0].id, "p1") == 0);
    csilk_vector_search_response_free(&vres);
    csilk_vector_db_free(vdb);

    /* 2. AI tool registry */
    csilk_ai_tool_registry_t* reg = csilk_ai_tool_registry_new();
    assert(reg != NULL);
    assert(csilk_ai_tool_registry_register(reg, "ping", "Stack ping", NULL, stack_tool, NULL) == 0);
    char* out = csilk_ai_tool_dispatch(reg, "ping", "{}");
    assert(out != NULL && strcmp(out, "{\"stack\":true}") == 0);
    free(out);
    csilk_ai_tool_registry_free(reg);

    /* 3. Workflow DAG */
    csilk_wf_t* wf = csilk_wf_new("ext_stack_wf");
    assert(wf != NULL);
    assert(csilk_wf_add(wf, "n1", stack_node, NULL) != NULL);
    csilk_wf_free(wf);

    /* 4. MCP Server + Plugin SPI server extension slot */
    csilk_app_t* app = csilk_app_new(NULL);
    assert(app != NULL);
    csilk_mcp_server_t* mcp = csilk_mcp_server_new("ext-mcp", "1.0");
    assert(mcp != NULL);
    assert(csilk_mcp_server_bind_app(mcp, app, "/mcp") == 0);
    assert(csilk_server_get_ext(csilk_app_server(app), "mcp") == mcp);
    csilk_mcp_server_free(mcp);
    csilk_app_free(app);
    return 0;
}
]==])
    add_executable(csilk_ext_ai_stack_smoke "${CMAKE_CURRENT_BINARY_DIR}/ext_ai_stack_smoke.c")
    target_compile_definitions(csilk_ext_ai_stack_smoke PRIVATE CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)
    target_link_libraries(csilk_ext_ai_stack_smoke PRIVATE ext_csilk_ai_stack)
    if(USE_ASAN)
      target_compile_options(csilk_ext_ai_stack_smoke PRIVATE -fsanitize=address)
    endif()
  endif()
endif()
]=])

set(_consumer_cmake_args
    -S "${_consumer}"
    -B "${_consumer}/build"
    "-DCSILK_TEST_PREFIX=${_prefix}"
)
if(DEFINED CMAKE_PREFIX_PATH AND CMAKE_PREFIX_PATH)
  list(APPEND _consumer_cmake_args "-DCMAKE_PREFIX_PATH=${_prefix};${CMAKE_PREFIX_PATH}")
else()
  list(APPEND _consumer_cmake_args "-DCMAKE_PREFIX_PATH=${_prefix}")
endif()
if(DEFINED CMAKE_C_COMPILER AND CMAKE_C_COMPILER)
  list(APPEND _consumer_cmake_args "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}")
endif()
if(DEFINED CMAKE_BUILD_TYPE AND CMAKE_BUILD_TYPE)
  list(APPEND _consumer_cmake_args "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}")
endif()
if(DEFINED USE_ASAN AND USE_ASAN)
  list(APPEND _consumer_cmake_args "-DUSE_ASAN=${USE_ASAN}")
endif()
foreach(_flag IN ITEMS
    CSILK_BUILD_SHARED
    CSILK_USE_URING
    CSILK_ENABLE_DB
    CSILK_ENABLE_MQ
    CSILK_ENABLE_AI
    CSILK_ENABLE_VECTOR
    CSILK_ENABLE_MCP
    CSILK_ENABLE_WORKFLOW
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_WASM
    CSILK_ENABLE_PERM
    CSILK_ENABLE_HTTP3
    CSILK_ENABLE_OBSERVABILITY
    CSILK_ENABLE_CSV)
  if(DEFINED ${_flag})
    list(APPEND _consumer_cmake_args "-DCSILK_EXPECTED_${_flag}=${${_flag}}")
  endif()
endforeach()

execute_process(
    COMMAND "${CMAKE_COMMAND}" ${_consumer_cmake_args}
    RESULT_VARIABLE _configure_result
    OUTPUT_VARIABLE _configure_output
    ERROR_VARIABLE _configure_error
)
if(NOT _configure_result EQUAL 0)
  message(FATAL_ERROR "package consumer configure failed:\n${_configure_output}\n${_configure_error}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${_consumer}/build" --parallel
    RESULT_VARIABLE _build_result
    OUTPUT_VARIABLE _build_output
    ERROR_VARIABLE _build_error
)
if(NOT _build_result EQUAL 0)
  message(FATAL_ERROR "package consumer build failed:\n${_build_output}\n${_build_error}")
endif()

if(CSILK_ENABLE_VECTOR)
  execute_process(
      COMMAND "${_consumer}/build/csilk_vector_plugin_consumer"
      RESULT_VARIABLE _vec_plugin_rc
      OUTPUT_VARIABLE _vec_plugin_out
      ERROR_VARIABLE _vec_plugin_err
  )
  if(NOT _vec_plugin_rc EQUAL 0)
    message(FATAL_ERROR "out-of-tree vector plugin consumer failed (rc=${_vec_plugin_rc}):\n${_vec_plugin_out}\n${_vec_plugin_err}")
  endif()
endif()

execute_process(
    COMMAND "${_consumer}/build/csilk_plugin_spi_consumer"
    RESULT_VARIABLE _spi_consumer_rc
    OUTPUT_VARIABLE _spi_consumer_out
    ERROR_VARIABLE _spi_consumer_err
)
if(NOT _spi_consumer_rc EQUAL 0)
  message(FATAL_ERROR "out-of-tree plugin SPI consumer failed (rc=${_spi_consumer_rc}):\n${_spi_consumer_out}\n${_spi_consumer_err}")
endif()

if(EXISTS "${_consumer}/build/csilk_ext_vector_smoke")
  execute_process(
      COMMAND "${_consumer}/build/csilk_ext_vector_smoke"
      RESULT_VARIABLE _ext_vec_rc
      OUTPUT_VARIABLE _ext_vec_out
      ERROR_VARIABLE _ext_vec_err
  )
  if(NOT _ext_vec_rc EQUAL 0)
    message(FATAL_ERROR "out-of-tree ext_csilk_vector smoke test failed (rc=${_ext_vec_rc}):\n${_ext_vec_out}\n${_ext_vec_err}")
  endif()
  message(STATUS "out-of-tree vector module standalone build + smoke run passed")
endif()

if(EXISTS "${_consumer}/build/csilk_ext_raft_smoke")
  execute_process(
      COMMAND "${_consumer}/build/csilk_ext_raft_smoke"
      RESULT_VARIABLE _ext_raft_rc
      OUTPUT_VARIABLE _ext_raft_out
      ERROR_VARIABLE _ext_raft_err
  )
  if(NOT _ext_raft_rc EQUAL 0)
    message(FATAL_ERROR "out-of-tree ext_csilk_raft smoke test failed (rc=${_ext_raft_rc}):\n${_ext_raft_out}\n${_ext_raft_err}")
  endif()
  message(STATUS "out-of-tree raft module standalone build + smoke run passed")
endif()

if(EXISTS "${_consumer}/build/csilk_ext_ai_smoke")
  execute_process(
      COMMAND "${_consumer}/build/csilk_ext_ai_smoke"
      RESULT_VARIABLE _ext_ai_rc
      OUTPUT_VARIABLE _ext_ai_out
      ERROR_VARIABLE _ext_ai_err
  )
  if(NOT _ext_ai_rc EQUAL 0)
    message(FATAL_ERROR "out-of-tree ext_csilk_ai smoke test failed (rc=${_ext_ai_rc}):\n${_ext_ai_out}\n${_ext_ai_err}")
  endif()
  message(STATUS "out-of-tree ai module standalone build + smoke run passed")
endif()

if(EXISTS "${_consumer}/build/csilk_ext_ai_stack_smoke")
  execute_process(
      COMMAND "${_consumer}/build/csilk_ext_ai_stack_smoke"
      RESULT_VARIABLE _ext_stack_rc
      OUTPUT_VARIABLE _ext_stack_out
      ERROR_VARIABLE _ext_stack_err
  )
  if(NOT _ext_stack_rc EQUAL 0)
    message(FATAL_ERROR "out-of-tree ext_csilk_ai_stack smoke test failed (rc=${_ext_stack_rc}):\n${_ext_stack_out}\n${_ext_stack_err}")
  endif()
  message(STATUS "out-of-tree combined ai/vector/workflow/mcp bundle build + smoke run passed")
endif()

message(STATUS "installed csilk package target contract passed")
