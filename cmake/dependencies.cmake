# cmake/dependencies.cmake — FetchContent and find_package for all dependencies

include(FetchContent)

# ── I/O Backend (libuv) ──────────────────────────────────────────────────
find_package(PkgConfig QUIET)
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(LIBUV QUIET IMPORTED_TARGET libuv)
  endif()
  if(TARGET PkgConfig::LIBUV)
    if(NOT TARGET csilk::libuv)
      add_library(csilk::libuv INTERFACE IMPORTED)
      target_link_libraries(csilk::libuv INTERFACE PkgConfig::LIBUV)
    endif()
    message(STATUS "Found libuv via pkg-config")
  else()
    find_package(libuv CONFIG QUIET)
    set(_csilk_uv_target "")
    foreach(_uv_cand IN ITEMS libuv::uv libuv::uv_a uv uv_a)
      if(TARGET ${_uv_cand})
        set(_csilk_uv_target "${_uv_cand}")
        break()
      endif()
    endforeach()
    if(_csilk_uv_target)
      if(NOT TARGET csilk::libuv)
        add_library(csilk::libuv INTERFACE IMPORTED)
        target_link_libraries(csilk::libuv INTERFACE ${_csilk_uv_target})
      endif()
      message(STATUS "Found libuv via CMake config (${_csilk_uv_target})")
    else()
      find_library(LIBUV_LIB NAMES uv libuv uv_a)
      find_path(LIBUV_INCLUDE_DIR uv.h)
      if(LIBUV_LIB AND LIBUV_INCLUDE_DIR)
        message(STATUS "Found system libuv: ${LIBUV_LIB}")
        if(NOT TARGET csilk::libuv)
          add_library(csilk::libuv INTERFACE IMPORTED)
          set_target_properties(csilk::libuv PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${LIBUV_INCLUDE_DIR}"
            INTERFACE_LINK_LIBRARIES "${LIBUV_LIB}"
          )
        endif()
      else()
        message(FATAL_ERROR "libuv not found on system. Please install libuv-dev.")
      endif()
    endif()
  endif()

