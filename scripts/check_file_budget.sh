#!/usr/bin/env bash
# check_file_budget.sh — temporary structural budgets (folded into tier gates in Task 5).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
fail=0
check_lines() {
    local path="$1" limit="$2" actual
    actual=$(wc -l < "$path")
    if (( actual > limit )); then
        echo "❌ $path has $actual lines (budget $limit)" >&2
        fail=1
    else
        echo "✔ $path: $actual lines (budget $limit)"
    fi
}
check_inline() {
    local path="$1" limit="$2" actual
    actual=$(grep -c 'static inline' "$path")
    if (( actual > limit )); then
        echo "❌ $path has $actual static inline definitions (budget $limit)" >&2
        fail=1
    else
        echo "✔ $path: $actual static inline definitions (budget $limit)"
    fi
}
check_lines  include/csilk/core/sys_io.h 750
check_inline include/csilk/core/sys_io.h 20
check_lines  src/modules/db/db.c 900
exit "$fail"
