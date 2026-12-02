cmake_minimum_required(VERSION 3.16)
project(csilk_wasm VERSION 1.5.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(FetchContent)

option(CSILK_BUILD_SHARED "Build shared csilk_wasm library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_wasm unit tests" ON)
option(CSILK_BUILD_FUZZERS "Build csilk_wasm libFuzzer targets (Clang)" OFF)

find_package(csilk 1.5.0 REQUIRED)
find_package(Threads REQUIRED)
find_package(csilk_workflow 1.5.0 QUIET)

# ── WAMR (WebAssembly Micro Runtime) ─────────────────────────────────────
set(WAMR_BUILD_INTERP 1 CACHE STRING "" FORCE)
set(WAMR_BUILD_AOT 0 CACHE STRING "" FORCE)
set(WAMR_BUILD_JIT 0 CACHE STRING "" FORCE)
set(WAMR_BUILD_INSTRUCTION_METERING 1 CACHE STRING "" FORCE)
set(WAMR_BUILD_LIBC_BUILTIN 1 CACHE STRING "" FORCE)
set(WAMR_BUILD_LIBC_WASI 1 CACHE STRING "" FORCE)
set(WAMR_BUILD_LIB_PTHREAD OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_THREADS OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_NN OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_SOCKET OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_SOCKET OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_DOM OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_FS OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_CLAP OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_HTTP PROXY CACHE STRING "" FORCE)
set(WAMR_BUILD_LIB_WASI_CLOCK OFF CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_RANDOM ON CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_ENVIRONMENT ON CACHE BOOL "" FORCE)
set(WAMR_BUILD_LIB_WASI_FILESYSTEM OFF CACHE BOOL "" FORCE)
if(APPLE)
  set(WAMR_BUILD_PLATFORM "darwin" CACHE STRING "" FORCE)
else()
  set(WAMR_BUILD_PLATFORM "linux" CACHE STRING "" FORCE)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm64|aarch64")
  set(WAMR_BUILD_TARGET "AARCH64" CACHE STRING "" FORCE)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^x86_64|AMD64|amd64")
  set(WAMR_BUILD_TARGET "X86_64" CACHE STRING "" FORCE)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^armv[0-9]")
  set(WAMR_BUILD_TARGET "ARM" CACHE STRING "" FORCE)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^riscv64")
  set(WAMR_BUILD_TARGET "RISCV64" CACHE STRING "" FORCE)
else()
  set(WAMR_BUILD_TARGET "X86_64" CACHE STRING "" FORCE)
endif()

if(DEFINED BUILD_SHARED_LIBS)
  set(_had_build_shared "${BUILD_SHARED_LIBS}")
endif()
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    wamr
    GIT_REPOSITORY https://github.com/bytecodealliance/wasm-micro-runtime.git
    GIT_TAG        WAMR-2.4.4
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES ""
)
FetchContent_MakeAvailable(wamr)
if(DEFINED _had_build_shared)
  set(BUILD_SHARED_LIBS "${_had_build_shared}" CACHE BOOL "" FORCE)
else()
  unset(BUILD_SHARED_LIBS CACHE)
endif()

if(TARGET vmlib AND NOT TARGET csilk_wasm_vmlib)
  add_library(csilk_wasm_vmlib INTERFACE)
  target_link_libraries(csilk_wasm_vmlib INTERFACE vmlib)
endif()

set(CSILK_WASM_SOURCES
    src/wasm_plugin.c
    src/wasm_vm.c
    src/wasm_wasi.c
)

add_library(csilk_wasm STATIC ${CSILK_WASM_SOURCES})
add_library(csilk_wasm::wasm ALIAS csilk_wasm)
set_target_properties(csilk_wasm PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME wasm
)
target_compile_features(csilk_wasm PUBLIC c_std_23)
target_compile_options(csilk_wasm PRIVATE -Wall -Wextra)
target_include_directories(csilk_wasm PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(csilk_wasm PUBLIC
    csilk::app
    csilk::http
    csilk::runtime
    csilk::base
    Threads::Threads
)
target_link_libraries(csilk_wasm PRIVATE csilk_wasm_vmlib)

set(_install_targets csilk_wasm csilk_wasm_vmlib)
if(CSILK_BUILD_SHARED)
  add_library(csilk_wasm_shared SHARED ${CSILK_WASM_SOURCES})
  add_library(csilk_wasm::wasm_shared ALIAS csilk_wasm_shared)
  set_target_properties(csilk_wasm_shared PROPERTIES
      OUTPUT_NAME csilk_wasm
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME wasm_shared
  )
  target_compile_features(csilk_wasm_shared PUBLIC c_std_23)
  target_compile_options(csilk_wasm_shared PRIVATE -Wall -Wextra)
  target_include_directories(csilk_wasm_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      PRIVATE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
  )
  target_link_libraries(csilk_wasm_shared PUBLIC
      csilk::app
      csilk::http
      csilk::runtime
      csilk::base
      Threads::Threads
  )
  target_link_libraries(csilk_wasm_shared PRIVATE csilk_wasm_vmlib)
  list(APPEND _install_targets csilk_wasm_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_wasm-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
if(TARGET vmlib)
  install(FILES $<TARGET_FILE:vmlib> DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_wasm-targets
    NAMESPACE csilk_wasm::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_wasm
)

configure_package_config_file(
    cmake/csilk_wasm-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_wasm-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_wasm
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_wasm-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_wasm-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_wasm-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_wasm
)

configure_file(cmake/csilk-wasm.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-wasm.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-wasm.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t
      test_wasm_plugin
      test_wasm_vm
      test_wasm_fuel
      test_wasm_wasi
      test_wasm_real
      test_app_wasm)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_link_libraries(${_t} PRIVATE csilk_wasm::wasm)
    if(_t STREQUAL "test_app_wasm" AND TARGET csilk_workflow::workflow)
      target_compile_definitions(${_t} PRIVATE CSILK_HAS_WORKFLOW=1)
      target_link_libraries(${_t} PRIVATE csilk_workflow::workflow)
    endif()
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endforeach()
endif()

if(CSILK_BUILD_FUZZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  add_executable(fuzz_wasm fuzz/fuzz_wasm.c)
  target_compile_features(fuzz_wasm PRIVATE c_std_23)
  target_compile_options(fuzz_wasm PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_wasm PRIVATE -fsanitize=fuzzer)
  target_link_libraries(fuzz_wasm PRIVATE csilk_wasm::wasm)
endif()
