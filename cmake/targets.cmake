# cmake/targets.cmake — modular csilk targets and compatibility aliases

# ── Common target setup ───────────────────────────────────────────────────
# Shared compile-time setup: flags, definitions, include dirs, PCH.
# Eliminates duplication between the target and object setup functions.
function(csilk_compile_setup TARGET)
  target_compile_options(${TARGET} PRIVATE
      "${CSILK_COMMON_FLAGS}"
      "${CSILK_RELEASE_FLAGS}"
      "${CSILK_DEBUG_FLAGS}"
      "${CSILK_AVX2_FLAGS}"
      "$<$<BOOL:${CSILK_HAS_AVX512}>:-DCSILK_HAS_AVX512>"
      "$<$<BOOL:${USE_COVERAGE}>:--coverage;-O0;-g>"
      "$<$<BOOL:${USE_ASAN}>:${CSILK_ASAN_FLAGS}>"
      "$<$<BOOL:${USE_TSAN}>:${CSILK_TSAN_FLAGS}>"
  )
  target_compile_definitions(${TARGET} PRIVATE
      CSILK_SWAGGER_UI_DIR="${CMAKE_CURRENT_SOURCE_DIR}/share/swagger-ui"
      "$<$<BOOL:${CSILK_HAS_POSTGRES}>:HAS_POSTGRES>"
      "$<$<BOOL:${ENABLE_OOM_TEST}>:TEST_OOM>"
      "$<$<BOOL:${DEBUG_ARENA}>:DEBUG_ARENA>"
  )
  target_compile_definitions(${TARGET} PUBLIC
      "$<$<NOT:$<BOOL:${WIN32}>>:_GNU_SOURCE>"
      "$<$<BOOL:${CSILK_HAS_POSTGRES}>:HAS_POSTGRES>"
      "$<$<BOOL:${CSILK_USE_URING_ONLY}>:CSILK_USE_URING>"
      "$<$<BOOL:${CSILK_ENABLE_DB}>:CSILK_HAS_DB=1>"
      "$<$<BOOL:${CSILK_ENABLE_MQ}>:CSILK_HAS_MQ=1>"
      "$<$<BOOL:${CSILK_ENABLE_OBSERVABILITY}>:CSILK_HAS_OBSERVABILITY=1>"
      "$<$<BOOL:${CSILK_ENABLE_OPENAPI}>:CSILK_HAS_OPENAPI=1>"
      "$<$<BOOL:${CSILK_ENABLE_MIDDLEWARE}>:CSILK_HAS_MIDDLEWARE=1>"
      "CSILK_HEADER_BUCKETS=${CSILK_HEADER_BUCKETS}"
      "CSILK_MAX_PARAMS=${CSILK_MAX_PARAMS}"
      "CSILK_MAX_STORAGE=${CSILK_MAX_STORAGE}"
      "CSILK_DEFAULT_ARENA_SIZE=${CSILK_DEFAULT_ARENA_SIZE}"
      "CSILK_ARENA_TIER_COUNT=${CSILK_ARENA_TIER_COUNT}"
      "CSILK_MAX_TLS_CHUNKS=${CSILK_MAX_TLS_CHUNKS}"
      "CSILK_MAX_TLS_CHUNKS_PER_TIER=${CSILK_MAX_TLS_CHUNKS_PER_TIER}"
      "CSILK_TLS_DISPATCH_CAPACITY=${CSILK_TLS_DISPATCH_CAPACITY}"
  )
  target_include_directories(${TARGET} PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
      $<BUILD_INTERFACE:${yyjson_SOURCE_DIR}>
      $<BUILD_INTERFACE:${yyjson_SOURCE_DIR}/src>
  )
  if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.16)
    target_precompile_headers(${TARGET} PRIVATE
        <stdio.h> <stdlib.h> <string.h> <stdint.h> <time.h> <errno.h>
    )
  endif()
endfunction()

