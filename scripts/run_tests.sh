#!/usr/bin/env bash
#
# run_tests.sh — Run the csilk ctest suite inside a memory-isolated cgroup v2
# slice so a misbehaving test cannot exhaust host RAM and freeze the system.
#
# Mechanism: a per-user cgroup slice (default `csilk-test.slice`) is created
# under the user manager's delegated cgroup tree, capped via `memory.max` and
# `memory.swap.max` (optionally `cpu.max` / `pids.max`). The ctest process is
# attached to the slice *before* exec, so every test binary ctest spawns is
# charged against the cap. After the run the script reports peak memory usage
# and OOM events from the slice, then restores the limits.
#
# Requires: Linux + cgroup v2 with user delegation (a `user@UID.service`
# cgroup with the `memory` controller enabled). Without it, the script falls
# back to an unisolated ctest run and says so loudly.
#
# Usage:
#   scripts/run_tests.sh [options] [--] [ctest args ...]
#
#   --build DIR     ctest build dir (default: auto-detect build_full/build_core/build)
#   --mem SIZE      total cap for the whole suite, default 8G        ($CSILK_TEST_MEM)
#   --swap SIZE     swap cap, default 0 (RAM-only accounting)        ($CSILK_TEST_SWAP)
#   --cpu PCT       CPU quota percentage, e.g. 150 (default: none)   ($CSILK_TEST_CPU_PCT)
#   --tasks N       process-count cap, default 4096 (test_rcu_lifecycle_stress
#                   alone spawns 512 threads; 512 is too tight)      ($CSILK_TEST_TASKS)
#   --slice NAME    cgroup slice name, default csilk-test.slice     ($CSILK_TEST_SLICE)
#   --keep          leave limits in place after the run
#   --no-isolate    run ctest directly without cgroup isolation
#   --              stop option parsing; everything after goes to ctest
#
# Examples:
#   scripts/run_tests.sh
#   scripts/run_tests.sh --mem 4G -- -R test_router --timeout 30 --output-on-failure
#   scripts/run_tests.sh --build build_full --cpu 150 -E test_integration --output-on-failure
#
# Exit codes: 0 tests passed; ctest's exit code on test failure;
# 137 if a process was OOM-killed at the cap; 2 usage/setup error.

set -euo pipefail

MEM="${CSILK_TEST_MEM:-8G}"
SWAP="${CSILK_TEST_SWAP:-0}"
CPU="${CSILK_TEST_CPU_PCT:-}"
TASKS="${CSILK_TEST_TASKS:-4096}"
SLICE="${CSILK_TEST_SLICE:-csilk-test.slice}"
BUILD="${CSILK_TEST_BUILD:-}"
KEEP=0
ISO=1

die() { echo "run_tests.sh: $*" >&2; exit 2; }

# ------------------------------------------------------------- argument parse
while [ $# -gt 0 ]; do
  case "$1" in
    --build)      BUILD="${2:?}"; shift 2 ;;
    --mem)        MEM="${2:?}"; shift 2 ;;
    --swap)       SWAP="${2:?}"; shift 2 ;;
    --cpu)        CPU="${2:?}"; shift 2 ;;
    --tasks)      TASKS="${2:?}"; shift 2 ;;
    --slice)      SLICE="${2:?}"; shift 2 ;;
    --keep)       KEEP=1; shift ;;
    --no-isolate) ISO=0; shift ;;
    --)           shift; break ;;
    -*)           die "unknown option: $1" ;;
    *)            break ;;
  esac
done
CTEST_ARGS=("$@")

[[ "$MEM" =~ ^([0-9]+)([KMGT])?B?$ ]] && [ "${BASH_REMATCH[1]}" != "0" ] \
  || die "--mem must be a nonzero size like 4G or 2048M"
[[ "$CPU" =~ ^[0-9]+([.][0-9]+)?$ ]] || [ -z "$CPU" ] || die "--cpu must be a percentage like 150"

# ------------------------------------------------------------------- build dir
if [ -z "$BUILD" ]; then
  for d in build_full build_core build; do
    [ -e "$d/CTestTestfile.cmake" ] && BUILD="$d" && break
  done
fi
[ -n "$BUILD" ] || die "no build dir found (pass --build DIR); looked for CTestTestfile under build_full/build_core/build"
[ -e "$BUILD/CTestTestfile.cmake" ] || die "build dir '$BUILD' has no CTestTestfile.cmake"

# ------------------------------------------------------------------ cgroup v2
SLICE_DIR="/sys/fs/cgroup/user.slice/user-$(id -u).slice/user@$(id -u).service/$SLICE"

