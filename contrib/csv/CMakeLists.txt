cmake_minimum_required(VERSION 3.16)
project(csilk_csv VERSION 1.5.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_csv library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_csv unit tests" ON)

find_package(csilk 1.5.0 REQUIRED)

set(CSILK_CSV_SOURCES
    src/csv.c
)

add_library(csilk_csv STATIC ${CSILK_CSV_SOURCES})
add_library(csilk_csv::csv ALIAS csilk_csv)
set_target_properties(csilk_csv PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME csv
)
target_compile_features(csilk_csv PUBLIC c_std_23)
target_compile_options(csilk_csv PRIVATE -Wall -Wextra)
target_include_directories(csilk_csv PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(csilk_csv PUBLIC csilk::base)

set(_install_targets csilk_csv)
if(CSILK_BUILD_SHARED)
  add_library(csilk_csv_shared SHARED ${CSILK_CSV_SOURCES})
  add_library(csilk_csv::csv_shared ALIAS csilk_csv_shared)
  set_target_properties(csilk_csv_shared PROPERTIES
      OUTPUT_NAME csilk_csv
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME csv_shared
  )
  target_compile_features(csilk_csv_shared PUBLIC c_std_23)
  target_compile_options(csilk_csv_shared PRIVATE -Wall -Wextra)
  target_include_directories(csilk_csv_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
  target_link_libraries(csilk_csv_shared PUBLIC csilk::base)
  list(APPEND _install_targets csilk_csv_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_csv-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_csv-targets
    NAMESPACE csilk_csv::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_csv
)

configure_package_config_file(
    cmake/csilk_csv-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_csv-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_csv
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_csv-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_csv-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_csv-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_csv
)

configure_file(cmake/csilk-csv.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-csv.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-csv.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t test_csv test_csv_ext)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_link_libraries(${_t} PRIVATE csilk_csv::csv)
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endforeach()
endif()
