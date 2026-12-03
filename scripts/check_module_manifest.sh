#!/usr/bin/env bash
# check_module_manifest.sh — enforce cmake/modules.manifest as the single source
# of truth for csilk's Web Core layers and optional domain modules.
#
# Verifies that every derived site (options, targets, sources, install, package
# config, package smoke test, umbrella header, pkg-config templates, README,
# CI) mentions exactly the modules declared in cmake/modules.manifest, that
# the tier-based default of each option matches its manifest tier
# (core|supported|experimental), and that no stale/unregistered module leaks
# into any of those sites.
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
declare -a ALL_OPTS=() ALL_TARGS=() ALL_SHORTS=() ALL_PCS=() ALL_GUARDS=() ALL_HEADERS=() ALL_SRCS=() ALL_TIERS=()
declare -a ALL_EXT_RUNTIME=() ALL_API_BUDGET=() ALL_COUPLING_MAX=() ALL_TEST_RATIO_FLOOR=()
declare -a OPT_MOD_OPTS=() OPT_MOD_TARGS=() OPT_MOD_PCS=() OPT_MOD_GUARDS=()
declare -a CORE_TARGETS=() CORE_PCS=(csilk)
EXP_COUNT=0

while IFS= read -r line; do
    # trim leading/trailing whitespace
    line="${line#"${line%%[![:space:]]*}"}"
    line="${line%"${line##*[![:space:]]}"}"
    [[ -z "$line" || "$line" == \#* ]] && continue
    [[ "$line" == *"|"* ]] || continue
    IFS='|' read -r -a f <<< "$line"
    if (( ${#f[@]} != 12 )); then
        fail "manifest record has ${#f[@]} fields (expected 12): $line"
        continue
    fi
    ALL_OPTS+=("${f[0]}"); ALL_TARGS+=("${f[1]}"); ALL_SHORTS+=("${f[2]}")
    ALL_PCS+=("${f[3]}"); ALL_GUARDS+=("${f[4]}"); ALL_HEADERS+=("${f[5]}")
    ALL_SRCS+=("${f[6]}"); ALL_TIERS+=("${f[7]}")
    ALL_EXT_RUNTIME+=("${f[8]}"); ALL_API_BUDGET+=("${f[9]}")
    ALL_COUPLING_MAX+=("${f[10]}"); ALL_TEST_RATIO_FLOOR+=("${f[11]}")
    if [[ "${f[7]}" == "core" ]]; then
        CORE_TARGETS+=("${f[1]}")
        CORE_PCS+=("${f[3]}")
    else
        OPT_MOD_OPTS+=("${f[0]}")
        OPT_MOD_TARGS+=("${f[1]}")
        OPT_MOD_PCS+=("${f[3]}")
        OPT_MOD_GUARDS+=("${f[4]}")
        if [[ "${f[7]}" == "experimental" ]]; then
            EXP_COUNT=$((EXP_COUNT + 1))
        fi
    fi
done < "$MANIFEST"

COUNT=${#ALL_OPTS[@]}
OPT_COUNT=${#OPT_MOD_OPTS[@]}
CORE_COUNT=${#CORE_TARGETS[@]}
if (( COUNT == 0 )); then
    echo "❌ module manifest contains no records" >&2
    exit 1
fi
echo "🔍 Validating $COUNT modules ($CORE_COUNT core + $OPT_COUNT optional) from $MANIFEST ..."

# Field shape + uniqueness.
for ((i = 0; i < COUNT; i++)); do
    o=${ALL_OPTS[i]}; t=${ALL_TARGS[i]}; s=${ALL_SHORTS[i]}; p=${ALL_PCS[i]}
    g=${ALL_GUARDS[i]}; h=${ALL_HEADERS[i]}; sv=${ALL_SRCS[i]}; tier=${ALL_TIERS[i]}
    [[ "$tier" == "core" || "$tier" == "supported" || "$tier" == "experimental" ]] || \
        fail "record $i: bad tier '$tier' (expected core|supported|experimental)"
    if [[ "$tier" == "core" ]]; then
        [[ "$o" == "ALWAYS" || "$o" == CSILK_ENABLE_* ]] || fail "record $i: bad core option '$o'"
        [[ "$g" == "ALWAYS" || "$g" == CSILK_HAS_*   ]] || fail "record $i: bad core guard '$g'"
    else
        [[ "$o" == CSILK_ENABLE_* ]] || fail "record $i: bad option '$o'"
        [[ "$g" == CSILK_HAS_*   ]] || fail "record $i: bad guard '$g'"
    fi
    [[ "$t"  == csilk_*       ]] || fail "record $i: bad target '$t'"
    [[ "$p"  == csilk-*       ]] || fail "record $i: bad pkgconfig '$p'"
    [[ "$h"  == *.h           ]] || fail "record $i: bad umbrella header '$h'"
    [[ "$sv" == CSILK_*_SOURCES ]] || fail "record $i: bad sources var '$sv'"

    # Metadata thresholds: ext_runtime enum, integer budgets, float floor.
    er=${ALL_EXT_RUNTIME[i]}; ab=${ALL_API_BUDGET[i]}
    cm=${ALL_COUPLING_MAX[i]}; tr=${ALL_TEST_RATIO_FLOOR[i]}
    if [[ "$tier" == "core" ]]; then
        [[ "$er" == "n/a" ]] || fail "record $i: core ext_runtime must be n/a, got '$er'"
        [[ "$ab" == "0" && "$cm" == "0" && "$tr" == "0.00" ]] || \
            fail "record $i: core metadata budgets must be 0/0/0.00"
    else
        case "$er" in
            none|curl|db|ngtcp2|wamr|mixed) ;;
            *) fail "record $i: bad ext_runtime '$er'" ;;
        esac
        [[ "$ab" =~ ^[0-9]+$ ]] || fail "record $i: bad api_budget '$ab'"
        [[ "$cm" =~ ^[0-9]+$ ]] || fail "record $i: bad coupling_max '$cm'"
        [[ "$tr" =~ ^[0-9]+\.[0-9]{2}$ ]] || fail "record $i: bad test_ratio_floor '$tr'"
    fi
done

check_unique() {
    local label="$1"; shift
    local -A seen=()
    for v in "$@"; do
        [[ "$v" == "ALWAYS" || "$v" == "csilk/csilk.h" ]] && continue
        if [[ -n "${seen[$v]:-}" ]]; then fail "duplicate $label: '$v'"; fi
        seen[$v]=1
    done
}
check_unique option      "${ALL_OPTS[@]}"
check_unique target      "${ALL_TARGS[@]}"
check_unique short       "${ALL_SHORTS[@]}"
check_unique pkgconfig   "${ALL_PCS[@]}"
check_unique guard       "${ALL_GUARDS[@]}"
check_unique sources_var "${ALL_SRCS[@]}"

# ── Tier-budget convergence ratchet ────────────────────────────────────────
# Policy (documented in cmake/modules.manifest): for T2 (supported) modules,
# test_ratio_floor only moves UP and api_budget only moves DOWN; a newly
# registered T2 module must start at test_ratio_floor >= 0.50. The working
# tree is compared against the last-committed manifest, so any regression in
# a single commit is caught even without a separate baseline file.

RATCHET_NEW_FLOOR=50     # 0.50 with the decimal point stripped

scale_floor() { echo "${1/./}"; }  # validated shape X.YY -> integer 100X

if git rev-parse --is-inside-work-tree >/dev/null 2>&1 &&
   git cat-file -e HEAD:cmake/modules.manifest 2>/dev/null; then
    RATCHET_PREV="$(mktemp)"
    if ! git show HEAD:cmake/modules.manifest > "$RATCHET_PREV" 2>/dev/null; then
        RATCHET_PREV=""
    fi
    if [[ -n "$RATCHET_PREV" && -s "$RATCHET_PREV" ]]; then
        declare -A PREV_FLOOR=() PREV_BUDGET=()
        while IFS= read -r line; do
            line="${line#"${line%%[![:space:]]*}"}"
            line="${line%"${line##*[![:space:]]}"}"
            [[ -z "$line" || "$line" == \#* || ! "$line" == *"|"* ]] && continue
            IFS='|' read -r -a pf <<< "$line"
            (( ${#pf[@]} == 12 )) || continue
            PREV_FLOOR["${pf[1]}"]="${pf[11]}"
            PREV_BUDGET["${pf[1]}"]="${pf[9]}"
        done < "$RATCHET_PREV"
        rm -f "$RATCHET_PREV"

        for ((i = 0; i < COUNT; i++)); do
            t=${ALL_TARGS[i]}
            [[ "${ALL_TIERS[i]}" == "supported" ]] || continue
            floor=$((10#$(scale_floor "${ALL_TEST_RATIO_FLOOR[i]}")))
            if [[ -n "${PREV_FLOOR[$t]:-}" ]]; then
                prev_floor=$((10#$(scale_floor "${PREV_FLOOR[$t]}")))
                cur_budget=$((10#${ALL_API_BUDGET[i]}))
                prev_budget=$((10#${PREV_BUDGET[$t]}))
                (( floor < prev_floor )) && \
                    fail "$t: ratchet violation: test_ratio_floor ${ALL_TEST_RATIO_FLOOR[i]} regressed below last-committed ${PREV_FLOOR[$t]} (floors only move up)"
                (( cur_budget > prev_budget )) && \
                    fail "$t: ratchet violation: api_budget ${ALL_API_BUDGET[i]} expanded past last-committed ${PREV_BUDGET[$t]} (budgets only move down)"
            else
                (( floor < RATCHET_NEW_FLOOR )) && \
                    fail "$t: new T2 module must start at test_ratio_floor >= 0.50, got ${ALL_TEST_RATIO_FLOOR[i]}"
            fi
        done
    fi
else
    echo "  ℹ git history unavailable; tier-budget ratchet check skipped"
fi

# ── Helper: a file must contain a literal string ──────────────────────────
need() {
    local file="$1" needle="$2" what="$3"
    if [[ ! -f "$file" ]]; then
        fail "$what: file missing: $file"
    elif ! grep -Fq -- "$needle" "$file"; then
        fail "$what: '$needle' not found in $file"
    fi
}

# Verify tier aggregate toggles exist in cmake/options.cmake.
need cmake/options.cmake "option(CSILK_BUILD_STABLE "       "CSILK_BUILD_STABLE toggle"
if (( EXP_COUNT > 0 )); then
    need cmake/options.cmake "option(CSILK_BUILD_EXPERIMENTAL " "CSILK_BUILD_EXPERIMENTAL toggle"
fi

# ── Per-module derived site checks ────────────────────────────────────────
for ((i = 0; i < COUNT; i++)); do
    o=${ALL_OPTS[i]}; t=${ALL_TARGS[i]}; s=${ALL_SHORTS[i]}; p=${ALL_PCS[i]}
    g=${ALL_GUARDS[i]}; h=${ALL_HEADERS[i]}; sv=${ALL_SRCS[i]}; tier=${ALL_TIERS[i]}

    if [[ "$tier" == "core" ]]; then
        if [[ "$o" == "ALWAYS" ]]; then
            if grep -Fq "option($t " cmake/options.cmake 2>/dev/null; then
                fail "$t: core ALWAYS module should not declare an option()"
            fi
        else
            opt_line=$(grep -F "option($o " cmake/options.cmake || true)
            if [[ -z "$opt_line" ]]; then
                fail "$o: option() not declared in cmake/options.cmake"
            elif [[ "$opt_line" != *' ON)'* ]]; then
                fail "$o: manifest tier is 'core' so option default must be ON"
            fi
        fi

        need cmake/targets.cmake "csilk_add_module($t $sv \"$p\")" "$t: core module registration"
        need cmake/install.cmake "$t"                             "$t: install target"
        if ! grep -Fq "set($sv" cmake/sources.cmake && ! grep -Fq "set($sv" cmake/targets.cmake; then
            fail "$t: sources list '$sv' not found in cmake/sources.cmake or cmake/targets.cmake"
        fi
        if [[ ! -f "cmake/pkgconfig/$p.pc.in" ]]; then
            fail "$t: missing pkg-config template cmake/pkgconfig/$p.pc.in"
        fi
        continue
    fi

    # Optional modules (supported / experimental)
    opt_line=$(grep -F "option($o " cmake/options.cmake || true)
    if [[ -z "$opt_line" ]]; then
        fail "$o: option() not declared in cmake/options.cmake"
    else
        if [[ "$tier" == "supported" && "$opt_line" != *'${CSILK_BUILD_STABLE}'* ]]; then
            fail "$o: manifest tier is 'supported' but option default is not \${CSILK_BUILD_STABLE}"
        fi
        if [[ "$tier" == "experimental" && "$opt_line" != *'${CSILK_BUILD_EXPERIMENTAL}'* ]]; then
            fail "$o: manifest tier is 'experimental' but option default is not \${CSILK_BUILD_EXPERIMENTAL}"
        fi
    fi

    need cmake/sources.cmake  "set($sv"                               "$o: sources list"
    need cmake/targets.cmake  "if($o)"                                "$o: target guard"
    need cmake/targets.cmake  "csilk_add_module($t $sv \"$p\")"      "$o: module registration"
    need cmake/targets.cmake  "list(APPEND CSILK_ENABLED_MODULES $t)" "$o: umbrella append"
    need cmake/install.cmake  "$t"                                   "$o: install target"
    need cmake/csilk-config.cmake.in "set($o \"@$o@\")"              "$o: package config var"
    need tests/cmake/test_package.cmake "$o"                         "$o: package smoke flag"
    need tests/cmake/test_package.cmake "$p"                         "$o: package smoke .pc"
    need CMakeLists.txt       "-D$o=\${$o}"                          "$o: package smoke forwarding"
    need include/csilk/csilk.h "#ifdef $g"                           "$o: umbrella guard"
    need include/csilk/csilk.h "#include \"$h\""                     "$o: umbrella header"
    need README.md            "-D$o"                                 "$o: README option doc"
    need README.zh-CN.md      "-D$o"                                 "$o: README.zh-CN option doc"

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
NON_MODULE_OPTIONS=(CSILK_ENABLE_NATIVE_ARCH)

while IFS= read -r sym; do
    if ! is_known "$sym" "${OPT_MOD_OPTS[@]}" "${NON_MODULE_OPTIONS[@]}"; then
        fail "cmake/options.cmake declares unregistered module option '$sym'"
    fi
done < <(grep -oE 'option\(CSILK_ENABLE_[A-Z0-9_]+' cmake/options.cmake | sed 's/^option(//' | sort -u)

while IFS= read -r sym; do
    if ! is_known "$sym" "${OPT_MOD_GUARDS[@]}"; then
        fail "include/csilk/csilk.h uses unregistered guard '$sym'"
    fi
done < <(grep -oE '#ifdef CSILK_HAS_[A-Z0-9_]+' include/csilk/csilk.h | sed 's/^#ifdef //' | sort -u)

while IFS= read -r sym; do
    if ! is_known "$sym" "${ALL_TARGS[@]}"; then
        fail "cmake/targets.cmake registers unregistered module target '$sym'"
    fi
done < <(grep -oE 'csilk_add_module\(csilk_[a-z0-9_]+' cmake/targets.cmake | sed 's/^csilk_add_module(//' | sort -u)

for pcfile in cmake/pkgconfig/*.pc.in; do
    base=$(basename "$pcfile" .pc.in)
    if ! is_known "$base" "${ALL_PCS[@]}" "${CORE_PCS[@]}"; then
        fail "cmake/pkgconfig/$base.pc.in has no manifest or Web Core entry"
    fi
done

# ── CI variant + gate wiring ──────────────────────────────────────────────
need .github/workflows/ci.yml "CSILK_BUILD_STABLE=OFF"       "CI core-minimal variant"
need .github/workflows/ci.yml "CSILK_BUILD_STABLE=ON"        "CI stable variant"
if (( EXP_COUNT > 0 )); then
    need .github/workflows/ci.yml "CSILK_BUILD_EXPERIMENTAL=ON"  "CI experimental variant"
fi

# ── Meta: the validator itself must be wired into build/CI/docs ───────────
need cmake/tooling.cmake    "check_module_manifest.sh" "gate not registered as a CMake target"
need .github/workflows/ci.yml "check_module_manifest.sh" "gate not wired into CI lint job"
need AGENTS.md              "cmake/modules.manifest"    "manifest not referenced in AGENTS.md"
need cmake/tooling.cmake    "check_docs_paths.py"      "docs path gate not registered as a CMake target"
need .github/workflows/ci.yml "check_docs_paths.py"      "docs path gate not wired into CI lint job"
need AGENTS.md              "check_docs_paths.py"      "docs path gate not referenced in AGENTS.md"
need cmake/tooling.cmake    "check_tier_gates.sh"      "tier gate not registered as a CMake target"
need .github/workflows/ci.yml "check_tier_gates.sh"      "tier gate not wired into CI lint job"
need .github/workflows/coverage.yml "check_tier_gates.sh" "tier coverage gate not wired into coverage job"
need AGENTS.md              "check_tier_gates.sh"      "tier gate not referenced in AGENTS.md"

if (( FAILURES > 0 )); then
    echo "" >&2
    echo "❌ Module manifest check FAILED with $FAILURES problem(s)." >&2
    echo "   Fix cmake/modules.manifest and the derived sites listed above," >&2
    echo "   then re-run: scripts/check_module_manifest.sh" >&2
    exit 1
fi

echo "  ✔ All $COUNT modules ($CORE_COUNT core + $OPT_COUNT optional) consistent across every derived site."
echo "✅ Module manifest check PASSED."
exit 0