# ── HTTP/1 Parser (llhttp) ────────────────────────────────────────────────
find_library(LLHTTP_LIB NAMES llhttp libllhttp)
if(NOT LLHTTP_LIB)
  message(STATUS "System llhttp not found — fetching from source and creating csilk::llhttp")
  FetchContent_Declare(
    llhttp
    GIT_REPOSITORY https://github.com/nodejs/llhttp.git
    GIT_TAG        release/v9.4.1
  )
  # llhttp's CMakeLists.txt calls project() with no language arguments, which
  # on Windows picks up both C and C++ compilers.  Under clang-cl + vcpkg the
  # default C++ compiler is clang++ (GNU-like) while C is clang-cl (MSVC-like),
  # triggering CMake's "mixed frontend variants" fatal error.  Force the C++
  # compiler to match the C compiler so both languages use the MSVC frontend.
  if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND WIN32 AND CMAKE_C_COMPILER_FRONTEND_VARIANT MATCHES "MSVC")
    find_program(_CSILK_CLANG_CL "clang-cl")
    if(_CSILK_CLANG_CL)
      set(CMAKE_CXX_COMPILER "${_CSILK_CLANG_CL}" CACHE FILEPATH "Force C++ compiler to match C (MSVC frontend)" FORCE)
    endif()
  endif()
  FetchContent_MakeAvailable(llhttp)
  if(llhttp_SOURCE_DIR)
    include_directories(${llhttp_SOURCE_DIR}/include)
    set(LLHTTP_SOURCES
      ${llhttp_SOURCE_DIR}/src/api.c
      ${llhttp_SOURCE_DIR}/src/http.c
      ${llhttp_SOURCE_DIR}/src/llhttp.c
    )
    if(NOT TARGET csilk_llhttp)
      add_library(csilk_llhttp STATIC ${LLHTTP_SOURCES})
      set_target_properties(csilk_llhttp PROPERTIES POSITION_INDEPENDENT_CODE ON)
      target_include_directories(csilk_llhttp PUBLIC
        $<BUILD_INTERFACE:${llhttp_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
      )
      add_library(csilk::llhttp ALIAS csilk_llhttp)
    endif()
  endif()
else()
  message(STATUS "Found system llhttp: ${LLHTTP_LIB}")
  find_path(LLHTTP_INCLUDE_DIR llhttp.h)
  if(NOT TARGET csilk::llhttp)
    add_library(csilk::llhttp INTERFACE IMPORTED)
    if(LLHTTP_INCLUDE_DIR)
      set_target_properties(csilk::llhttp PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${LLHTTP_INCLUDE_DIR}")
    endif()
    set_target_properties(csilk::llhttp PROPERTIES INTERFACE_LINK_LIBRARIES "${LLHTTP_LIB}")
  endif()
endif()

# ── JSON Engine (yyjson) ──────────────────────────────────────────────────
FetchContent_Declare(
  yyjson
  GIT_REPOSITORY https://github.com/ibireme/yyjson.git
  GIT_TAG        0.12.0
  GIT_SHALLOW    TRUE
  GIT_SUBMODULES ""
)
FetchContent_MakeAvailable(yyjson)

# ── HTTP/2 Engine (nghttp2) ───────────────────────────────────────────────
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(LIBNGHTTP2 QUIET IMPORTED_TARGET libnghttp2)
endif()
if(TARGET PkgConfig::LIBNGHTTP2)
  if(NOT TARGET nghttp2)
    add_library(nghttp2 INTERFACE IMPORTED)
    target_link_libraries(nghttp2 INTERFACE PkgConfig::LIBNGHTTP2)
  endif()
  message(STATUS "Found nghttp2 via pkg-config")
else()
  find_package(unofficial-nghttp2 CONFIG QUIET)
  find_package(nghttp2 CONFIG QUIET)
  set(_csilk_h2_target "")
  foreach(_h2_cand IN ITEMS unofficial::nghttp2::nghttp2 nghttp2::nghttp2 nghttp2::nghttp2_static)
    if(TARGET ${_h2_cand})
      set(_csilk_h2_target "${_h2_cand}")
      break()
    endif()
  endforeach()
  if(_csilk_h2_target)
    if(NOT TARGET nghttp2)
      add_library(nghttp2 INTERFACE IMPORTED)
      target_link_libraries(nghttp2 INTERFACE ${_csilk_h2_target})
    endif()
    message(STATUS "Found nghttp2 via CMake config (${_csilk_h2_target})")
  else()
    find_library(NGHTTP2_LIB NAMES nghttp2 libnghttp2)
    find_path(NGHTTP2_INCLUDE_DIR nghttp2/nghttp2.h)
    if(NGHTTP2_LIB AND NGHTTP2_INCLUDE_DIR)
      message(STATUS "Found system nghttp2: ${NGHTTP2_LIB}")
      if(NOT TARGET nghttp2)
        add_library(nghttp2 INTERFACE IMPORTED)
        set_target_properties(nghttp2 PROPERTIES
          INTERFACE_INCLUDE_DIRECTORIES "${NGHTTP2_INCLUDE_DIR}"
          INTERFACE_LINK_LIBRARIES "${NGHTTP2_LIB}"
        )
      endif()
    else()
      set(ENABLE_LIB_ONLY ON CACHE BOOL "" FORCE)
      set(ENABLE_SHARED_LIB OFF CACHE BOOL "" FORCE)
      set(ENABLE_STATIC_LIB ON CACHE BOOL "" FORCE)
      set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
      set(ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
      set(ENABLE_TESTS OFF CACHE BOOL "" FORCE)
      FetchContent_Declare(
        nghttp2
        GIT_REPOSITORY https://github.com/nghttp2/nghttp2.git
        GIT_TAG        v1.61.0
        GIT_SHALLOW    TRUE
        GIT_SUBMODULES ""
      )
      FetchContent_MakeAvailable(nghttp2)
      if(nghttp2_SOURCE_DIR)
        include_directories(${nghttp2_SOURCE_DIR}/lib/includes)
        include_directories(${nghttp2_BINARY_DIR}/lib/includes)
        if(TARGET nghttp2_static AND NOT TARGET nghttp2)
          add_library(nghttp2 INTERFACE IMPORTED)
          target_link_libraries(nghttp2 INTERFACE nghttp2_static)
        endif()
      endif()
    endif()
  endif()
endif()

# ── SSL & Threads (OpenSSL, Threads) ──────────────────────────────────────
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
find_package(OpenSSL 1.1.1 REQUIRED)
message(STATUS "Found OpenSSL: ${OPENSSL_VERSION}")

# ── Compression & Storage (ZLIB, SQLite3) ────────────────────────────────
find_package(ZLIB 1.2 REQUIRED)
message(STATUS "Found zlib: ${ZLIB_VERSION_STRING}")
if(CSILK_ENABLE_DB)
  find_package(SQLite3 3.20 QUIET)
  if(NOT SQLite3_FOUND)
    find_package(unofficial-sqlite3 CONFIG QUIET)
    if(TARGET unofficial::sqlite3::sqlite3)
      set(SQLite3_VERSION "vcpkg")
      if(NOT TARGET SQLite3::SQLite3)
        add_library(SQLite3::SQLite3 INTERFACE IMPORTED)
        target_link_libraries(SQLite3::SQLite3 INTERFACE unofficial::sqlite3::sqlite3)
      endif()
      if(NOT TARGET SQLite::SQLite3)
        add_library(SQLite::SQLite3 INTERFACE IMPORTED)
        target_link_libraries(SQLite::SQLite3 INTERFACE unofficial::sqlite3::sqlite3)
      endif()
    else()
      find_package(SQLite3 3.20 REQUIRED)
    endif()
  endif()
  message(STATUS "Found sqlite3: ${SQLite3_VERSION}")
  if(TARGET SQLite::SQLite3 AND NOT TARGET SQLite3::SQLite3)
    add_library(SQLite3::SQLite3 INTERFACE IMPORTED)
    target_link_libraries(SQLite3::SQLite3 INTERFACE SQLite::SQLite3)
  endif()
  if(TARGET SQLite3::SQLite3 AND NOT TARGET SQLite::SQLite3)
    add_library(SQLite::SQLite3 INTERFACE IMPORTED)
    target_link_libraries(SQLite::SQLite3 INTERFACE SQLite3::SQLite3)
  endif()
endif()

# ── YAML Parser (libyaml) ─────────────────────────────────────────────────
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(YAML QUIET IMPORTED_TARGET yaml>=0.2.0)
  if(NOT TARGET PkgConfig::YAML)
    pkg_check_modules(YAML QUIET IMPORTED_TARGET yaml-0.1>=0.2.0)
  endif()
endif()
if(TARGET PkgConfig::YAML)
  if(NOT TARGET csilk::yaml)
    add_library(csilk::yaml INTERFACE IMPORTED)
    target_link_libraries(csilk::yaml INTERFACE PkgConfig::YAML)
  endif()
  set(YAML_FOUND TRUE)
else()
  find_package(yaml CONFIG QUIET)
  if(TARGET yaml)
    if(NOT TARGET csilk::yaml)
      add_library(csilk::yaml INTERFACE IMPORTED)
      target_link_libraries(csilk::yaml INTERFACE yaml)
    endif()
    set(YAML_FOUND TRUE)
  else()
    find_library(YAML_LIB NAMES yaml libyaml)
    find_path(YAML_INCLUDE_DIR yaml.h PATH_SUFFIXES yaml)
    if(YAML_LIB AND YAML_INCLUDE_DIR)
      set(YAML_FOUND TRUE)
      if(NOT TARGET csilk::yaml)
        add_library(csilk::yaml INTERFACE IMPORTED)
        set_target_properties(csilk::yaml PROPERTIES
          INTERFACE_INCLUDE_DIRECTORIES "${YAML_INCLUDE_DIR}"
          INTERFACE_LINK_LIBRARIES "${YAML_LIB}"
        )
      endif()
    endif()
  endif()
endif()
if(NOT YAML_FOUND)
  message(FATAL_ERROR "libyaml >= 0.2.0 not found. Install libyaml-dev.\n"
    "  Debian/Ubuntu: sudo apt install libyaml-dev\n"
    "  macOS: brew install libyaml")
endif()
message(STATUS "Found libyaml target")

# ── Include Directories & Version Config ──────────────────────────────────
include_directories(include)
include_directories(src)
include_directories(${CMAKE_CURRENT_BINARY_DIR}/include)
include_directories(${yyjson_SOURCE_DIR})

configure_file(
  include/csilk/version.h.in
  ${CMAKE_CURRENT_BINARY_DIR}/include/csilk/version.h
  @ONLY
)
configure_file(
  python/csilk/_version.py.in
  ${CMAKE_CURRENT_SOURCE_DIR}/python/csilk/_version.py
  @ONLY
)

# ── Optional Database Client Drivers (built-in: PostgreSQL; MySQL/Redis/MongoDB live in contrib/db-drivers) ──
if(CSILK_ENABLE_DB)
# Find PostgreSQL
find_library(PQ_LIB NAMES pq libpq)
if(PQ_LIB)
  message(STATUS "Found PostgreSQL client library: ${PQ_LIB}")
  find_path(PQ_INCLUDE_DIR libpq-fe.h PATHS /usr/include/postgresql /usr/local/include/postgresql)
  if(PQ_INCLUDE_DIR)
    include_directories(${PQ_INCLUDE_DIR})
    message(STATUS "Found PostgreSQL include dir: ${PQ_INCLUDE_DIR}")
    if(NOT TARGET csilk::pq)
      add_library(csilk::pq INTERFACE IMPORTED)
      set_target_properties(csilk::pq PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${PQ_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${PQ_LIB}"
      )
    endif()
    set(CSILK_HAS_POSTGRES TRUE)
  endif()
else()
  message(STATUS "PostgreSQL client library not found — postgres driver will not build")
endif()
endif() # CSILK_ENABLE_DB