function(csilk_target_setup TARGET VISIBILITY TYPE)

  csilk_compile_setup(${TARGET})

  target_link_options(${TARGET} PUBLIC
      "$<$<BOOL:${USE_COVERAGE}>:--coverage>"
      "$<$<BOOL:${USE_ASAN}>:${CSILK_ASAN_FLAGS}>"
      "$<$<BOOL:${USE_TSAN}>:${CSILK_TSAN_FLAGS}>"
  )

  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT APPLE AND NOT WIN32)
    target_link_options(${TARGET} PRIVATE
        "$<$<CONFIG:Release>:-Wl,--gc-sections>"
    )
  endif()

  if(TYPE STREQUAL "SHARED")
    # Restrict dynamic exports to csilk_* for every shared library (the
    # monolithic csilk_shared and each per-module csilk_<mod>_shared), so
    # internal _csilk_* helpers and vendored third-party symbols never leak
    # into the dynamic symbol table.
    if((CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID MATCHES "Clang") AND NOT APPLE AND NOT WIN32)
      target_link_options(${TARGET} PRIVATE "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/libcsilk.map")
    endif()
    if(APPLE)
      set_target_properties(${TARGET} PROPERTIES
          MACOSX_RPATH             TRUE
          INSTALL_NAME_DIR         "@rpath"
          BUILD_RPATH_USE_ORIGIN   TRUE
          BUILD_RPATH              "@loader_path"
          INSTALL_RPATH            "@loader_path"
      )
      target_link_options(${TARGET} PRIVATE "-undefined" "dynamic_lookup")
      if(CMAKE_LIBRARY_PATH AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.13)
        target_link_directories(${TARGET} PRIVATE ${CMAKE_LIBRARY_PATH})
      endif()
    elseif(WIN32)
      set_target_properties(${TARGET} PROPERTIES
          WINDOWS_EXPORT_ALL_SYMBOLS ON
      )
      if(MINGW)
        # MinGW ld disables implicit auto-export as soon as any linked static
        # object (e.g. llhttp/yyjson) carries __declspec(dllexport); explicitly
        # enable --export-all-symbols so all csilk_* symbols are exported.
        target_link_options(${TARGET} PRIVATE "-Wl,--export-all-symbols")
      endif()
    else()
      set_target_properties(${TARGET} PROPERTIES
          BUILD_RPATH_USE_ORIGIN   TRUE
          INSTALL_RPATH            "$ORIGIN"
      )
    endif()
  endif()

  set_target_properties(${TARGET} PROPERTIES
      VERSION "${CSILK_VERSION}"
      SOVERSION "4"
      INTERFACE_COMPILE_FEATURES c_std_23
      POSITION_INDEPENDENT_CODE ON
  )

  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    include(CheckIPOSupported)
    check_ipo_supported(RESULT ipo_supported OUTPUT ipo_error LANGUAGES C)
    if(ipo_supported AND TYPE STREQUAL "SHARED" AND NOT USE_ASAN AND NOT USE_TSAN AND NOT USE_COVERAGE AND NOT WIN32)
      set_target_properties(${TARGET} PROPERTIES INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
  endif()

  target_include_directories(${TARGET} PUBLIC
      $<INSTALL_INTERFACE:include>
  )
endfunction()

# Object libraries are the single compilation owner for each module. Static
# and shared wrappers reuse these objects, so CSILK_BUILD_SHARED does not
# compile the same source files twice.
function(csilk_object_setup TARGET)

  csilk_compile_setup(${TARGET})

  if(CMAKE_INCLUDE_PATH)
    target_include_directories(${TARGET} PRIVATE ${CMAKE_INCLUDE_PATH})
  endif()
  # Give every module OBJECT library PRIVATE visibility only to the shared
  # runtime threading/event-loop headers required across core & optional TUs.
  if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.12)
    foreach(_ext_dep
        Threads::Threads
        csilk::libuv
        uring)
      if(TARGET ${_ext_dep})
        target_link_libraries(${TARGET} PRIVATE ${_ext_dep})
      endif()
    endforeach()
  endif()
  set_target_properties(${TARGET} PROPERTIES
      POSITION_INDEPENDENT_CODE ON
      OPTIMIZE_DEPENDENCIES ON)
endfunction()

set(CSILK_AVX2_FLAGS "")
if(CSILK_HAS_AVX2)
  if(MSVC)
    set(CSILK_AVX2_FLAGS "/arch:AVX2;-D__AVX2__")
  else()
    set(CSILK_AVX2_FLAGS "-mavx2;-D__AVX2__")
  endif()
