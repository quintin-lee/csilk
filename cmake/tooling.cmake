# cmake/tooling.cmake — clang-format, clang-tidy, doxygen, coverage, benchmarks, profiling

# ── clang-format ──────────────────────────────────────────────────────────
# Formatting must be reproducible across contributor machines and CI.  The
# version is pinned because clang-format changed declaration alignment and
# argument-continuation behavior in releases after 18, so formatting under a
# newer release produces drifting output (matching source files would fail
# the CI lint job pinned to the Ubuntu 24.04 style).  Update the pin and the
# CI install list together when the whole tree is reformatted.
set(CSILK_CLANG_FORMAT_VERSION 18)
find_program(CLANG_FORMAT_EXECUTABLE
             NAMES clang-format-${CSILK_CLANG_FORMAT_VERSION}
                   clang-format-18.0 clang-format-18 clang-format
             HINTS /usr/lib/llvm18/bin /usr/lib/llvm-18/bin
             NO_DEFAULT_PATH)
if(NOT CLANG_FORMAT_EXECUTABLE)
    find_program(CLANG_FORMAT_EXECUTABLE
                 NAMES clang-format-${CSILK_CLANG_FORMAT_VERSION}
                       clang-format-18.0 clang-format-18 clang-format)
endif()
if(CLANG_FORMAT_EXECUTABLE)
    message(STATUS "Found clang-format: ${CLANG_FORMAT_EXECUTABLE}")

    file(GLOB_RECURSE CSILK_FORMAT_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/*.h"
    )
    # Standalone contrib packages share the root .clang-format; include them in
    # the gate too (skipping any in-tree CMake build output directories).
    file(GLOB_RECURSE CSILK_CONTRIB_FORMAT_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/contrib/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/contrib/*.h"
    )
    list(FILTER CSILK_CONTRIB_FORMAT_FILES EXCLUDE REGEX "/build[^/]*/")
    list(APPEND CSILK_FORMAT_FILES ${CSILK_CONTRIB_FORMAT_FILES})

    add_custom_target(format
        COMMAND ${CMAKE_COMMAND}
            -DCLANG_FORMAT=${CLANG_FORMAT_EXECUTABLE}
            -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/format.cmake
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Formatting C/H files with clang-format..."
    )

    add_custom_target(check-format
        COMMAND ${CLANG_FORMAT_EXECUTABLE} --dry-run --Werror ${CSILK_FORMAT_FILES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Checking code formatting (dry-run)..."
    )

    add_compile_options(-Werror=implicit-function-declaration)
endif()

# ── Doxygen ───────────────────────────────────────────────────────────────
find_program(DOXYGEN_EXECUTABLE doxygen)
find_program(CURL_EXECUTABLE curl)
if(DOXYGEN_EXECUTABLE)
    set(MERMAID_JS "${CMAKE_CURRENT_SOURCE_DIR}/docs/assets/mermaid.min.js")
    set(MERMAID_URL "https://cdn.jsdelivr.net/npm/mermaid@11/dist/mermaid.min.js")
    if(CURL_EXECUTABLE)
        add_custom_target(docs
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/docs/assets"
            COMMAND ${CURL_EXECUTABLE} -fsSL --connect-timeout 10 --retry 3 -o "${MERMAID_JS}" "${MERMAID_URL}"
            COMMAND ${CMAKE_COMMAND} -DSRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}" -DBIN_DIR="${CMAKE_CURRENT_BINARY_DIR}" -DCSILK_VERSION="${CSILK_VERSION}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen-doxyfile.cmake
            COMMAND ${DOXYGEN_EXECUTABLE} "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile"
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            COMMENT "Generating documentation with Doxygen (Mermaid diagrams enabled)"
        )
        message(STATUS "Found curl: ${CURL_EXECUTABLE}")
    else()
        add_custom_target(docs
            COMMAND ${CMAKE_COMMAND} -DSRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}" -DBIN_DIR="${CMAKE_CURRENT_BINARY_DIR}" -DCSILK_VERSION="${CSILK_VERSION}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen-doxyfile.cmake
            COMMAND ${DOXYGEN_EXECUTABLE} "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile"
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
            COMMENT "Generating documentation with Doxygen (curl not found, Mermaid may be disabled)"
        )
        message(WARNING "curl not found — Mermaid diagrams may not render in Doxygen output")
    endif()
    add_custom_target(doxygen DEPENDS docs)