setup_isolation() {
  OOM_BASELINE=0
  if [ "$ISO" -eq 0 ]; then
    echo "run_tests.sh: --no-isolate: running ctest without cgroup isolation"
    return 1
  fi
  [ -d "$(dirname "$SLICE_DIR")" ] || {
    echo "run_tests.sh: no user cgroup delegation (user@$(id -u).service missing);"
    echo "run_tests.sh: running ctest WITHOUT isolation"
    return 1
  }
  # Recreate the slice for fresh counters when it is empty (and we will tear
  # it down afterwards); otherwise remember the current oom_kill count so the
  # verdict uses a delta against this baseline.
  if [ "$KEEP" -eq 0 ] && rmdir "$SLICE_DIR" 2>/dev/null; then
    :
  else
    OOM_BASELINE="$(awk '/^oom_kill/ {print $2}' "$SLICE_DIR/memory.events" 2>/dev/null || echo 0)"
    [ -n "$OOM_BASELINE" ] || OOM_BASELINE=0
  fi
  if ! mkdir -p "$SLICE_DIR"; then
    echo "run_tests.sh: cannot create slice '$SLICE'; running ctest WITHOUT isolation"
    return 1
  fi
  [ -w "$SLICE_DIR/memory.max" ] || {
    echo "run_tests.sh: 'memory' controller not delegated to user cgroups;"
    echo "run_tests.sh: running ctest WITHOUT isolation"
    return 1
  }

  echo "$MEM" > "$SLICE_DIR/memory.max"
  if [ -w "$SLICE_DIR/memory.swap.max" ]; then echo "$SWAP" > "$SLICE_DIR/memory.swap.max"; fi
  if [ -n "$CPU" ]; then
    if [ -w "$SLICE_DIR/cpu.max" ]; then echo "$(( ${CPU%.*} * 100000 )) 100000" > "$SLICE_DIR/cpu.max"; fi
  fi
  if [ -w "$SLICE_DIR/pids.max" ]; then echo "$TASKS" > "$SLICE_DIR/pids.max"; fi

  local msg="run_tests.sh: slice '$SLICE': memory.max=$MEM swap.max=$SWAP pids.max=$TASKS"
  [ -n "$CPU" ] && msg+=" cpu.max=${CPU}%"
  echo "$msg"
  return 0
}

restore_limits() {
  [ -n "${SLICE_DIR:-}" ] && [ -d "$SLICE_DIR" ] || return 0
  if [ "$KEEP" -eq 0 ]; then
    if [ -w "$SLICE_DIR/memory.max" ]; then echo max > "$SLICE_DIR/memory.max"; fi
    if [ -w "$SLICE_DIR/memory.swap.max" ]; then echo max > "$SLICE_DIR/memory.swap.max"; fi
    if [ -w "$SLICE_DIR/cpu.max" ]; then echo "max 100000" > "$SLICE_DIR/cpu.max"; fi
    if [ -w "$SLICE_DIR/pids.max" ]; then echo max > "$SLICE_DIR/pids.max"; fi
    echo "run_tests.sh: limits restored (use --keep to persist them)"
  fi
}

report_metrics() {
  [ -f "$SLICE_DIR/memory.peak" ] || return 0
  local peak oom now oombase
  peak="$(cat "$SLICE_DIR/memory.peak" 2>/dev/null || echo '?')"
  now="$(awk '/^oom_kill/ {print $2}' "$SLICE_DIR/memory.events" 2>/dev/null || echo 0)"
  oombase="${OOM_BASELINE:-0}"
  oom=$(( now - oombase ))
  [ "$oom" -lt 0 ] && oom=0
  echo "run_tests.sh: memory peak=${peak}B (high-water since slice creation) oom_kill_delta=${oom}"
  if [ "$oom" -gt 0 ]; then
    {
      echo "run_tests.sh: WARNING: a process was OOM-killed at the memory cap."
      echo "run_tests.sh: raise the cap (--mem), reduce parallelism (pass -j N to ctest),"
      echo "run_tests.sh: or split the suite (run integration tests separately)."
    } >&2
  fi
  OOM_SEEN="$oom"
}

trap 'restore_limits 2>/dev/null || true' INT TERM

# ------------------------------------------------------------------------ main
if setup_isolation; then
  # Move this script shell into the slice *before* spawning ctest, so ctest
  # and every test binary it forks are charged against the caps from the
  # first page they touch. (A subshell would fork before the move completes
  # and escape the slice; the main shell must move first.)
  echo $$ > "$SLICE_DIR/cgroup.procs"
  rc=0
  set +e
  ctest --test-dir "$BUILD" "${CTEST_ARGS[@]}"
  rc=$?
  set -e
  restore_limits || true
  report_metrics || true
  [ "$KEEP" -eq 0 ] && [ -n "${SLICE_DIR:-}" ] && [ -d "$SLICE_DIR" ] && rmdir "$SLICE_DIR" 2>/dev/null || true
  if [ "$rc" -ne 0 ] && [ "${OOM_SEEN:-0}" -gt 0 ]; then
    echo "run_tests.sh: test failures attributed to the memory cap (oom_kill>0)"
    rc=137
  fi
  exit "$rc"
else
  echo "run_tests.sh: running plain ctest"
  ctest --test-dir "$BUILD" "${CTEST_ARGS[@]}"
fi
