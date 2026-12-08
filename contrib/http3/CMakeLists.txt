cmake_minimum_required(VERSION 3.16)
project(csilk_http3 VERSION 2.0.0 LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(CSILK_BUILD_SHARED "Build shared csilk_http3 library" OFF)
option(CSILK_BUILD_TESTS "Build csilk_http3 unit tests" ON)
option(CSILK_BUILD_FUZZERS "Build csilk_http3 libFuzzer targets (Clang)" OFF)

find_package(csilk 2.0.0 REQUIRED)
find_package(OpenSSL 1.1.1 REQUIRED)
find_package(Threads REQUIRED)

find_library(NGTCP2_LIB NAMES ngtcp2 libngtcp2)
find_path(NGTCP2_INCLUDE_DIR ngtcp2/ngtcp2.h)
find_library(NGHTTP3_LIB NAMES nghttp3 libnghttp3)
find_path(NGHTTP3_INCLUDE_DIR nghttp3/nghttp3.h)
find_library(NGTCP2_CRYPTO_OSSL_LIB NAMES ngtcp2_crypto_ossl libngtcp2_crypto_ossl)

set(_h3_extra_libs OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
set(_h3_extra_incs "")
set(_h3_defs "")

if(NGTCP2_LIB AND NGTCP2_INCLUDE_DIR AND NGHTTP3_LIB AND NGHTTP3_INCLUDE_DIR)
  message(STATUS "csilk_http3: found ngtcp2 (${NGTCP2_LIB}) and nghttp3 (${NGHTTP3_LIB})")
  list(APPEND _h3_defs CSILK_HAS_NGTCP2=1)
  list(APPEND _h3_extra_incs "${NGTCP2_INCLUDE_DIR}" "${NGHTTP3_INCLUDE_DIR}")
  list(APPEND _h3_extra_libs "${NGTCP2_LIB}")
  if(NGTCP2_CRYPTO_OSSL_LIB)
    list(APPEND _h3_extra_libs "${NGTCP2_CRYPTO_OSSL_LIB}")
  endif()
  list(APPEND _h3_extra_libs "${NGHTTP3_LIB}")
else()
  message(STATUS "csilk_http3: system ngtcp2/nghttp3 not found — building fail-closed (ENOTSUP)")
endif()

set(CSILK_HTTP3_SOURCES
    src/h3.c
    src/h3_session.c
    src/http3.c
)

add_library(csilk_http3 STATIC ${CSILK_HTTP3_SOURCES})
add_library(csilk_http3::h3 ALIAS csilk_http3)
add_library(csilk_http3::http3 ALIAS csilk_http3)
set_target_properties(csilk_http3 PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME h3
)
target_compile_features(csilk_http3 PUBLIC c_std_23)
target_compile_options(csilk_http3 PRIVATE -Wall -Wextra)
target_compile_definitions(csilk_http3 PUBLIC ${_h3_defs})
target_include_directories(csilk_http3 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    ${_h3_extra_incs}
)
target_link_libraries(csilk_http3 PUBLIC
    csilk::app
    csilk::http
    csilk::runtime
    csilk::base
    ${_h3_extra_libs}
)

set(_install_targets csilk_http3)
if(CSILK_BUILD_SHARED)
  add_library(csilk_http3_shared SHARED ${CSILK_HTTP3_SOURCES})
  add_library(csilk_http3::h3_shared ALIAS csilk_http3_shared)
  add_library(csilk_http3::http3_shared ALIAS csilk_http3_shared)
  set_target_properties(csilk_http3_shared PROPERTIES
      OUTPUT_NAME csilk_http3
      VERSION ${PROJECT_VERSION}
      SOVERSION 1
      EXPORT_NAME h3_shared
  )
  target_compile_features(csilk_http3_shared PUBLIC c_std_23)
  target_compile_options(csilk_http3_shared PRIVATE -Wall -Wextra)
  target_compile_definitions(csilk_http3_shared PUBLIC ${_h3_defs})
  target_include_directories(csilk_http3_shared PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
      ${_h3_extra_incs}
  )
  target_link_libraries(csilk_http3_shared PUBLIC
      csilk::app
      csilk::http
      csilk::runtime
      csilk::base
      ${_h3_extra_libs}
  )
  list(APPEND _install_targets csilk_http3_shared)
endif()

install(TARGETS ${_install_targets}
    EXPORT csilk_http3-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT csilk_http3-targets
    NAMESPACE csilk_http3::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_http3
)

configure_package_config_file(
    cmake/csilk_http3-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_http3-config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_http3
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_http3-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_http3-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/csilk_http3-config-version.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/csilk_http3
)

configure_file(cmake/csilk-h3.pc.in ${CMAKE_CURRENT_BINARY_DIR}/csilk-h3.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/csilk-h3.pc
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)

if(CSILK_BUILD_TESTS)
  enable_testing()
  foreach(_t test_h3 test_h3_worker test_h3_e2e test_http3_skeleton)
    add_executable(${_t} tests/${_t}.c)
    target_compile_features(${_t} PRIVATE c_std_23)
    target_compile_options(${_t} PRIVATE -Wall -Wextra -UNDEBUG)
    target_include_directories(${_t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(${_t} PRIVATE csilk_http3::h3)
    add_test(NAME ${_t} COMMAND ${_t} WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(${_t} PROPERTIES TIMEOUT 60)
  endforeach()
endif()

if(CSILK_BUILD_FUZZERS AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  add_executable(fuzz_h3 fuzz/fuzz_h3.c)
  target_compile_features(fuzz_h3 PRIVATE c_std_23)
  target_compile_options(fuzz_h3 PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_h3 PRIVATE -fsanitize=fuzzer)
  target_link_libraries(fuzz_h3 PRIVATE csilk_http3::h3)
endif()