endif()

function(csilk_link_module TARGET)
  target_link_libraries(${TARGET} PUBLIC ${ARGN})

  # Record declared csilk_* -> csilk_* edges for scripts/check_layer_deps.py.
  foreach(_dependency IN LISTS ARGN)
    if(_dependency MATCHES "^csilk_")
      set_property(GLOBAL APPEND PROPERTY CSILK_LINK_GRAPH_${TARGET} ${_dependency})
    endif()
  endforeach()

  # The OBJECT library is the real compilation owner, so it must see the
  # dependencies' usage requirements (include dirs of libuv/OpenSSL/yaml/...).
  # Linking only the static/shared wrappers left third-party headers reachable
  # solely through compiler default paths: fine on Linux (/usr/include), fatal
  # on macOS where Homebrew's /opt/homebrew/include is not searched.
  if(TARGET ${TARGET}_objects AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.12)
    target_link_libraries(${TARGET}_objects PRIVATE ${ARGN})
  endif()

  if(TARGET ${TARGET}_shared)
    set(_shared_dependencies)
    foreach(_dependency IN LISTS ARGN)
      if(TARGET ${_dependency}_shared)
        list(APPEND _shared_dependencies ${_dependency}_shared)
      else()
        list(APPEND _shared_dependencies ${_dependency})
      endif()
    endforeach()
    target_link_libraries(${TARGET}_shared PUBLIC ${_shared_dependencies})
  endif()
endfunction()

function(csilk_add_module NAME SOURCE_VAR OUTPUT_NAME)
  # Each module owns one OBJECT library. Static module archives, module shared
  # libraries, and the monolithic shared ABI all reuse these objects, so a
  # shared build never recompiles a module source list.
  set(_objects "${NAME}_objects")
  add_library(${_objects} OBJECT ${${SOURCE_VAR}})
  csilk_object_setup(${_objects})

  add_library(${NAME} STATIC $<TARGET_OBJECTS:${_objects}>)
  set_target_properties(${NAME} PROPERTIES OUTPUT_NAME "${OUTPUT_NAME}")
  csilk_target_setup(${NAME} PUBLIC STATIC)

  string(REPLACE "csilk_" "" _short_name "${NAME}")
  add_library(csilk::${_short_name} ALIAS ${NAME})
  set_property(GLOBAL APPEND PROPERTY CSILK_LINK_GRAPH_TARGETS ${NAME})

  if(CSILK_BUILD_SHARED)
    add_library(${NAME}_shared SHARED $<TARGET_OBJECTS:${_objects}>)
    set_target_properties(${NAME}_shared PROPERTIES OUTPUT_NAME "${OUTPUT_NAME}")
    if(MSVC)
      # On MSVC ABI, static archives and DLL import libraries both default to
      # `<name>.lib`, causing duplicate Ninja rules when building both `${NAME}`
      # and `${NAME}_shared` with the same OUTPUT_NAME. Use `.dll.lib` for the
      # shared import library (mirroring MinGW's `.dll.a`).
      set_target_properties(${NAME}_shared PROPERTIES IMPORT_SUFFIX ".dll.lib")
    endif()
    csilk_target_setup(${NAME}_shared PUBLIC SHARED)
    add_library(csilk::${_short_name}_shared ALIAS ${NAME}_shared)
  endif()

  set(CSILK_MODULE_OBJECTS
      ${CSILK_MODULE_OBJECTS}
      $<TARGET_OBJECTS:${_objects}>
      PARENT_SCOPE)
endfunction()

# ── Core Web & HTTP Modules (4 Layered Targets, Always Built) ────────────
set(CSILK_BASE_LAYER_SOURCES
    ${CSILK_BASE_SOURCES}
    ${CSILK_JSON_SOURCES}
    ${CSILK_CRYPTO_SOURCES}
)
set(CSILK_RUNTIME_LAYER_SOURCES
    ${CSILK_RUNTIME_SOURCES}
)
set(CSILK_HTTP_LAYER_SOURCES
    ${CSILK_SERVER_SOURCES}
    ${CSILK_TLS_SOURCES}
    ${CSILK_HTTP_SOURCES}
    ${CSILK_HTTP2_SOURCES}
    ${CSILK_PROTOCOLS_SOURCES}
)
set(CSILK_APP_LAYER_SOURCES
    ${CSILK_APP_SOURCES}
    ${CSILK_MIDDLEWARE_SOURCES}
)

