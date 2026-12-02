cmake_minimum_required(VERSION 3.16)
project(csilk_permission VERSION 1.5.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_permission library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_permission unit tests" ON)

find_package(csilk 1.5.0 REQUIRED)
find_package(Threads REQUIRED)

set(CSILK_PERMISSION_SOURCES
    src/perm.c
    src/simple.c
)

add_library(csilk_permission STATIC ${CSILK_PERMISSION_SOURCES})
add_library(csilk_permission::permission ALIAS csilk_permission)
set_target_properties(csilk_permission PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME permission
)
target_compile_features(csilk_permission PUBLIC c_std_23)
target_compile_options(csilk_permission PRIVATE -Wall -Wextra)
target_include_directories(csilk_permission PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(csilk_permission PUBLIC
    csilk::app
    csilk::http
    csilk::runtime
    csilk::base
    Threads::Threads
)

set(_install_targets csilk_permission)
if(CSILK_BUILD_SHARED)
  add_library(csilk_permission_shared SHARED ${CSILK_PERMISSION_SOURCES})
  add_library(csilk_permission::permission_shared ALIAS csilk_permission_shared)
  set_target_properties(csilk_permission_shared PROPERTIES
      OUTPUT_NAME csilk_permission
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME permission_shared
  )
  target_compile_features(csilk_permission_shared PUBLIC c_std_23)
  target_compile_options(csilk_permission_shared PRIVATE -Wall -Wextra)
  target_include_directories(csilk_permission_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
  target_link_libraries(csilk_permission_shared PUBLIC
      csilk::app
      csilk::http
      csilk::runtime
      csilk::base
      Threads::Threads
  )
  list(APPEND _install_targets csilk_permission_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_permission-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_permission-targets
    NAMESPACE csilk_permission::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_permission
)

configure_package_config_file(
    cmake/csilk_permission-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_permission-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_permission
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_permission-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_permission-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_permission-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_permission
)

configure_file(cmake/csilk-permission.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-permission.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-permission.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t test_perm test_perm_ext)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_link_libraries(${_t} PRIVATE csilk_permission::permission)
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(${_t} PROPERTIES TIMEOUT 30)
  endforeach()
endif()
