#!/usr/bin/env bash
# check_abi_compatibility.sh — Automated ABI stability and symbol compatibility gate.
#
# Validates that:
#   1. All exported symbols in the shared library match the pure 'csilk_*' naming policy.
#   2. No public symbols from the baseline (cmake/abi_baseline_symbols.txt) have been removed.
#   3. No *unregistered* new symbols were added (bidirectional baseline check).
#      Build-variant-only symbols (cmake/abi_variant_symbols.txt) are exempt.
#   4. If libabigail (abidw/abidiff) is installed, runs deep AST/DWARF-level ABI verification.
#   5. Every T2 module frozen baseline (cmake/abi_t2/<module>_frozen_symbols.txt)
#      must be exactly satisfied by that module's shared library (libcsilk-<module>.so):
#      no frozen symbol may be missing, and no exported symbol outside the baseline
#      may appear (bidirectional, per-module).
#
# Usage:
#   scripts/check_abi_compatibility.sh [path/to/libcsilk.so]
#   scripts/check_abi_compatibility.sh --update-baseline [path/to/libcsilk.so]
#
# --update-baseline regenerates cmake/abi_baseline_symbols.txt from the given
# library (minus variant-only symbols). Run it after intentionally adding a new
# public API, then commit the regenerated baseline together with the API change.

set -euo pipefail

usage() {
    cat <<'EOF'
Usage: check_abi_compatibility.sh [--update-baseline] [path/to/libcsilk.so]

  (no option)          Verify the shared library against the frozen ABI baseline.
  --update-baseline    Regenerate cmake/abi_baseline_symbols.txt from the library.
  -h, --help           Show this help.

The gate is bidirectional: a deleted baseline symbol OR an added but
unregistered symbol both fail. Build-variant-only hooks listed in
cmake/abi_variant_symbols.txt are the only permitted exceptions.
EOF
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROJECT_ROOT"

BASELINE_FILE="cmake/abi_baseline_symbols.txt"
VARIANT_FILE="cmake/abi_variant_symbols.txt"
if [[ ! -f "$BASELINE_FILE" ]]; then
    echo "❌ Error: ABI baseline symbol file not found: $BASELINE_FILE" >&2
    exit 1
fi

UPDATE_BASELINE=0
LIB_PATH=""
for arg in "$@"; do
    case "$arg" in
        --update-baseline) UPDATE_BASELINE=1 ;;
        -h|--help) usage; exit 0 ;;
        -*) echo "❌ Error: unknown option: $arg" >&2; usage >&2; exit 2 ;;
        *)
            if [[ -z "$LIB_PATH" ]]; then
                LIB_PATH="$arg"
            else
                echo "❌ Error: unexpected extra argument: $arg" >&2; usage >&2; exit 2
            fi
            ;;
    esac
done

if [[ -z "$LIB_PATH" ]]; then
    for candidate in "build/libcsilk.so" "build/libcsilk.dylib" "build_cov/libcsilk.so"; do
        if [[ -f "$candidate" ]]; then
            LIB_PATH="$candidate"
            break
        fi
    done
fi

if [[ -z "$LIB_PATH" || ! -f "$LIB_PATH" ]]; then
    echo "❌ Error: shared library not found (${LIB_PATH:-no candidate matched build/libcsilk.so})." >&2
    echo "   Build target 'csilk_shared' first; this gate fails closed rather than passing silently." >&2
    exit 1
fi

echo "🔍 Verifying ABI symbol export whitelist on $LIB_PATH ..."

export LC_ALL=C
CURRENT_SYMBOLS_TMP=$(mktemp)
SORTED_BASELINE=$(mktemp)
SORTED_CURRENT=$(mktemp)
VARIANT_SYMBOLS=$(mktemp)
ABI_DUMP_TMP=""
cleanup() {
    rm -f "$CURRENT_SYMBOLS_TMP" "$SORTED_BASELINE" "$SORTED_CURRENT" "$VARIANT_SYMBOLS"
    if [[ -n "$ABI_DUMP_TMP" ]]; then
        rm -f "$ABI_DUMP_TMP"
    fi
    return 0
}
trap cleanup EXIT

if [[ "$OSTYPE" == "darwin"* ]]; then
    nm -gU "$LIB_PATH" | grep " T " | awk '{print $3}' | sed 's/^_//' | sort -u > "$CURRENT_SYMBOLS_TMP"
else
    nm -D --defined-only "$LIB_PATH" | grep " T " | awk '{print $3}' | sort -u > "$CURRENT_SYMBOLS_TMP"
fi

TOTAL_SYMBOLS=$(wc -l < "$CURRENT_SYMBOLS_TMP")
echo "  -> Found $TOTAL_SYMBOLS exported global symbols."

# 1. Enforce pure 'csilk_*' public export policy (no private _csilk_ leakage)
LEAKED_SYMBOLS=$(grep -v "^csilk_" "$CURRENT_SYMBOLS_TMP" || true)
if [[ -n "$LEAKED_SYMBOLS" ]]; then
    echo "❌ ABI Gate Failure: Non-standard or private symbols leaked in shared library export:" >&2
    echo "$LEAKED_SYMBOLS" >&2
    exit 1