csilk_add_module(csilk_base CSILK_BASE_LAYER_SOURCES "csilk-base")
csilk_add_module(csilk_runtime CSILK_RUNTIME_LAYER_SOURCES "csilk-runtime")
csilk_add_module(csilk_http CSILK_HTTP_LAYER_SOURCES "csilk-http")
csilk_add_module(csilk_app CSILK_APP_LAYER_SOURCES "csilk-app")

# ── Optional Feature Modules (Controlled via CSILK_ENABLE_* / CSILK_BUILD_STABLE) ──
if(CSILK_ENABLE_MQ)
  csilk_add_module(csilk_mq CSILK_MQ_SOURCES "csilk-mq")
endif()
if(CSILK_ENABLE_DB)
  csilk_add_module(csilk_db CSILK_DB_SOURCES "csilk-db")
endif()
if(CSILK_ENABLE_OBSERVABILITY)
  csilk_add_module(csilk_observability CSILK_OBSERVABILITY_SOURCES "csilk-observability")
endif()
if(CSILK_ENABLE_OPENAPI)
  csilk_add_module(csilk_openapi CSILK_OPENAPI_MODULE_SOURCES "csilk-openapi")
endif()
if(CSILK_ENABLE_MIDDLEWARE)
  csilk_add_module(csilk_middleware CSILK_MIDDLEWARE_MODULE_SOURCES "csilk-middleware")
endif()

# ── Static module dependencies ────────────────────────────────────────────
if(CSILK_USE_URING)
  csilk_link_module(csilk_base yyjson OpenSSL::Crypto Threads::Threads uring)
else()
  csilk_link_module(csilk_base yyjson OpenSSL::Crypto Threads::Threads csilk::libuv)
endif()
if(WIN32)
  csilk_link_module(csilk_base ws2_32 iphlpapi psapi userenv advapi32 bcrypt)
elseif(NOT APPLE)
  target_link_libraries(csilk_base PRIVATE m)
  if(TARGET csilk_base_shared)
    target_link_libraries(csilk_base_shared PRIVATE m)
  endif()
endif()

csilk_link_module(csilk_runtime
    csilk_base
    OpenSSL::SSL
    OpenSSL::Crypto
    Threads::Threads
)
if(TARGET csilk::yaml)
  csilk_link_module(csilk_runtime csilk::yaml)
endif()
if(CSILK_USE_URING)
  csilk_link_module(csilk_runtime uring)
else()
  csilk_link_module(csilk_runtime csilk::libuv)
  target_compile_definitions(csilk_runtime PUBLIC CSILK_USE_LIBUV)
  if(TARGET csilk_runtime_shared)
    target_compile_definitions(csilk_runtime_shared PUBLIC CSILK_USE_LIBUV)
  endif()
endif()
if(NOT APPLE AND NOT WIN32)
  target_link_libraries(csilk_runtime PRIVATE m)
  if(TARGET csilk_runtime_shared)
    target_link_libraries(csilk_runtime_shared PRIVATE m)
  endif()
endif()

# csilk_io_* wrappers in <csilk/core/sys_io.h> and <csilk/core/sync.h> are
# static inline in the libuv backend, so every module whose objects reference
# them must link the I/O backend directly.
csilk_link_module(csilk_http
    csilk_runtime
    csilk_base
    nghttp2
    ZLIB::ZLIB
    OpenSSL::SSL
    OpenSSL::Crypto
)
if(TARGET csilk::llhttp)
  csilk_link_module(csilk_http csilk::llhttp)
endif()

csilk_link_module(csilk_app
    csilk_http
    csilk_runtime
    csilk_base
    ZLIB::ZLIB
    OpenSSL::Crypto
    Threads::Threads
)

