#!/usr/bin/env bash
# scripts/pre_commit_checks.sh — Pre-commit compliance gate for csilk.
#
# Runs the documentation + compliance checks that must pass before a commit.
# Two modes:
#   --fast   (default)  Quick checks that do not require a build tree.
#   --full              Includes build-dependent checks (needs build_full/).
#
# Usage:
#   ./scripts/pre_commit_checks.sh              # fast mode (recommended per commit)
#   ./scripts/pre_commit_checks.sh --full       # full mode (before push / CI-like)
#   ./scripts/pre_commit_checks.sh --help
#
# Exit codes:
#   0  all checks passed
#   1  one or more checks failed

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

MODE="fast"
for arg in "$@"; do
  case "$arg" in
    --fast)   MODE="fast"   ;;
    --full)   MODE="full"   ;;
    --help|-h)
      echo "Usage: $0 [--fast|--full] [--help]"
      exit 0
      ;;
    *)
      echo "Unknown argument: $arg" >&2
      exit 2
      ;;
  esac
done

cd "${REPO_DIR}" || exit 3

FAIL=0
PASS=0

run() {
  local name="$1"; shift
  # 将空格和 / 替换为 _，避免测试名称中的特殊字符破坏日志文件路径
  local safe_name="${name// /_}"
  safe_name="${safe_name//\//_}"
  printf '[pre-commit] %s … ' "$name"
  if "$@" >/tmp/precommit_${safe_name}.log 2>&1; then
    echo "✅ PASS"
    PASS=$((PASS + 1))
  else
    echo "❌ FAIL"
    FAIL=$((FAIL + 1))
    echo "   log tail:"
    tail -5 "/tmp/precommit_${safe_name}.log" | sed 's/^/   /'
  fi
}

# ---------------------------------------------------------------------------
# Fast checks (no build tree required)
# ---------------------------------------------------------------------------
run "docs path check"       python3 scripts/check_docs_paths.py
run "mermaid diagrams"      python3 scripts/check_mermaid.py .
run "version sync"          ./scripts/check_version_sync.sh
run "sync primitives"       bash ./scripts/check_sync_primitives.sh
run "module manifest"       bash ./scripts/check_module_manifest.sh
run "clang-format"          cmake --build build_full --target check-format -j"$(nproc 2>/dev/null || echo 4)"

# ---------------------------------------------------------------------------
# Full checks (require build_full/ — slower, run before push)
# ---------------------------------------------------------------------------
if [[ "$MODE" == "full" ]]; then
  run "tidy"                cmake --build build_full --target tidy -j"$(nproc 2>/dev/null || echo 4)"
  run "layer deps"          cmake --build build_full --target check-layer-deps -j"$(nproc 2>/dev/null || echo 4)"
  run "ABI compatibility"   bash ./scripts/check_abi_compatibility.sh build_full/libcsilk.so
  run "T2 frozen symbols"   bash ./scripts/check_tier_gates.sh --build-dir build_full --t2-frozen-check
  run "Web Core zero sqlite/curl"
    bash -c '! ldd build_core/libcsilk.so 2>/dev/null | grep -qiE "sqlite|curl"'
fi

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
echo
echo "========================================"
echo " Pre-commit check summary ($MODE mode)"
echo "========================================"
echo "  Passed: $PASS"
echo "  Failed: $FAIL"
echo "========================================"

if [[ "$FAIL" -gt 0 ]]; then
  echo "❌ Pre-commit checks FAILED. Fix the above errors before committing."
  exit 1
fi
echo "✅ All pre-commit checks passed."
exit 0