endif()

# ── clang-tidy ────────────────────────────────────────────────────────────
find_program(CLANG_TIDY_EXECUTABLE clang-tidy)
if(CLANG_TIDY_EXECUTABLE)
    add_custom_target(tidy
        COMMAND ${CLANG_TIDY_EXECUTABLE}
            --quiet
            --warnings-as-errors="*"
            --extra-arg=-Wno-everything
            -p ${CMAKE_CURRENT_BINARY_DIR}
            ${CSILK_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Running clang-tidy on source files (using .clang-tidy config)"
    )
    message(STATUS "Found clang-tidy: ${CLANG_TIDY_EXECUTABLE}")
else()
    message(STATUS "clang-tidy not found — skipping")
endif()

# ── Code coverage ─────────────────────────────────────────────────────────
if(USE_COVERAGE)
    find_program(GCOVR_EXECUTABLE gcovr)
    if(GCOVR_EXECUTABLE)
        add_custom_target(coverage
            COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
            COMMAND ${GCOVR_EXECUTABLE} --root ${CMAKE_SOURCE_DIR}
                --filter "src/"
                --exclude "tests/"
                --exclude "examples/"
                --exclude "build_release/"
                --exclude "src/modules/observability/flamegraph.c"
                --exclude "src/modules/db/redis_storage.c"
                --html-details ${CMAKE_BINARY_DIR}/coverage/index.html
                --xml ${CMAKE_BINARY_DIR}/coverage/coverage.xml
                --print-summary
                --fail-under-line 74
            COMMAND ${CMAKE_COMMAND} -E env bash
                ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_tier_gates.sh
                --coverage-xml ${CMAKE_BINARY_DIR}/coverage/coverage.xml
                --exclude-live-db-drivers
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
            DEPENDS run_tests
            COMMENT "Generating code coverage report (74% global + per-tier gates)"
        )
        add_custom_target(coverage_summary
            COMMAND ${GCOVR_EXECUTABLE} --root ${CMAKE_SOURCE_DIR}
                --filter "src/"
                --exclude "tests/"
                --exclude "examples/"
                --exclude "build_release/"
                --print-summary
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
            DEPENDS run_tests
            COMMENT "Printing coverage summary"
        )
    else()
        message(WARNING "gcovr not found — install with 'pip install gcovr' for coverage reports")
        add_custom_target(coverage
            COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
            COMMENT "gcovr not found — tests run without coverage report"
        )
    endif()
endif()

# ── Module manifest consistency gate (single source of truth) ─────────────
add_custom_target(check-module-manifest
    COMMAND ${CMAKE_COMMAND} -E env bash
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_module_manifest.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Validating all derived module sites against cmake/modules.manifest"
)

add_custom_target(check-doc-paths
    COMMAND ${CMAKE_COMMAND} -E env python3
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_docs_paths.py
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Scanning documentation for stale src/ and include/ references"
)

add_custom_target(check-tier-gates
    COMMAND ${CMAKE_COMMAND} -E env bash
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_tier_gates.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Validating per-tier minimum test counts against cmake/modules.manifest"
)

find_program(PYTHON3_EXECUTABLE python3)
if(PYTHON3_EXECUTABLE AND TARGET csilk_libs)
    add_custom_target(check-layer-deps
        COMMAND ${PYTHON3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_layer_deps.py
            ${CMAKE_CURRENT_BINARY_DIR}
        DEPENDS csilk_libs
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Checking module layer dependencies against declared link graph"
    )
endif()

# ── Mermaid diagram validation ────────────────────────────────────────────
if(PYTHON3_EXECUTABLE)
    add_custom_target(check-mermaid
        COMMAND ${PYTHON3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_mermaid.py
            ${CMAKE_CURRENT_SOURCE_DIR}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Validating Mermaid diagrams in documentation"
    )
    message(STATUS "Found python3: ${PYTHON3_EXECUTABLE}")
else()
    message(STATUS "python3 not found — skipping Mermaid validation target")
endif()

# ── Benchmark & profiling ─────────────────────────────────────────────────
add_custom_target(bench
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/run_benchmarks.sh --save
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running performance benchmarks with wrk"
)

add_custom_target(profile
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/profile.sh --duration 30
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Profiling example_server with perf + FlameGraph"
)
