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
if(CSILK_ENABLE_GRPC)
  list(APPEND _install_targets csilk_grpc)
endif()
if(CSILK_ENABLE_PERM)
  list(APPEND _install_targets csilk_permission)
endif()
if(CSILK_ENABLE_DB)
  list(APPEND _install_targets csilk_db)
endif()
if(CSILK_ENABLE_MQ)
  list(APPEND _install_targets csilk_mq)
endif()
if(CSILK_ENABLE_OBSERVABILITY)
  list(APPEND _install_targets csilk_observability)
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
  if(CSILK_ENABLE_GRPC)
    list(APPEND _install_targets csilk_grpc_shared)
  endif()
  if(CSILK_ENABLE_PERM)
    list(APPEND _install_targets csilk_permission_shared)
  endif()
  if(CSILK_ENABLE_DB)
    list(APPEND _install_targets csilk_db_shared)
  endif()
  if(CSILK_ENABLE_MQ)
    list(APPEND _install_targets csilk_mq_shared)
  endif()
  if(CSILK_ENABLE_OBSERVABILITY)
    list(APPEND _install_targets csilk_observability_shared)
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
if(NOT CSILK_ENABLE_HTTP3 AND EXISTS "${_prefix}/include/csilk/protocols/h3.h")
  message(FATAL_ERROR "disabled optional header leaked into install prefix: protocols/h3.h")
endif()
if(NOT CSILK_ENABLE_DB AND EXISTS "${_prefix}/include/csilk/drivers/db.h")
  message(FATAL_ERROR "disabled optional header leaked into install prefix: drivers/db.h")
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
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_MQ
    CSILK_ENABLE_DB
    CSILK_ENABLE_PERM
    CSILK_ENABLE_OBSERVABILITY
)
set(_optional_pc_names
    csilk-h3
    csilk-grpc
    csilk-mq
    csilk-db
    csilk-permission
    csilk-observability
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
if(_csilk_pc_content MATCHES "curl")
  message(FATAL_ERROR "csilk.pc must not reference curl:\n${_csilk_pc_content}")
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

set(_verify_contrib OFF)
if(DEFINED CSILK_SOURCE_DIR
   AND EXISTS "${CSILK_SOURCE_DIR}/contrib/csv/CMakeLists.txt"
   AND EXISTS "${CSILK_SOURCE_DIR}/contrib/raft/CMakeLists.txt")
  set(_verify_contrib ON)
  set(_contrib_cmake_args
      "-DCSILK_BUILD_TESTS=OFF"
      "-DCSILK_BUILD_SHARED=${CSILK_BUILD_SHARED}"
  )
  if(DEFINED CMAKE_PREFIX_PATH AND CMAKE_PREFIX_PATH)
    list(APPEND _contrib_cmake_args "-DCMAKE_PREFIX_PATH=${_prefix};${CMAKE_PREFIX_PATH}")
  else()
    list(APPEND _contrib_cmake_args "-DCMAKE_PREFIX_PATH=${_prefix}")
  endif()
  if(DEFINED CMAKE_C_COMPILER AND CMAKE_C_COMPILER)
    list(APPEND _contrib_cmake_args "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}")
  endif()
  if(DEFINED CMAKE_BUILD_TYPE AND CMAKE_BUILD_TYPE)
    list(APPEND _contrib_cmake_args "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}")
  endif()
  if(DEFINED USE_ASAN AND USE_ASAN)
    list(APPEND _contrib_cmake_args "-DCMAKE_C_FLAGS=-fsanitize=address")
  endif()

  foreach(_contrib_pkg IN ITEMS csv raft)
    set(_contrib_bld "${CSILK_TEST_BINARY_DIR}/contrib_${_contrib_pkg}_build")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${CSILK_SOURCE_DIR}/contrib/${_contrib_pkg}" -B "${_contrib_bld}" ${_contrib_cmake_args}
        RESULT_VARIABLE _c_cfg_rc
        OUTPUT_VARIABLE _c_cfg_out
        ERROR_VARIABLE _c_cfg_err
    )
    if(NOT _c_cfg_rc EQUAL 0)
      message(FATAL_ERROR "contrib/${_contrib_pkg} configure failed:\n${_c_cfg_out}\n${_c_cfg_err}")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" --build "${_contrib_bld}" --parallel
        RESULT_VARIABLE _c_bld_rc
        OUTPUT_VARIABLE _c_bld_out
        ERROR_VARIABLE _c_bld_err
    )
    if(NOT _c_bld_rc EQUAL 0)
      message(FATAL_ERROR "contrib/${_contrib_pkg} build failed:\n${_c_bld_out}\n${_c_bld_err}")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" --install "${_contrib_bld}" --prefix "${_prefix}"
        RESULT_VARIABLE _c_inst_rc
        OUTPUT_VARIABLE _c_inst_out
        ERROR_VARIABLE _c_inst_err
    )
    if(NOT _c_inst_rc EQUAL 0)
      message(FATAL_ERROR "contrib/${_contrib_pkg} install failed:\n${_c_inst_out}\n${_c_inst_err}")
    endif()
  endforeach()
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
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_PERM
    CSILK_ENABLE_HTTP3
    CSILK_ENABLE_OBSERVABILITY)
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
    CSILK_ENABLE_MQ
    CSILK_ENABLE_HTTP3
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_OBSERVABILITY)
set(_optional_aliases
    permission
    db
    mq
    h3
    grpc
    observability)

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