if(CSILK_ENABLE_MQ)
  if(TARGET csilk::libuv)
    csilk_link_module(csilk_mq csilk_http csilk_runtime csilk::libuv)
  else()
    csilk_link_module(csilk_mq csilk_http csilk_runtime)
  endif()
endif()
if(CSILK_ENABLE_DB)
  csilk_link_module(csilk_db csilk_http csilk_runtime csilk_base SQLite3::SQLite3)
  if(TARGET csilk::pq)
    csilk_link_module(csilk_db csilk::pq)
  endif()
endif()
if(CSILK_ENABLE_OBSERVABILITY)
  csilk_link_module(csilk_observability csilk_app csilk_http csilk_runtime csilk_base Threads::Threads)
endif()
if(CSILK_ENABLE_OPENAPI)
  csilk_link_module(csilk_openapi csilk_app csilk_http csilk_runtime csilk_base Threads::Threads)
endif()
if(CSILK_ENABLE_MIDDLEWARE)
  csilk_link_module(csilk_middleware csilk_app csilk_http csilk_runtime csilk_base Threads::Threads)
  if(CSILK_ENABLE_OBSERVABILITY)
    # C7a: _csilk_metrics_inc_* counter definitions moved to the observability module
    csilk_link_module(csilk_middleware csilk_observability)
  endif()
endif()

# ── Declared link graph (consumed by scripts/check_layer_deps.py) ─────────
# One line per module: <target>|<static archive>|<declared csilk_* deps...>
get_property(_csilk_graph_targets GLOBAL PROPERTY CSILK_LINK_GRAPH_TARGETS)
set(_csilk_graph_content "")
foreach(_graph_target IN LISTS _csilk_graph_targets)
  get_property(_graph_deps GLOBAL PROPERTY CSILK_LINK_GRAPH_${_graph_target})
  if(_graph_deps)
    list(REMOVE_DUPLICATES _graph_deps)
  endif()
  string(REPLACE ";" " " _graph_deps "${_graph_deps}")
  string(APPEND _csilk_graph_content
      "${_graph_target}|$<TARGET_FILE:${_graph_target}>|${_graph_deps}\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/csilk_link_graph.txt" CONTENT "${_csilk_graph_content}")

if(_csilk_graph_targets)
  add_custom_target(csilk_libs DEPENDS ${_csilk_graph_targets})
endif()

# ── Umbrella targets ──────────────────────────────────────────────────────
add_library(csilk INTERFACE)

set(CSILK_ENABLED_MODULES
    csilk_app
    csilk_http
    csilk_runtime
    csilk_base
    yyjson
)
if(CSILK_ENABLE_DB)
  list(APPEND CSILK_ENABLED_MODULES csilk_db)
endif()
if(CSILK_ENABLE_MQ)
  list(APPEND CSILK_ENABLED_MODULES csilk_mq)
endif()
if(CSILK_ENABLE_OBSERVABILITY)
  list(APPEND CSILK_ENABLED_MODULES csilk_observability)
endif()
if(CSILK_ENABLE_OPENAPI)
  list(APPEND CSILK_ENABLED_MODULES csilk_openapi)
endif()
if(CSILK_ENABLE_MIDDLEWARE)
  list(APPEND CSILK_ENABLED_MODULES csilk_middleware)
endif()
if(CSILK_USE_URING AND TARGET uring)
  list(APPEND CSILK_ENABLED_MODULES uring)
endif()

