#!/usr/bin/env bash
# check_module_manifest.sh — enforce cmake/modules.manifest as the single source
# of truth for csilk's optional domain modules.
#
# Verifies that every derived site (options, targets, sources, install, package
# config, package smoke test, umbrella header, pkg-config templates, README,
# CI) mentions exactly the modules declared in cmake/modules.manifest, that
# the CSILK_BUILD_FULL default of each option matches its manifest class, and
# that no stale/unregistered module leaks into any of those sites.
#
# Usage: scripts/check_module_manifest.sh [-h|--help]
# Exit:  0 = all consistent, 1 = drift detected (details printed to stderr).

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT"

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    cat <<'EOF'
Usage: check_module_manifest.sh [-h|--help]

Validates all derived module sites against cmake/modules.manifest.
When adding/removing a module, edit the manifest first, then run this script:
it lists every other file that must be updated.
EOF
    exit 0
fi

MANIFEST="cmake/modules.manifest"
if [[ ! -f "$MANIFEST" ]]; then
    echo "❌ module manifest not found: $MANIFEST" >&2
    exit 1
fi

FAILURES=0
fail() { echo "  ❌ $*" >&2; FAILURES=$((FAILURES + 1)); }

# ── Parse the manifest ────────────────────────────────────────────────────
declare -a OPTS=() TARGS=() SHORTS=() PCS=() GUARDS=() HEADERS=() SRCS=() FULLS=()
while IFS= read -r line; do
    # trim leading/trailing whitespace
    line="${line#"${line%%[![:space:]]*}"}"
    line="${line%"${line##*[![:space:]]}"}"
    [[ -z "$line" || "$line" == \#* ]] && continue
    [[ "$line" == *"|"* ]] || continue
    IFS='|' read -r -a f <<< "$line"
    if (( ${#f[@]} != 8 )); then
        fail "manifest record has ${#f[@]} fields (expected 8): $line"
        continue
    fi
    OPTS+=("${f[0]}"); TARGS+=("${f[1]}"); SHORTS+=("${f[2]}")
    PCS+=("${f[3]}"); GUARDS+=("${f[4]}"); HEADERS+=("${f[5]}")
    SRCS+=("${f[6]}"); FULLS+=("${f[7]}")
done < "$MANIFEST"

COUNT=${#OPTS[@]}
if (( COUNT == 0 )); then
    echo "❌ module manifest contains no records" >&2
    exit 1
fi
echo "🔍 Validating $COUNT optional modules from $MANIFEST ..."

# Field shape + uniqueness.
for ((i = 0; i < COUNT; i++)); do
    o=${OPTS[i]}; t=${TARGS[i]}; s=${SHORTS[i]}; p=${PCS[i]}
    g=${GUARDS[i]}; h=${HEADERS[i]}; sv=${SRCS[i]}; fl=${FULLS[i]}
    [[ "$o"  == CSILK_ENABLE_* ]] || fail "record $i: bad option '$o'"
    [[ "$t"  == csilk_*       ]] || fail "record $i: bad target '$t'"
    [[ "$p"  == csilk-*       ]] || fail "record $i: bad pkgconfig '$p'"
    [[ "$g"  == CSILK_HAS_*   ]] || fail "record $i: bad guard '$g'"
    [[ "$h"  == *.h           ]] || fail "record $i: bad umbrella header '$h'"
    [[ "$sv" == CSILK_*_SOURCES ]] || fail "record $i: bad sources var '$sv'"
    [[ "$fl" == "full" || "$fl" == "optin" ]] || fail "record $i: bad in_full '$fl' (expected full|optin)"
done
check_unique() {
    local label="$1"; shift
    local -A seen=()
    for v in "$@"; do
        if [[ -n "${seen[$v]:-}" ]]; then fail "duplicate $label: '$v'"; fi
        seen[$v]=1
    done
}
check_unique option      "${OPTS[@]}"
check_unique target      "${TARGS[@]}"
check_unique short       "${SHORTS[@]}"
check_unique pkgconfig   "${PCS[@]}"
check_unique guard       "${GUARDS[@]}"
check_unique sources_var "${SRCS[@]}"

# ── Helper: a file must contain a literal string ──────────────────────────
need() {
    local file="$1" needle="$2" what="$3"
    if [[ ! -f "$file" ]]; then
        fail "$what: file missing: $file"
    elif ! grep -Fq -- "$needle" "$file"; then
        fail "$what: '$needle' not found in $file"
    fi
}

# ── Per-module derived site checks ────────────────────────────────────────
for ((i = 0; i < COUNT; i++)); do
    o=${OPTS[i]}; t=${TARGS[i]}; s=${SHORTS[i]}; p=${PCS[i]}
    g=${GUARDS[i]}; h=${HEADERS[i]}; sv=${SRCS[i]}; fl=${FULLS[i]}

    # cmake/options.cmake: option exists and its default matches in_full.
    opt_line=$(grep -F "option($o " cmake/options.cmake || true)
    if [[ -z "$opt_line" ]]; then
        fail "$o: option() not declared in cmake/options.cmake"
    else
        if [[ "$fl" == "full" && "$opt_line" != *'${CSILK_BUILD_FULL}'* ]]; then
            fail "$o: manifest says 'full' but option default is not \${CSILK_BUILD_FULL}"
        fi
        if [[ "$fl" == "optin" && "$opt_line" != *' OFF)'* ]]; then
            fail "$o: manifest says 'optin' but option default is not OFF"
        fi
    fi

    need cmake/sources.cmake  "set($sv"                              "$o: sources list"
    need cmake/targets.cmake  "if($o)"                              "$o: target guard"
    need cmake/targets.cmake  "csilk_add_module($t $sv \"$p\")"     "$o: module registration"
    need cmake/targets.cmake  "list(APPEND CSILK_ENABLED_MODULES $t)" "$o: umbrella append"
    need cmake/install.cmake  "$t"                                  "$o: install target"
    need cmake/csilk-config.cmake.in "set($o \"@$o@\")"             "$o: package config var"
    need tests/cmake/test_package.cmake "$o"                        "$o: package smoke flag"
    need tests/cmake/test_package.cmake "$p"                        "$o: package smoke .pc"
    need CMakeLists.txt       "-D$o=\${$o}"                         "$o: package smoke forwarding"
    need include/csilk/csilk.h "#ifdef $g"                          "$o: umbrella guard"
    need include/csilk/csilk.h "#include \"$h\""                    "$o: umbrella header"
    need README.md            "-D$o"                                "$o: README option doc"
    need README.zh-CN.md      "-D$o"                                "$o: README.zh-CN option doc"

    if [[ ! -f "cmake/pkgconfig/$p.pc.in" ]]; then
        fail "$o: missing pkg-config template cmake/pkgconfig/$p.pc.in"
    fi
done

# ── Reverse drift: no unregistered module in derived sites ────────────────
is_known() {
    local needle="$1"; shift
    for v in "$@"; do [[ "$v" == "$needle" ]] && return 0; done
    return 1
}
NON_MODULE_OPTIONS=(CSILK_ENABLE_NATIVE_ARCH CSILK_ENABLE_SECCOMP_SANDBOX)
CORE_TARGETS=(csilk_base csilk_runtime csilk_http csilk_app)
CORE_PCS=(csilk csilk-base csilk-runtime csilk-http csilk-app)

while IFS= read -r sym; do
    if ! is_known "$sym" "${OPTS[@]}" "${NON_MODULE_OPTIONS[@]}"; then
        fail "cmake/options.cmake declares unregistered module option '$sym'"
    fi
done < <(grep -oE 'option\(CSILK_ENABLE_[A-Z0-9_]+' cmake/options.cmake | sed 's/^option(//' | sort -u)

while IFS= read -r sym; do
    if ! is_known "$sym" "${GUARDS[@]}"; then
        fail "include/csilk/csilk.h uses unregistered guard '$sym'"
    fi
done < <(grep -oE '#ifdef CSILK_HAS_[A-Z0-9_]+' include/csilk/csilk.h | sed 's/^#ifdef //' | sort -u)

while IFS= read -r sym; do
    if ! is_known "$sym" "${TARGS[@]}" "${CORE_TARGETS[@]}"; then
        fail "cmake/targets.cmake registers unregistered module target '$sym'"
    fi
done < <(grep -oE 'csilk_add_module\(csilk_[a-z0-9_]+' cmake/targets.cmake | sed 's/^csilk_add_module(//' | sort -u)

for pcfile in cmake/pkgconfig/*.pc.in; do
    base=$(basename "$pcfile" .pc.in)
    if ! is_known "$base" "${PCS[@]}" "${CORE_PCS[@]}"; then
        fail "cmake/pkgconfig/$base.pc.in has no manifest or Web Core entry"
    fi
done

# ── Meta: the validator itself must be wired into build/CI/docs ───────────
need cmake/tooling.cmake    "check_module_manifest.sh" "gate not registered as a CMake target"
need .github/workflows/ci.yml "check_module_manifest.sh" "gate not wired into CI lint job"
need AGENTS.md              "cmake/modules.manifest"    "manifest not referenced in AGENTS.md"
need cmake/tooling.cmake    "check_docs_paths.py"      "docs path gate not registered as a CMake target"
need .github/workflows/ci.yml "check_docs_paths.py"      "docs path gate not wired into CI lint job"
need AGENTS.md              "check_docs_paths.py"      "docs path gate not referenced in AGENTS.md"

if (( FAILURES > 0 )); then
    echo "" >&2
    echo "❌ Module manifest check FAILED with $FAILURES problem(s)." >&2
    echo "   Fix cmake/modules.manifest and the derived sites listed above," >&2
    echo "   then re-run: scripts/check_module_manifest.sh" >&2
    exit 1
fi

echo "  ✔ All $COUNT modules consistent across every derived site."
echo "✅ Module manifest check PASSED."
exit 0
