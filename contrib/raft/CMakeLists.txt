cmake_minimum_required(VERSION 3.16)
project(csilk_raft VERSION 2.0.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_raft library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_raft unit tests" ON)
option(CSILK_BUILD_FUZZERS "Build csilk_raft libFuzzer targets (Clang)" OFF)

find_package(csilk 2.0.0 REQUIRED)
find_package(Threads REQUIRED)

set(CSILK_RAFT_SOURCES
    src/common/wal.c
    src/common/wal_uring.c
    src/raft_wal.c
    src/raft_consensus.c
    src/raft_transport.c
    src/raft_rpc.c
    src/raft_snapshot.c
    src/raft_membership.c
)

add_library(csilk_raft STATIC ${CSILK_RAFT_SOURCES})
add_library(csilk_raft::raft ALIAS csilk_raft)
set_target_properties(csilk_raft PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME raft
)
target_compile_features(csilk_raft PUBLIC c_std_23)
target_compile_options(csilk_raft PRIVATE -Wall -Wextra)
target_include_directories(csilk_raft PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(csilk_raft PUBLIC csilk::runtime csilk::base Threads::Threads)
if(UNIX AND NOT APPLE)
  target_link_libraries(csilk_raft PUBLIC m)
endif()

set(_install_targets csilk_raft)
if(CSILK_BUILD_SHARED)
  add_library(csilk_raft_shared SHARED ${CSILK_RAFT_SOURCES})
  add_library(csilk_raft::raft_shared ALIAS csilk_raft_shared)
  set_target_properties(csilk_raft_shared PROPERTIES
      OUTPUT_NAME csilk_raft
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME raft_shared
  )
  target_compile_features(csilk_raft_shared PUBLIC c_std_23)
  target_compile_options(csilk_raft_shared PRIVATE -Wall -Wextra)
  target_include_directories(csilk_raft_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
  )
  target_link_libraries(csilk_raft_shared PUBLIC csilk::runtime csilk::base Threads::Threads)
  if(UNIX AND NOT APPLE)
    target_link_libraries(csilk_raft_shared PUBLIC m)
  endif()
  list(APPEND _install_targets csilk_raft_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_raft-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_raft-targets
    NAMESPACE csilk_raft::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_raft
)

configure_package_config_file(
    cmake/csilk_raft-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_raft-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_raft
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_raft-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_raft-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_raft-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_raft
)

configure_file(cmake/csilk-raft.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-raft.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-raft.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t
      test_raft_wal
      test_raft_rpc
      test_raft_consensus
      test_raft_failover
      test_raft_snapshot
      test_raft_membership
      test_wal_uring)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_include_directories(${_t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(${_t} PRIVATE csilk_raft::raft)
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(${_t} PROPERTIES TIMEOUT 30)
  endforeach()
endif()

if(CSILK_BUILD_FUZZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  add_executable(fuzz_raft_rpc fuzz/fuzz_raft_rpc.c)
  target_compile_features(fuzz_raft_rpc PRIVATE c_std_23)
  target_compile_options(fuzz_raft_rpc PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_raft_rpc PRIVATE -fsanitize=fuzzer)
  target_include_directories(fuzz_raft_rpc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(fuzz_raft_rpc PRIVATE csilk_raft::raft)
endif()
