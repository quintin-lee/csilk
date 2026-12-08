#!/usr/bin/env bash
#
# verify_variants.sh — Three-variant build/test/equivalence gate for csilk.
#
# Any change touching src/, include/, or cmake/ must pass on ALL of:
#   1. build_full  (libuv, T2 stable modules)
#   2. build_core  (libuv, Core-Only)
#   3. build_uring (io_uring backend)
# plus the behavioral equivalence check (check_uring_equivalence.sh)
# between the libuv and io_uring builds.
#
# All ctest runs go through scripts/run_tests.sh so they execute inside a
# memory-capped cgroup slice (isolation + RAM limit, OOM verdict).
#
# Usage:
#   scripts/verify_variants.sh [options]
#
#   --mem SIZE        per-variant ctest RAM cap (default: 8G, run_tests.sh default)
#   --cpu PCT         per-variant CPU quota (default: none)
#   --variants L      comma list, default "build_full,build_core,build_uring"
#   --unit-only       add -E test_integration (fast; skip the integration family)
#   --skip-build      reuse already-built artifacts (build dirs must exist)
#   --jobs N          ctest parallelism (default: min(nproc,16))
#   --timeout N       ctest per-test timeout seconds (default: 60; stress tests
#                     can exceed the 30s default under parallel load)
#   --jobs-build N    -j for cmake builds (default: nproc)
#
# Exit: 0 all gates green; non-zero at the first failed gate (output kept
# under /tmp/csilk-verify-variants.<pid>/).

set -euo pipefail

MEM="8G"
CPU=""
VARIANTS="build_full,build_core,build_uring"
UNIT_ONLY=0
SKIP_BUILD=0
JOBS=""
TIMEOUT=60
JOBS_BUILD="$(nproc)"

while [ $# -gt 0 ]; do
  case "$1" in
    --mem)        MEM="${2:?}"; shift 2 ;;
    --cpu)        CPU="${2:?}"; shift 2 ;;
    --variants)   VARIANTS="${2:?}"; shift 2 ;;
    --unit-only)  UNIT_ONLY=1; shift ;;
    --skip-build) SKIP_BUILD=1; shift ;;
    --jobs)       JOBS="${2:?}"; shift 2 ;;
    --timeout)    TIMEOUT="${2:?}"; shift 2 ;;
    --jobs-build) JOBS_BUILD="${2:?}"; shift 2 ;;
    -*)           echo "verify_variants.sh: unknown option: $1" >&2; exit 2 ;;
  esac
done

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
WORK="/tmp/csilk-verify-variants.$$"
mkdir -p "$WORK"
echo "verify_variants: logs under $WORK (variants: $VARIANTS)"

DEFAULT_JOBS="$(nproc)"
[ "$DEFAULT_JOBS" -gt 16 ] && DEFAULT_JOBS=16
[ -n "$JOBS" ] || JOBS="$DEFAULT_JOBS"

run_ctest() { # build_dir
  local bd="$1"
  local args=()
  [ "$UNIT_ONLY" -eq 1 ] && args+=(-E test_integration)
  local cpus=()
  [ -n "$CPU" ] && cpus+=(--cpu "$CPU")
  ./scripts/run_tests.sh --build "$bd" --mem "$MEM" "${cpus[@]}" \
    -- -j "$JOBS" --timeout "$TIMEOUT" --output-on-failure "${args[@]}" \
    > "$WORK/ctest.$bd.log" 2>&1
}

FAILED=0
IFS=',' read -r -a VLIST <<< "$VARIANTS"
for bd in "${VLIST[@]}"; do
  bd="${bd// /}"
  [ -n "$bd" ] || continue
  echo "=== variant $bd: build ==="
  if [ "$SKIP_BUILD" -eq 0 ]; then
    cmake --build "$bd" -j"$JOBS_BUILD" > "$WORK/build.$bd.log" 2>&1 \
      || { echo "BUILD FAILED ($bd): tail of $WORK/build.$bd.log" >&2; tail -30 "$WORK/build.$bd.log" >&2; FAILED=1; break; }
  else
    [ -f "$bd/CTestTestfile.cmake" ] || { echo "skip-build: $bd not configured" >&2; FAILED=1; break; }
  fi
  echo "=== variant $bd: ctest (isolated, cap $MEM) ==="
  run_ctest "$bd" \
    || { echo "CTEST FAILED ($bd): tail of $WORK/ctest.$bd.log" >&2; tail -15 "$WORK/ctest.$bd.log" >&2; FAILED=1; break; }
  grep -E "tests passed|FAILED" "$WORK/ctest.$bd.log" | tail -2
done

if [ "$FAILED" -eq 0 ]; then
  # Equivalence gate: needs the libuv + uring variants both present.
  have_uv=0; have_ur=0
  for bd in "${VLIST[@]}"; do
    case "$bd" in
      build_full|build_core) have_uv=1 ;;
      build_uring)          have_ur=1 ;;
    esac
  done
  if [ "$have_uv" -eq 1 ] && [ "$have_ur" -eq 1 ]; then
    uv_bin="build_full"
    [ -x "build_full/test_io_equivalence" ] || uv_bin="build_core"
    echo "=== equivalence: $uv_bin vs build_uring ==="
    bash scripts/check_uring_equivalence.sh \
      --uv-bin "$uv_bin/test_io_equivalence" \
      --uring-bin "build_uring/test_io_equivalence" \
      > "$WORK/equivalence.log" 2>&1 \
      || { echo "EQUIVALENCE FAILED: tail of $WORK/equivalence.log" >&2; tail -15 "$WORK/equivalence.log" >&2; FAILED=1; }
  fi
fi

if [ "$FAILED" -eq 0 ]; then
  echo "verify_variants: ✅ all gates green ($VARIANTS, cap $MEM)"
else
  echo "verify_variants: ❌ gate failed — logs in $WORK" >&2
  exit 1
fi
