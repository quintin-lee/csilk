cmake_minimum_required(VERSION 3.16)
project(csilk_ai VERSION 2.0.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_ai library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_ai unit tests" ON)
option(CSILK_BUILD_EXAMPLES "Build csilk_ai examples" OFF)

find_package(csilk 2.0.0 REQUIRED)
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

find_package(cmodel CONFIG QUIET)
if(TARGET cmodel::cmodel_static)
  set(_csilk_ai_cmodel_build_target cmodel::cmodel_static)
  set(_csilk_ai_cmodel_install_target cmodel::cmodel_static)
elseif(TARGET cmodel::cmodel)
  set(_csilk_ai_cmodel_build_target cmodel::cmodel)
  set(_csilk_ai_cmodel_install_target cmodel::cmodel)
else()
  include(FetchContent)
  set(CMODEL_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  set(CMODEL_BUILD_STATIC ON CACHE BOOL "" FORCE)
  set(CMODEL_WITH_LIBUV OFF CACHE BOOL "" FORCE)
  set(CMODEL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(CMODEL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(CMODEL_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
  set(CMODEL_ENABLE_FUZZ OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
      cmodel
      GIT_REPOSITORY https://github.com/quintin-lee/cmod.git
      GIT_TAG        v0.1.0
      GIT_SHALLOW    TRUE
      GIT_SUBMODULES ""
  )
  FetchContent_MakeAvailable(cmodel)
  set(_csilk_ai_cmodel_build_target cmodel_static)
  set(_csilk_ai_cmodel_install_target cmodel::cmodel_static)
endif()

set(CSILK_AI_SOURCES
    src/ai.c
    src/ai_monitor.c
    src/ai_context.c
    src/ai_trace.c
    src/cmodel_driver.c
    src/tool_registry.c
)

add_library(csilk_ai STATIC ${CSILK_AI_SOURCES})
add_library(csilk_ai::ai ALIAS csilk_ai)
set_target_properties(csilk_ai PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME ai
)
target_compile_features(csilk_ai PUBLIC c_std_23)
target_compile_options(csilk_ai PRIVATE -Wall -Wextra)
target_include_directories(csilk_ai PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(csilk_ai
    PUBLIC
    csilk::http
    csilk::runtime
    csilk::base
    CURL::libcurl
    PRIVATE
    $<BUILD_INTERFACE:${_csilk_ai_cmodel_build_target}>
    $<INSTALL_INTERFACE:${_csilk_ai_cmodel_install_target}>
)
if(UNIX AND NOT APPLE)
  target_link_libraries(csilk_ai PUBLIC m ${CMAKE_DL_LIBS})
endif()

set(_install_targets csilk_ai)
if(CSILK_BUILD_SHARED)
  add_library(csilk_ai_shared SHARED ${CSILK_AI_SOURCES})
  add_library(csilk_ai::ai_shared ALIAS csilk_ai_shared)
  set_target_properties(csilk_ai_shared PROPERTIES
      OUTPUT_NAME csilk_ai
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME ai_shared
  )
  target_compile_features(csilk_ai_shared PUBLIC c_std_23)
  target_compile_options(csilk_ai_shared PRIVATE -Wall -Wextra)
  target_include_directories(csilk_ai_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
  )
  target_link_libraries(csilk_ai_shared
      PUBLIC
      csilk::http
      csilk::runtime
      csilk::base
      CURL::libcurl
      PRIVATE
      $<BUILD_INTERFACE:${_csilk_ai_cmodel_build_target}>
  )
  if(UNIX AND NOT APPLE)
    target_link_libraries(csilk_ai_shared PUBLIC m ${CMAKE_DL_LIBS})
  endif()
  list(APPEND _install_targets csilk_ai_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_ai-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_ai-targets
    NAMESPACE csilk_ai::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_ai
)

configure_package_config_file(
    cmake/csilk_ai-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_ai-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_ai
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_ai-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_ai-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_ai-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_ai
)

configure_file(cmake/csilk-ai.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-ai.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-ai.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t
      test_ai
      test_ai_ext
      test_ai_driver_mock
      test_openai_mock
      test_ollama_mock
      test_ai_anthropic
      test_ai_trace
      test_ai_ctx_trace)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    if(_t STREQUAL "test_ai_ctx_trace")
      target_link_libraries(${_t} PRIVATE csilk_ai::ai csilk::app Threads::Threads)
    else()
      target_link_libraries(${_t} PRIVATE csilk_ai::ai Threads::Threads)
    endif()
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    if(_t STREQUAL "test_openai_mock" OR _t STREQUAL "test_ai_anthropic" OR _t STREQUAL "test_ollama_mock")
      set_tests_properties(${_t} PROPERTIES TIMEOUT 60)
    endif()
  endforeach()
endif()

if(CSILK_BUILD_EXAMPLES)
  foreach(_ex example_ai example_ai_providers)
    add_executable(${_ex} examples/${_ex}.c)
    target_compile_features(${_ex} PRIVATE c_std_23)
    target_link_libraries(${_ex} PRIVATE csilk_ai::ai csilk::app)
  endforeach()
endif()
