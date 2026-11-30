# cmake/manifest.cmake — parse cmake/modules.manifest into parallel CMake lists.
#
# Included by cmake/options.cmake. cmake/modules.manifest is the single source
# of truth for the module set; this file exposes it to the CMake build so
# cmake/install.cmake can derive generated artifacts from it without maintaining
# a second list.
#
# Exposed variables (optional modules: supported + experimental):
#   CSILK_MANIFEST_COUNT / CSILK_MANIFEST_LAST (count and last index)
#   CSILK_MANIFEST_OPTIONS, _TARGETS, _SHORTS, _PCS, _GUARDS, _HEADERS,
#   _SOURCE_VARS, _TIERS (parallel lists, index 0..LAST)
#
# Exposed variables (core Web Core layers: tier == core):
#   CSILK_MANIFEST_CORE_TARGETS, _CORE_SHORTS, _CORE_PCS, _CORE_SOURCE_VARS

set(CSILK_MANIFEST_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules.manifest")
if(NOT EXISTS "${CSILK_MANIFEST_FILE}")
    message(FATAL_ERROR "csilk module manifest missing: ${CSILK_MANIFEST_FILE}")
endif()

set(CSILK_MANIFEST_OPTIONS "")
set(CSILK_MANIFEST_TARGETS "")
set(CSILK_MANIFEST_SHORTS "")
set(CSILK_MANIFEST_PCS "")
set(CSILK_MANIFEST_GUARDS "")
set(CSILK_MANIFEST_HEADERS "")
set(CSILK_MANIFEST_SOURCE_VARS "")
set(CSILK_MANIFEST_TIERS "")

set(CSILK_MANIFEST_CORE_TARGETS "")
set(CSILK_MANIFEST_CORE_SHORTS "")
set(CSILK_MANIFEST_CORE_PCS "")
set(CSILK_MANIFEST_CORE_SOURCE_VARS "")

file(STRINGS "${CSILK_MANIFEST_FILE}" _csilk_manifest_lines)
foreach(_line IN LISTS _csilk_manifest_lines)
    string(STRIP "${_line}" _line)
    # Skip blank/comment lines and any fragment produced by a stray encoding
    # character: a real record must contain all of its pipe separators.
    if(_line STREQUAL "" OR _line MATCHES "^#" OR NOT _line MATCHES "\\|")
        continue()
    endif()
    string(REPLACE "|" ";" _fields "${_line}")
    list(LENGTH _fields _field_count)
    if(NOT _field_count EQUAL 12)
        message(FATAL_ERROR
            "Malformed csilk module manifest line (expected 12 pipe-separated fields, "
            "got ${_field_count}): ${_line}")
    endif()
    list(GET _fields 0 _option)
    list(GET _fields 1 _target)
    list(GET _fields 2 _short)
    list(GET _fields 3 _pc)
    list(GET _fields 4 _guard)
    list(GET _fields 5 _header)
    list(GET _fields 6 _sources_var)
    list(GET _fields 7 _tier)
    list(GET _fields 8 _ext_runtime)
    list(GET _fields 9 _api_budget)
    list(GET _fields 10 _coupling_max)
    list(GET _fields 11 _test_ratio_floor)
    if(NOT (_tier STREQUAL "core" OR _tier STREQUAL "supported" OR _tier STREQUAL "experimental"))
        message(FATAL_ERROR
            "Malformed csilk module manifest tier '${_tier}' (expected core|supported|experimental): ${_line}")
    endif()
    if(_tier STREQUAL "core")
        list(APPEND CSILK_MANIFEST_CORE_TARGETS "${_target}")
        list(APPEND CSILK_MANIFEST_CORE_SHORTS "${_short}")
        list(APPEND CSILK_MANIFEST_CORE_PCS "${_pc}")
        list(APPEND CSILK_MANIFEST_CORE_SOURCE_VARS "${_sources_var}")
    else()
        list(APPEND CSILK_MANIFEST_OPTIONS "${_option}")
        list(APPEND CSILK_MANIFEST_TARGETS "${_target}")
        list(APPEND CSILK_MANIFEST_SHORTS "${_short}")
        list(APPEND CSILK_MANIFEST_PCS "${_pc}")
        list(APPEND CSILK_MANIFEST_GUARDS "${_guard}")
        list(APPEND CSILK_MANIFEST_HEADERS "${_header}")
        list(APPEND CSILK_MANIFEST_SOURCE_VARS "${_sources_var}")
        list(APPEND CSILK_MANIFEST_TIERS "${_tier}")
    endif()
endforeach()
unset(_csilk_manifest_lines)

list(LENGTH CSILK_MANIFEST_OPTIONS CSILK_MANIFEST_COUNT)
if(CSILK_MANIFEST_COUNT EQUAL 0)
    message(FATAL_ERROR "csilk module manifest has no optional records: ${CSILK_MANIFEST_FILE}")
endif()
math(EXPR CSILK_MANIFEST_LAST "${CSILK_MANIFEST_COUNT} - 1")