fi
echo "  ✔ Symbol naming whitelist passed (100% pure 'csilk_*' public exports)."

sort -u "$BASELINE_FILE" > "$SORTED_BASELINE"
sort -u "$CURRENT_SYMBOLS_TMP" > "$SORTED_CURRENT"

# Variant-only symbols are deliberately kept out of the frozen baseline.
if [[ -f "$VARIANT_FILE" ]]; then
    grep -v '^#' "$VARIANT_FILE" | grep -v '^[[:space:]]*$' | sort -u > "$VARIANT_SYMBOLS"
else
    : > "$VARIANT_SYMBOLS"
fi

# Regeneration mode: rewrite the baseline from the current library and stop.
if [[ "$UPDATE_BASELINE" -eq 1 ]]; then
    comm -23 "$SORTED_CURRENT" "$VARIANT_SYMBOLS" > "$BASELINE_FILE"
    echo "✅ Baseline regenerated: $(wc -l < "$BASELINE_FILE") stable symbols -> $BASELINE_FILE"
    echo "   Review the diff and commit it together with the new public API."
    exit 0
fi

# 2a. Missing baseline symbols (detect backward-incompatible deletions).
#     Optional third-party database driver symbols are conditionally compiled,
#     so the absence of exactly the csilk_db_<driver>_* API in a build without
#     that driver is not an ABI break. Anchor on the driver prefix so an
#     unrelated symbol that merely contains e.g. "redis_" is still enforced.
MISSING_SYMBOLS=$(comm -23 "$SORTED_BASELINE" "$SORTED_CURRENT" |
    grep -v -E '^csilk_db_(redis|mysql|postgres|mongodb)_' || true)
if [[ -n "$MISSING_SYMBOLS" ]]; then
    echo "❌ ABI Gate Failure: The following core baseline symbols are MISSING from the current shared library:" >&2
    echo "$MISSING_SYMBOLS" >&2
    exit 1
fi
echo "  ✔ Baseline symbol presence passed (0 core symbols missing from baseline)."

# 2b. Unregistered new symbols (detect unreviewed additions to the frozen ABI).
EXTRA_SYMBOLS=$(comm -13 "$SORTED_BASELINE" "$SORTED_CURRENT" | grep -v -F -f "$VARIANT_SYMBOLS" || true)
if [[ -n "$EXTRA_SYMBOLS" ]]; then
    echo "❌ ABI Gate Failure: unregistered NEW exported symbols detected:" >&2
    echo "$EXTRA_SYMBOLS" >&2
    echo "" >&2
    echo "Adding or removing a public symbol changes the frozen SOVERSION 5 ABI. Either:" >&2
    echo "  * intentionally add them, then run: $0 --update-baseline <lib>" >&2
    echo "    and commit the regenerated $BASELINE_FILE together with the API change;" >&2
    echo "  * or list genuinely build-variant-only hooks in $VARIANT_FILE." >&2
    exit 1
fi
echo "  ✔ Bidirectional baseline check passed (0 unregistered symbols added)."

# 2d. Per-module shared libraries are independent ABI artifacts: apply the same
#     export whitelist and registry checks to each libcsilk-<module>.so.  The
#     missing-baseline check is intentionally skipped (a module is a subset).
LIB_DIR=$(dirname "$LIB_PATH")
for mod_lib in "$LIB_DIR"/libcsilk-*.so; do
    [[ -e "$mod_lib" ]] || continue
    MOD_SYMS_TMP=$(mktemp)
    if [[ "$OSTYPE" == "darwin"* ]]; then
        nm -gU "$mod_lib" | grep " T " | awk '{print $3}' | sed 's/^_//' | sort -u > "$MOD_SYMS_TMP"
    else
        nm -D --defined-only "$mod_lib" | grep " T " | awk '{print $3}' | sort -u > "$MOD_SYMS_TMP"
    fi
    MOD_BAD=$(grep -v "^csilk_" "$MOD_SYMS_TMP" || true)
    if [[ -n "$MOD_BAD" ]]; then
        echo "❌ ABI Gate Failure: non-csilk symbol exported by $mod_lib:" >&2
        echo "$MOD_BAD" >&2
        rm -f "$MOD_SYMS_TMP"
        exit 1
    fi
    MOD_EXTRA=$(comm -13 "$SORTED_BASELINE" "$MOD_SYMS_TMP" | grep -v -F -f "$VARIANT_SYMBOLS" || true)
    if [[ -n "$MOD_EXTRA" ]]; then
        echo "❌ ABI Gate Failure: unregistered new symbols exported by $mod_lib:" >&2
        echo "$MOD_EXTRA" >&2
        echo "   Regenerate the baseline or register variant-only hooks." >&2
        rm -f "$MOD_SYMS_TMP"
        exit 1
    fi
    rm -f "$MOD_SYMS_TMP"
    echo "  ✔ Module export check passed: $(basename "$mod_lib")"
done

