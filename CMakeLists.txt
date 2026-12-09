# CMakeLists.txt — thin orchestrator; logic lives in cmake/*.cmake modules
cmake_minimum_required(VERSION 3.24)
cmake_policy(VERSION 3.24)

project(c_csilk_framework C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Place all build artifacts in predictable directories so out-of-source
# builds work correctly with parallel make (no link-order races).
# Guards preserve values set via -D on the command line (e.g. from setup.py).
if(NOT DEFINED CMAKE_ARCHIVE_OUTPUT_DIRECTORY)
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()
if(NOT DEFINED CMAKE_LIBRARY_OUTPUT_DIRECTORY)
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()
if(NOT DEFINED CMAKE_RUNTIME_OUTPUT_DIRECTORY)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

# Default to Release build — critical for performance libraries.
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Common optimization flags (no -Werror; controlled per-target).
# Release builds default to portable binaries (-O2 -fomit-frame-pointer)
# safe for Docker, CI artifacts, and deployment across varying CPU architectures.
# For maximum performance on the local host CPU (benchmarks/profiling),
# enable -DCSILK_ENABLE_NATIVE_ARCH=ON to append -march=native.
option(CSILK_ENABLE_NATIVE_ARCH "Enable native host CPU tuning (-march=native)" OFF)

# Backward compatibility alias for CSILK_PORTABLE
if(DEFINED CSILK_PORTABLE)
  if(CSILK_PORTABLE)
    set(CSILK_ENABLE_NATIVE_ARCH OFF CACHE BOOL "Enable native host CPU tuning (-march=native)" FORCE)
  else()
    set(CSILK_ENABLE_NATIVE_ARCH ON CACHE BOOL "Enable native host CPU tuning (-march=native)" FORCE)
  endif()
endif()

set(CSILK_COMMON_FLAGS "")
if(MSVC)
  set(CSILK_RELEASE_FLAGS "$<$<CONFIG:Release>:/O2>")
  set(CSILK_DEBUG_FLAGS "$<$<NOT:$<CONFIG:Release>>:/Od>")
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
  if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    add_compile_options(-Wno-keyword-macro -Wno-deprecated-declarations)
  endif()
else()
  if(CSILK_ENABLE_NATIVE_ARCH AND NOT CMAKE_CROSSCOMPILING)
    set(CSILK_RELEASE_FLAGS "$<$<CONFIG:Release>:-O2;-fomit-frame-pointer;-march=native>")
  else()
    set(CSILK_RELEASE_FLAGS "$<$<CONFIG:Release>:-O2;-fomit-frame-pointer>")
  endif()
  set(CSILK_DEBUG_FLAGS "$<$<NOT:$<CONFIG:Release>>:-O2>")
  # Suppress benign third-party warnings (cJSON/yyjson macros, nghttp2/libuv deprecations).
  add_compile_options(-Wno-keyword-macro -Wno-deprecated-declarations)
endif()

# Suppress v2.0 extraction/retirement deprecation warnings when building csilk itself,
# while still surfacing CSILK_DEPRECATED notices to external package consumers.
add_compile_definitions(CSILK_SUPPRESS_DEPRECATION_WARNINGS=1)

# SIMD acceleration for router path matching (AVX2/AVX-512 on x86_64, NEON on aarch64)
include(CheckCSourceCompiles)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  if(MSVC)
    set(CMAKE_REQUIRED_FLAGS "/arch:AVX2")
  else()
    set(CMAKE_REQUIRED_FLAGS "-mavx2")
  endif()
  check_c_source_compiles("
    #include <immintrin.h>
    int main(void) {
      __m256i v = _mm256_setzero_si256();
      (void)v;
      return 0;
    }
  " CSILK_HAS_AVX2)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
  set(CSILK_HAS_AVX2 FALSE)
  message(STATUS "ARM platform — AVX2 disabled, using word-aligned fast path")
endif()
set(CMAKE_REQUIRED_FLAGS "")
if(CSILK_HAS_AVX2)
  message(STATUS "AVX2 SIMD enabled for router path matching")
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  if(MSVC)
    set(CMAKE_REQUIRED_FLAGS "/arch:AVX512")
  else()
    set(CMAKE_REQUIRED_FLAGS "-mavx512f -mavx512bw")
  endif()
  check_c_source_compiles("
    #include <immintrin.h>
    int main(void) {
      __m512i v = _mm512_setzero_si512();
      (void)v;
      return 0;
    }
  " CSILK_HAS_AVX512)
  set(CMAKE_REQUIRED_FLAGS "")
  if(CSILK_HAS_AVX512)
    message(STATUS "AVX-512 SIMD enabled for router path matching")
  endif()
endif()

# ── Modular includes ─────────────────────────────────────────────────────
include(cmake/options.cmake)
include(cmake/dependencies.cmake)

# Source files — organized per module in cmake/sources.cmake
include(cmake/sources.cmake)

if(LLHTTP_SOURCES)
  list(APPEND CSILK_HTTP_SOURCES ${LLHTTP_SOURCES})
  list(APPEND CSILK_SOURCES ${LLHTTP_SOURCES})
endif()

# Conditional driver sources (PostgreSQL built-in; MySQL/Redis/MongoDB live in contrib/db-drivers)
if(CSILK_ENABLE_DB)
  if(PQ_LIB AND PQ_INCLUDE_DIR)
    list(APPEND CSILK_DB_SOURCES src/modules/db/postgres.c)
    list(APPEND CSILK_SOURCES src/modules/db/postgres.c)
    set(CSILK_HAS_POSTGRES TRUE)
  endif()
endif()

include(cmake/targets.cmake)

option(CSILK_BUILD_TESTS "Build test suite" ON)
option(CSILK_BUILD_EXAMPLES "Build example applications" ON)

# Only build tests and examples when csilk is the top-level project and enabled
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  if(CSILK_BUILD_TESTS)
    include(cmake/tests.cmake)

    # test_timeout needs an extended CTest timeout
    add_csilk_test(test_timeout tests/core/test_timeout.c)
    set_tests_properties(test_timeout PROPERTIES TIMEOUT 10)
    list(APPEND CSILK_ALL_TEST_NAMES test_timeout)

    # test_multi_worker needs a longer timeout for multi-threaded requests
    if(TEST test_multi_worker)
      set_tests_properties(test_multi_worker PROPERTIES TIMEOUT 30)
    endif()

    # Concurrent scenario tests involve thread spawning or multiple streams
    if(TEST test_mq_concurrent)
      set_tests_properties(test_mq_concurrent PROPERTIES TIMEOUT 30)
    endif()
    if(TEST test_ws_concurrent)
      set_tests_properties(test_ws_concurrent PROPERTIES TIMEOUT 15)
    endif()
    if(TEST test_sse_concurrent)
      set_tests_properties(test_sse_concurrent PROPERTIES TIMEOUT 15)
    endif()

    if(ENABLE_OOM_TEST)
        add_executable(test_oom tests/core/test_oom.c)
        target_compile_definitions(test_oom PRIVATE TEST_OOM)
        if(MSVC)
          target_include_directories(test_oom PRIVATE "${CMAKE_SOURCE_DIR}/tests/compat/msvc")
        endif()
        if(WIN32)
          target_link_libraries(test_oom csilk csilk_test_support Threads::Threads ws2_32)
        elseif(APPLE)
          target_link_libraries(test_oom csilk csilk_test_support Threads::Threads)
        else()
          target_link_libraries(test_oom csilk csilk_test_support Threads::Threads m)
        endif()
        add_test(NAME test_oom COMMAND test_oom)

        add_executable(test_oom_io tests/core/test_oom_io.c)
        target_compile_definitions(test_oom_io PRIVATE TEST_OOM)
        if(MSVC)
          target_include_directories(test_oom_io PRIVATE "${CMAKE_SOURCE_DIR}/tests/compat/msvc")
        endif()
        if(WIN32)
          target_link_libraries(test_oom_io csilk csilk_test_support Threads::Threads ws2_32)
        elseif(APPLE)
          target_link_libraries(test_oom_io csilk csilk_test_support Threads::Threads)
        else()
          target_link_libraries(test_oom_io csilk csilk_test_support Threads::Threads m)
        endif()
        add_test(NAME test_oom_io COMMAND test_oom_io)
    endif()

    if(USE_FUZZER)
        add_executable(fuzz_test fuzz/fuzz_test.c)
        target_compile_options(fuzz_test PRIVATE -fsanitize=fuzzer -std=c23)
        target_link_options(fuzz_test PRIVATE -fsanitize=fuzzer)
        target_link_libraries(fuzz_test csilk)

        add_executable(fuzz_yaml fuzz/fuzz_yaml.c)
        target_compile_options(fuzz_yaml PRIVATE -fsanitize=fuzzer -std=c23)
        target_link_options(fuzz_yaml PRIVATE -fsanitize=fuzzer)
        target_link_libraries(fuzz_yaml csilk)

        add_executable(fuzz_url fuzz/fuzz_url.c)
        target_compile_options(fuzz_url PRIVATE -fsanitize=fuzzer -std=c23)
        target_link_options(fuzz_url PRIVATE -fsanitize=fuzzer)
        target_link_libraries(fuzz_url csilk)

        add_executable(fuzz_headers fuzz/fuzz_headers.c)
        target_compile_options(fuzz_headers PRIVATE -fsanitize=fuzzer -std=c23)
        target_link_options(fuzz_headers PRIVATE -fsanitize=fuzzer)
        target_link_libraries(fuzz_headers csilk)

        add_executable(fuzz_h2 fuzz/fuzz_h2.c)
        target_compile_options(fuzz_h2 PRIVATE -fsanitize=fuzzer -std=c23)
        target_link_options(fuzz_h2 PRIVATE -fsanitize=fuzzer)
        target_link_libraries(fuzz_h2 csilk)

        add_executable(fuzz_websocket fuzz/fuzz_websocket.c)
        target_compile_options(fuzz_websocket PRIVATE -fsanitize=fuzzer -std=c23)
        target_link_options(fuzz_websocket PRIVATE -fsanitize=fuzzer)
        target_link_libraries(fuzz_websocket csilk)

        add_executable(fuzz_multipart fuzz/fuzz_multipart.c)
        target_compile_options(fuzz_multipart PRIVATE -fsanitize=fuzzer -std=c23)
        target_link_options(fuzz_multipart PRIVATE -fsanitize=fuzzer)
        target_link_libraries(fuzz_multipart csilk)

        if(CSILK_ENABLE_DB)
          add_executable(fuzz_sql_rewrite fuzz/fuzz_sql_rewrite.c)
          target_compile_options(fuzz_sql_rewrite PRIVATE -fsanitize=fuzzer -std=c23)
          target_link_options(fuzz_sql_rewrite PRIVATE -fsanitize=fuzzer)
          target_link_libraries(fuzz_sql_rewrite csilk)
        endif()

        if(CSILK_ENABLE_MIDDLEWARE)
          add_executable(fuzz_waf fuzz/fuzz_waf.c)
          target_compile_options(fuzz_waf PRIVATE -fsanitize=fuzzer -std=c23)
          target_link_options(fuzz_waf PRIVATE -fsanitize=fuzzer)
          target_link_libraries(fuzz_waf csilk)

          add_executable(fuzz_jwt fuzz/fuzz_jwt.c)
          target_compile_options(fuzz_jwt PRIVATE -fsanitize=fuzzer -std=c23)
          target_link_options(fuzz_jwt PRIVATE -fsanitize=fuzzer)
          target_link_libraries(fuzz_jwt csilk)

          add_executable(fuzz_session fuzz/fuzz_session.c)
          target_compile_options(fuzz_session PRIVATE -fsanitize=fuzzer -std=c23)
          target_link_options(fuzz_session PRIVATE -fsanitize=fuzzer)
          target_link_libraries(fuzz_session csilk)
        endif()
    endif()
  endif()

  if(CSILK_BUILD_EXAMPLES)
    include(cmake/examples.cmake)
  endif()
endif()

# Add run_tests custom target
add_custom_target(run_tests
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS csilk ${CSILK_ALL_TEST_NAMES}
    COMMENT "Running all tests with ctest"
)

include(cmake/tooling.cmake)
include(cmake/install.cmake)

# Package/export smoke test. It installs the current build tree into an
# isolated prefix, then configures a tiny external consumer against it.
if(CSILK_BUILD_TESTS AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  add_test(
      NAME test_cmake_package_target_split
      COMMAND ${CMAKE_COMMAND}
          -DCSILK_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
          -DCSILK_BUILD_DIR=${CMAKE_BINARY_DIR}
          -DCSILK_BUILD_SHARED=${CSILK_BUILD_SHARED}
          -DCSILK_ENABLE_DB=${CSILK_ENABLE_DB}
          -DCSILK_ENABLE_MQ=${CSILK_ENABLE_MQ}
          -DCSILK_ENABLE_OBSERVABILITY=${CSILK_ENABLE_OBSERVABILITY}
          -DCSILK_ENABLE_MIDDLEWARE=${CSILK_ENABLE_MIDDLEWARE}
          -DCSILK_ENABLE_OPENAPI=${CSILK_ENABLE_OPENAPI}
          -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
          -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
          -DUSE_ASAN=${USE_ASAN}
          "-DCMAKE_PREFIX_PATH=${CMAKE_PREFIX_PATH}"
          -DCSILK_TEST_BINARY_DIR=${CMAKE_BINARY_DIR}/cmake-package-smoke
          -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_package.cmake
  )
  set_tests_properties(test_cmake_package_target_split PROPERTIES TIMEOUT 180)
endif()
