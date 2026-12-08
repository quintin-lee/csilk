cmake_minimum_required(VERSION 3.16)
project(csilk_mcp VERSION 2.0.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_mcp library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_mcp unit tests" ON)
option(CSILK_BUILD_FUZZERS "Build csilk_mcp libFuzzer targets (Clang)" OFF)

find_package(csilk 2.0.0 REQUIRED)
find_package(csilk_ai 2.0.0 REQUIRED)
find_package(csilk_workflow 2.0.0 REQUIRED)
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

set(CSILK_MCP_SOURCES
    src/mcp_jsonrpc.c
    src/mcp_server.c
    src/mcp_client.c
    src/mcp_stdio_pool.c
)

add_library(csilk_mcp STATIC ${CSILK_MCP_SOURCES})
add_library(csilk_mcp::mcp ALIAS csilk_mcp)
set_target_properties(csilk_mcp PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME mcp
)
target_compile_features(csilk_mcp PUBLIC c_std_23)
target_compile_options(csilk_mcp PRIVATE -Wall -Wextra)
target_include_directories(csilk_mcp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(csilk_mcp PUBLIC
    csilk::app
    csilk::http
    csilk::runtime
    csilk::base
    csilk_ai::ai
    csilk_workflow::workflow
    CURL::libcurl
    Threads::Threads
)

set(_install_targets csilk_mcp)
if(CSILK_BUILD_SHARED)
  add_library(csilk_mcp_shared SHARED ${CSILK_MCP_SOURCES})
  add_library(csilk_mcp::mcp_shared ALIAS csilk_mcp_shared)
  set_target_properties(csilk_mcp_shared PROPERTIES
      OUTPUT_NAME csilk_mcp
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME mcp_shared
  )
  target_compile_features(csilk_mcp_shared PUBLIC c_std_23)
  target_compile_options(csilk_mcp_shared PRIVATE -Wall -Wextra)
  target_include_directories(csilk_mcp_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
  )
  target_link_libraries(csilk_mcp_shared PUBLIC
      csilk::app
      csilk::http
      csilk::runtime
      csilk::base
      csilk_ai::ai
      csilk_workflow::workflow
      CURL::libcurl
      Threads::Threads
  )
  list(APPEND _install_targets csilk_mcp_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_mcp-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_mcp-targets
    NAMESPACE csilk_mcp::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_mcp
)

configure_package_config_file(
    cmake/csilk_mcp-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_mcp-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_mcp
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_mcp-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_mcp-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_mcp-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_mcp
)

configure_file(cmake/csilk-mcp.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-mcp.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-mcp.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t
      test_mcp_jsonrpc
      test_mcp_server_client
      test_mcp_server_core
      test_mcp_stdio
      test_mcp_stdio_pool
      test_mcp_sse_ext)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_include_directories(${_t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(${_t} PRIVATE csilk_mcp::mcp)
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    if(_t STREQUAL "test_mcp_stdio_pool")
      set_tests_properties(${_t} PROPERTIES TIMEOUT 30)
    endif()
  endforeach()
endif()

if(CSILK_BUILD_FUZZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  add_executable(fuzz_mcp fuzz/fuzz_mcp.c)
  target_compile_features(fuzz_mcp PRIVATE c_std_23)
  target_compile_options(fuzz_mcp PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_mcp PRIVATE -fsanitize=fuzzer)
  target_include_directories(fuzz_mcp PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(fuzz_mcp PRIVATE csilk_mcp::mcp)
endif()
