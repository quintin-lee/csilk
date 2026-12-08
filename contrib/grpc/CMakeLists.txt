cmake_minimum_required(VERSION 3.16)
project(csilk_grpc VERSION 2.0.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_grpc library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_grpc unit tests" ON)

find_package(csilk 2.0.0 REQUIRED)

set(CSILK_GRPC_SOURCES
    src/grpc.c
    src/grpc_gateway.c
)

add_library(csilk_grpc STATIC ${CSILK_GRPC_SOURCES})
add_library(csilk_grpc::grpc ALIAS csilk_grpc)
set_target_properties(csilk_grpc PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME grpc
)
target_compile_features(csilk_grpc PUBLIC c_std_23)
target_compile_options(csilk_grpc PRIVATE -Wall -Wextra)
target_include_directories(csilk_grpc PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(csilk_grpc PUBLIC
    csilk::app
    csilk::http
    csilk::runtime
    csilk::base
)

set(_install_targets csilk_grpc)
if(CSILK_BUILD_SHARED)
  add_library(csilk_grpc_shared SHARED ${CSILK_GRPC_SOURCES})
  add_library(csilk_grpc::grpc_shared ALIAS csilk_grpc_shared)
  set_target_properties(csilk_grpc_shared PROPERTIES
      OUTPUT_NAME csilk_grpc
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME grpc_shared
  )
  target_compile_features(csilk_grpc_shared PUBLIC c_std_23)
  target_compile_options(csilk_grpc_shared PRIVATE -Wall -Wextra)
  target_include_directories(csilk_grpc_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
  target_link_libraries(csilk_grpc_shared PUBLIC
      csilk::app
      csilk::http
      csilk::runtime
      csilk::base
  )
  list(APPEND _install_targets csilk_grpc_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_grpc-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_grpc-targets
    NAMESPACE csilk_grpc::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_grpc
)

configure_package_config_file(
    cmake/csilk_grpc-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_grpc-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_grpc
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_grpc-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_grpc-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_grpc-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_grpc
)

configure_file(cmake/csilk-grpc.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-grpc.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-grpc.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t test_grpc test_grpc_gateway)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_link_libraries(${_t} PRIVATE csilk_grpc::grpc)
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endforeach()
endif()
