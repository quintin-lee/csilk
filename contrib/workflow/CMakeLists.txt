cmake_minimum_required(VERSION 3.16)
project(csilk_workflow VERSION 2.0.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_workflow library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_workflow unit tests" ON)
option(CSILK_BUILD_EXAMPLES "Build csilk_workflow examples" OFF)
set(CSILK_WF_CLUSTER_MAX_BINDINGS "128" CACHE STRING
    "Default maximum active task bindings tracked in csilk_wf_cluster_sm_t (<=65536)")

find_package(csilk 2.0.0 REQUIRED)
if(NOT TARGET csilk::mq)
  message(FATAL_ERROR "csilk_workflow requires csilk built with -DCSILK_ENABLE_MQ=ON (or -DCSILK_BUILD_STABLE=ON)")
endif()
find_package(csilk_ai 2.0.0 REQUIRED)
find_package(csilk_vector 2.0.0 REQUIRED)
find_package(csilk_raft 2.0.0 REQUIRED)
find_package(Threads REQUIRED)
find_package(csilk_wasm 2.0.0 QUIET)

# Locate libyaml if csilk::yaml was not exported by the installed csilk package
if(NOT TARGET csilk::yaml)
  find_package(PkgConfig QUIET)
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(YAML QUIET IMPORTED_TARGET yaml>=0.2.0)
  endif()
  if(TARGET PkgConfig::YAML)
    add_library(csilk_wf_yaml INTERFACE)
    target_link_libraries(csilk_wf_yaml INTERFACE PkgConfig::YAML)
  else()
    find_library(YAML_LIB NAMES yaml libyaml REQUIRED)
    find_path(YAML_INCLUDE_DIR yaml.h PATH_SUFFIXES yaml REQUIRED)
    add_library(csilk_wf_yaml INTERFACE)
    target_include_directories(csilk_wf_yaml INTERFACE "${YAML_INCLUDE_DIR}")
    target_link_libraries(csilk_wf_yaml INTERFACE "${YAML_LIB}")
  endif()
  set(_csilk_wf_yaml_target csilk_wf_yaml)
else()
  set(_csilk_wf_yaml_target csilk::yaml)
endif()

set(CSILK_WORKFLOW_SOURCES
    src/common/wal.c
    src/wf_ctx.c
    src/dag/wf_graph.c
    src/dag/wf_node.c
    src/dag/wf_run.c
    src/dag/wf_resume.c
    src/dag/wf_grid.c
    src/dag/workflow_loader.c
    src/dag/workflow_dsl.c
    src/dag/workflow_manager.c
    src/agent/wf_ai_utils.c
    src/agent/wf_ai_nodes.c
    src/agent/wf_ai_agents.c
    src/agent/wf_ai_react_loop.c
    src/agent/skill.c
    src/agent/skill_remote.c
    src/agent/skill_exec.c
    src/agent/wf_tools.c
    src/policy/wf_distributed.c
    src/policy/wf_monitor.c
    src/policy/wf_trace.c
    src/policy/workflow_wal.c
    src/policy/workflow_debug.c
    src/policy/wf_cluster_sm.c
)

add_library(csilk_workflow STATIC ${CSILK_WORKFLOW_SOURCES})
add_library(csilk_workflow::workflow ALIAS csilk_workflow)
set_target_properties(csilk_workflow PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME workflow
)
target_compile_features(csilk_workflow PUBLIC c_std_23)
target_compile_options(csilk_workflow PRIVATE -Wall -Wextra)
target_compile_definitions(csilk_workflow PRIVATE
    CSILK_WF_CLUSTER_MAX_BINDINGS=${CSILK_WF_CLUSTER_MAX_BINDINGS}
)
# Compile the seccomp/namespace skill sandbox on Linux (skill_exec.c checks for
# the kernel headers itself) so CSILK_SKILL_SANDBOX_* flags are really enforced.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(csilk_workflow PRIVATE CSILK_HAS_SECCOMP_SANDBOX=1)
endif()
target_include_directories(csilk_workflow PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(csilk_workflow PUBLIC
    csilk::app
    csilk::http
    csilk::runtime
    csilk::base
    csilk::mq
    csilk_ai::ai
    csilk_vector::vector
    csilk_raft::raft
    Threads::Threads
)
target_link_libraries(csilk_workflow PRIVATE ${_csilk_wf_yaml_target})
if(UNIX AND NOT APPLE)
  target_link_libraries(csilk_workflow PUBLIC m)
endif()

set(_install_targets csilk_workflow)
if(_csilk_wf_yaml_target STREQUAL "csilk_wf_yaml")
  list(APPEND _install_targets csilk_wf_yaml)
endif()

if(CSILK_BUILD_SHARED)
  add_library(csilk_workflow_shared SHARED ${CSILK_WORKFLOW_SOURCES})
  add_library(csilk_workflow::workflow_shared ALIAS csilk_workflow_shared)
  set_target_properties(csilk_workflow_shared PROPERTIES
      OUTPUT_NAME csilk_workflow
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME workflow_shared
  )
  target_compile_features(csilk_workflow_shared PUBLIC c_std_23)
  target_compile_options(csilk_workflow_shared PRIVATE -Wall -Wextra)
  target_compile_definitions(csilk_workflow_shared PRIVATE
      CSILK_WF_CLUSTER_MAX_BINDINGS=${CSILK_WF_CLUSTER_MAX_BINDINGS}
  )
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(csilk_workflow_shared PRIVATE CSILK_HAS_SECCOMP_SANDBOX=1)
  endif()
  target_include_directories(csilk_workflow_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
  )
  target_link_libraries(csilk_workflow_shared PUBLIC
      csilk::app
      csilk::http
      csilk::runtime
      csilk::base
      csilk::mq
      csilk_ai::ai
      csilk_vector::vector
      csilk_raft::raft
      Threads::Threads
  )
  target_link_libraries(csilk_workflow_shared PRIVATE ${_csilk_wf_yaml_target})
  if(UNIX AND NOT APPLE)
    target_link_libraries(csilk_workflow_shared PUBLIC m)
  endif()
  list(APPEND _install_targets csilk_workflow_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_workflow-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_workflow-targets
    NAMESPACE csilk_workflow::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_workflow
)

configure_package_config_file(
    cmake/csilk_workflow-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_workflow-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_workflow
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_workflow-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_workflow-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_workflow-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_workflow
)

configure_file(cmake/csilk-workflow.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-workflow.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-workflow.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  set(CSILK_WORKFLOW_TESTS
      test_workflow_agentic
      test_workflow_agent_engine
      test_workflow_agent_multi
      test_workflow_agent_hitl
      test_workflow_budget
      test_workflow_context
      test_workflow_control
      test_workflow_distributed
      test_workflow_dx
      test_workflow_exec
      test_workflow_filters
      test_workflow_graph
      test_workflow_interactive
      test_workflow_jsonpath
      test_workflow_lifecycle
      test_workflow_loader
      test_workflow_monitor
      test_workflow_parallel
      test_workflow_parallel_tools
      test_workflow_persistence
      test_workflow_retry
      test_workflow_schema
      test_workflow_streaming
      test_workflow_timeout
      test_workflow_tools
      test_workflow_tracing
      test_workflow_dsl
      test_workflow_hotreload
      test_wf_cluster_sm
      test_wf_wasm_node
      test_ai_react_loop
      test_agent_memory
      test_wf_tools_monitor
      test_wf_grid
      test_wf_grid_integration
      test_wf_grid_raft
      test_ai_skill
  )
  foreach(_t IN LISTS CSILK_WORKFLOW_TESTS)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_include_directories(${_t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(${_t} PRIVATE csilk_workflow::workflow)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      target_compile_definitions(${_t} PRIVATE CSILK_HAS_SECCOMP_SANDBOX=1)
    endif()
    if(_t STREQUAL "test_wf_wasm_node" AND TARGET csilk_wasm::wasm)
      target_compile_definitions(${_t} PRIVATE CSILK_HAS_WASM=1)
      target_link_libraries(${_t} PRIVATE csilk_wasm::wasm)
    endif()
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    if(_t STREQUAL "test_agent_memory")
      set_tests_properties(${_t} PROPERTIES TIMEOUT 60)
    endif()
  endforeach()
endif()

if(CSILK_BUILD_EXAMPLES)
  foreach(_ex example_ai_workflow example_workflow_ui)
    add_executable(${_ex} examples/${_ex}.c)
    target_compile_features(${_ex} PRIVATE c_std_23)
    target_link_libraries(${_ex} PRIVATE csilk_workflow::workflow)
  endforeach()
endif()