if(CSILK_VERIFY_CONTRIB)
  find_package(csilk_csv CONFIG REQUIRED)
  find_package(csilk_raft CONFIG REQUIRED)

  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ext_csv_smoke.c" [==[
#include <assert.h>
#include <string.h>
#include "csilk/util/csv.h"

int main(void) {
    char buf[64];
    int n = csilk_csv_escape(buf, sizeof(buf), "a,b");
    assert(n > 0);
    assert(strcmp(buf, "\"a,b\"") == 0);
    return 0;
}
]==])
  add_executable(csilk_ext_csv_smoke "${CMAKE_CURRENT_BINARY_DIR}/ext_csv_smoke.c")
  target_link_libraries(csilk_ext_csv_smoke PRIVATE csilk_csv::csv)
  if(USE_ASAN)
    target_compile_options(csilk_ext_csv_smoke PRIVATE -fsanitize=address)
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
  target_link_libraries(csilk_ext_raft_smoke PRIVATE csilk_raft::raft)
  if(USE_ASAN)
    target_compile_options(csilk_ext_raft_smoke PRIVATE -fsanitize=address)
  endif()
endif()
]=])

set(_consumer_cmake_args
    -S "${_consumer}"
    -B "${_consumer}/build"
    "-DCSILK_TEST_PREFIX=${_prefix}"
    "-DCSILK_VERIFY_CONTRIB=${_verify_contrib}"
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
    CSILK_ENABLE_GRPC
    CSILK_ENABLE_PERM
    CSILK_ENABLE_HTTP3
    CSILK_ENABLE_OBSERVABILITY)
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

execute_process(
    COMMAND "${_consumer}/build/csilk_plugin_spi_consumer"
    RESULT_VARIABLE _spi_consumer_rc
    OUTPUT_VARIABLE _spi_consumer_out
    ERROR_VARIABLE _spi_consumer_err
)
if(NOT _spi_consumer_rc EQUAL 0)
  message(FATAL_ERROR "out-of-tree plugin SPI consumer failed (rc=${_spi_consumer_rc}):\n${_spi_consumer_out}\n${_spi_consumer_err}")
endif()

if(_verify_contrib)
  foreach(_contrib_smoke IN ITEMS csilk_ext_csv_smoke csilk_ext_raft_smoke)
    execute_process(
        COMMAND "${_consumer}/build/${_contrib_smoke}"
        RESULT_VARIABLE _smoke_rc
        OUTPUT_VARIABLE _smoke_out
        ERROR_VARIABLE _smoke_err
    )
    if(NOT _smoke_rc EQUAL 0)
      message(FATAL_ERROR "out-of-tree ${_contrib_smoke} failed (rc=${_smoke_rc}):\n${_smoke_out}\n${_smoke_err}")
    endif()
  endforeach()
  message(STATUS "contrib/csv and contrib/raft find_package + smoke run passed")
endif()

message(STATUS "installed csilk package target contract passed")