# The Web Core layers are strictly acyclic (base <- runtime <- http <- app);
# a linker group still lets consumers list CSILK_ENABLED_MODULES in any order.
#
# The OpenAPI module registers CSILK_CAP_OPENAPI_OPS from a constructor in
# swagger_serve.c. No consumer references its symbols directly, so the linker
# may dead-strip the whole archive and the built-in /openapi.json, /docs and
# /swagger routes are never registered. WHOLE_ARCHIVE is supported on Apple
# too (CMake emits -force_load there), so apply it independently of RESCAN.
# LINK_GROUP:RESCAN itself is only available on GNU/Clang non-Apple toolchains.
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24 AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  if(APPLE AND NOT CMAKE_C_LINK_LIBRARY_USING_WHOLE_ARCHIVE_SUPPORTED)
    # CMake before 3.29 derives linker features from the compiler ID. On Apple
    # with a non-AppleClang compiler (e.g. Homebrew LLVM) the feature is not
    # auto-detected, even though ld64 supports -force_load.
    set(CMAKE_C_LINK_LIBRARY_USING_WHOLE_ARCHIVE "LINKER:-force_load,<LIB_ITEM>")
    set(CMAKE_C_LINK_LIBRARY_USING_WHOLE_ARCHIVE_SUPPORTED TRUE)
    set(CMAKE_C_LINK_LIBRARY_WHOLE_ARCHIVE_ATTRIBUTES
        LIBRARY_TYPE=STATIC DEDUPLICATION=YES OVERRIDE=DEFAULT)
  endif()
  if(CSILK_ENABLE_OPENAPI)
    target_link_libraries(csilk INTERFACE
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,csilk_openapi>"
    )
  endif()
endif()
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24 AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT APPLE AND NOT MSVC)
  target_link_libraries(csilk INTERFACE
      "$<LINK_GROUP:RESCAN;${CSILK_ENABLED_MODULES}>"
  )
else()
  target_link_libraries(csilk INTERFACE ${CSILK_ENABLED_MODULES})
endif()
# Transitive INTERFACE libraries referenced only through a LINK_GROUP genex
# are dropped by CMake releases before 4.x. Link external INTERFACE deps explicitly.
if(CSILK_USE_URING)
  if(TARGET uring)
    target_link_libraries(csilk INTERFACE uring)
  endif()
else()
  if(TARGET csilk::libuv)
    target_link_libraries(csilk INTERFACE csilk::libuv)
  endif()
endif()
target_include_directories(csilk INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
add_library(csilk::csilk ALIAS csilk)

if(CSILK_BUILD_SHARED)
  # The monolithic shared library remains the compatibility ABI artifact.
  # It reuses the module object closure of enabled modules.
  add_library(csilk_shared SHARED ${CSILK_MODULE_OBJECTS})
  set_target_properties(csilk_shared PROPERTIES OUTPUT_NAME "csilk")
  csilk_target_setup(csilk_shared PUBLIC SHARED)
  # The monolithic csilk_shared target reuses module object libraries but is
  # not itself part of the declared link graph, so its per-module static
  # archives are not guaranteed to be built by `cmake --build build
  # --target csilk_shared`. Depend csilk_shared on csilk_libs so gates that
  # measure per-module archives (check_tier_gates.sh --t2-frozen-check /
  # --update-t2-baseline) can run against a build that only produced the
  # shared umbrella.
  add_dependencies(csilk_shared csilk_libs)
  target_link_libraries(csilk_shared PRIVATE
      OpenSSL::SSL
      OpenSSL::Crypto
      ZLIB::ZLIB
      yyjson
      nghttp2
  )
  if(CSILK_ENABLE_DB)
    target_link_libraries(csilk_shared PRIVATE SQLite3::SQLite3)
    if(TARGET csilk::pq)
      target_link_libraries(csilk_shared PRIVATE csilk::pq)
    endif()
  endif()
  if(TARGET csilk::yaml)
    target_link_libraries(csilk_shared PRIVATE csilk::yaml)
  endif()
  if(TARGET csilk::llhttp)
    target_link_libraries(csilk_shared PRIVATE csilk::llhttp)
  endif()
  if(CSILK_USE_URING)
    target_link_libraries(csilk_shared PUBLIC uring Threads::Threads)
  else()
    target_link_libraries(csilk_shared PUBLIC csilk::libuv Threads::Threads)
    target_compile_definitions(csilk_shared PUBLIC CSILK_USE_LIBUV)
  endif()
  if(WIN32)
    target_link_libraries(csilk_shared PUBLIC ws2_32 iphlpapi psapi userenv advapi32 bcrypt)
  elseif(NOT APPLE)
    target_link_libraries(csilk_shared PRIVATE m ${CMAKE_DL_LIBS})
  endif()
  add_library(csilk::shared ALIAS csilk_shared)
  message(STATUS "Shared library builds enabled: libcsilk*.so")
endif()