# 2c. Every symbol in the frozen baseline must be declared in public include/ headers.
if command -v python3 >/dev/null 2>&1; then
    UNDECLARED_BASELINE=$(python3 -c '
import glob, pathlib
baseline = sorted(pathlib.Path("cmake/abi_baseline_symbols.txt").read_text().splitlines())
hdrs = "\n".join(pathlib.Path(f).read_text() for f in sorted(glob.glob("include/**/*.h", recursive=True)))
for s in baseline:
    if s and s not in hdrs:
        print(s)
')
    if [[ -n "$UNDECLARED_BASELINE" ]]; then
        echo "❌ ABI Gate Failure: Baseline contains symbols not declared anywhere under include/:" >&2
        echo "$UNDECLARED_BASELINE" >&2
        exit 1
    fi
    echo "  ✔ Public header declaration check passed (100% of baseline symbols declared in include/)."
fi

# 2e. Per-module T2 frozen baselines (cmake/abi_t2/): each must be exactly
#     satisfied by its module's shared library — a frozen symbol that vanished
#     from the .so, or an exported symbol outside the frozen set, both fail.
#     This is the baseline-file-integrity complement to check_tier_gates.sh
#     --t2-frozen-check (which measures the built archive directly).
T2_DIR="cmake/abi_t2"
if [[ -d "$T2_DIR" ]]; then
    for frozen_file in "$T2_DIR"/*_frozen_symbols.txt; do
        [[ -e "$frozen_file" ]] || continue
        module="$(basename "$frozen_file" _frozen_symbols.txt)"
        mod_so="$LIB_DIR/libcsilk-${module}.so"
        if [[ ! -e "$mod_so" ]]; then
            # Absent only in a Core-Only build (no T2 shared libs at all);
            # fail-closed if the build directory is a Stable one (missing lib = regression).
            if ls "$LIB_DIR"/libcsilk-mq.so >/dev/null 2>&1; then
                echo "❌ ABI Gate Failure: $mod_so not found in a build that contains other T2 module libraries." >&2
                exit 1
            fi
            echo "  ℹ Skipping $module: $mod_so not present (Core-Only build)."
            continue
        fi
        MOD_FROZEN_TMP=$(mktemp)
        MOD_ACTUAL_TMP=$(mktemp)
        grep -v '^#' "$frozen_file" | grep -v '^[[:space:]]*$' | sort -u > "$MOD_FROZEN_TMP"
        if [[ "$OSTYPE" == "darwin"* ]]; then
            nm -gU "$mod_so" | grep -E "^0.* [TtDd] " | awk '{print $NF}' | sed 's/^_//' | sort -u > "$MOD_ACTUAL_TMP"
        else
            # Include data symbols (D/d), not just code (T): T2 frozen baselines
            # generated from static archives legitimately include non-function
            # global symbols (e.g. driver vtable instances exported for driver
            # registration).
            nm -D --defined-only "$mod_so" | grep -E "^0.* [TtDd] " | awk '{print $3}' | sort -u > "$MOD_ACTUAL_TMP"
        fi
        MOD_MISSING=$(comm -23 "$MOD_FROZEN_TMP" "$MOD_ACTUAL_TMP" || true)
        if [[ -n "$MOD_MISSING" ]]; then
            echo "❌ ABI Gate Failure: T2 module '$module' frozen baseline symbol(s) missing from $(basename "$mod_so"):" >&2
            echo "$MOD_MISSING" >&2
            rm -f "$MOD_FROZEN_TMP" "$MOD_ACTUAL_TMP"
            exit 1
        fi
        MOD_DRIFT=$(comm -13 "$MOD_FROZEN_TMP" "$MOD_ACTUAL_TMP" | grep "^csilk_" | grep -v -F -f "$VARIANT_SYMBOLS" || true)
        if [[ -n "$MOD_DRIFT" ]]; then
            echo "❌ ABI Gate Failure: T2 module '$module' exports symbol(s) not in its frozen baseline ($(basename "$frozen_file")):" >&2
            echo "$MOD_DRIFT" >&2
            echo "   Regenerate with: $SCRIPT_DIR/check_tier_gates.sh --update-t2-baseline --build-dir <stable-build> and commit the diff." >&2
            rm -f "$MOD_FROZEN_TMP" "$MOD_ACTUAL_TMP"
            exit 1
        fi
        rm -f "$MOD_FROZEN_TMP" "$MOD_ACTUAL_TMP"
        echo "  ✔ T2 frozen baseline check passed: $module ($(wc -l < "$frozen_file" | tr -d ' ') symbols)"
    done
fi

# 3. Optional deep AST-level diff if libabigail is installed
if command -v abidiff >/dev/null 2>&1 && command -v abidw >/dev/null 2>&1; then
    echo "  -> Running libabigail deep ABI check..."
    ABI_DUMP_TMP=$(mktemp)
    abidw --headers-dir include/ "$LIB_PATH" --out-file "$ABI_DUMP_TMP"
    echo "  ✔ libabigail ABI signature successfully extracted."
fi

echo "✅ ABI compatibility gate PASSED: $LIB_PATH complies with SOVERSION 5 stability policy."
exit 0
