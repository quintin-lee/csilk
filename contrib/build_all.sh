#!/usr/bin/env bash
set -euo pipefail

# Build, test, and install all contrib packages in topological dependency order
# against an installed csilk prefix.
#
# Usage:
#   ./contrib/build_all.sh [--web-only] [--with-wasm] [--shared]
#                          [--tidy] [--fuzzers] [--fuzz-time N] [PREFIX]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WEB_ONLY=0
WITH_WASM=0
BUILD_SHARED="OFF"
TIDY=0
FUZZERS=0
FUZZ_TIME=30
PREFIX=""

while [ $# -gt 0 ]; do
  case "$1" in
    --web-only)
      WEB_ONLY=1
      ;;
    --with-wasm)
      WITH_WASM=1
      ;;
    --shared)
      BUILD_SHARED="ON"
      ;;
    --tidy)
      TIDY=1
      ;;
    --fuzzers)
      FUZZERS=1
      ;;
    --fuzz-time)
      shift
      FUZZ_TIME="${1:?--fuzz-time needs a value (seconds)}"
      ;;
    -h|--help)
      echo "Usage: $0 [--web-only] [--with-wasm] [--shared] [--tidy] [--fuzzers] [--fuzz-time N] [PREFIX]"
      echo "  --web-only   Kept for compatibility (grpc, permission, http3 are now the default;"
      echo "               AI/Vector/Raft/Workflow/MCP packages moved to csilk-dev/csilk-ai)"
      echo "  --with-wasm  Also build experimental WAMR package"
      echo "  --shared     Build shared libraries"
      echo "  --tidy       Run clang-tidy (repo .clang-tidy) over each package's C sources"
      echo "  --fuzzers    Build libFuzzer targets (Clang) and smoke-run each for --fuzz-time seconds"
      echo "  --fuzz-time  Smoke-run duration in seconds for each fuzzer (default: 30)"
      exit 0
      ;;
    *)
      PREFIX="$1"
      ;;
  esac
  shift
done

if [ -z "$PREFIX" ]; then
  PREFIX="${CSILK_PREFIX:-/tmp/csilk-contrib-prefix}"
fi

BUILD_ROOT="${CSILK_CONTRIB_BUILD_ROOT:-/tmp/csilk-contrib-build}"
mkdir -p "$PREFIX" "$BUILD_ROOT"

NPROC="$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"

# Active Web & Protocol extensions (grpc, permission, http3).
# Retained --web-only flag as a backward-compatible no-op.
PACKAGES=(grpc permission http3)
: "$WEB_ONLY"
if [ "$WITH_WASM" -eq 1 ]; then
  PACKAGES+=(wasm)
fi

for pkg in "${PACKAGES[@]}"; do
  echo "============================================================"
  echo "==> Building & testing contrib/$pkg (prefix=$PREFIX)"
  echo "============================================================"
  src="$SCRIPT_DIR/$pkg"
  bld="$BUILD_ROOT/$pkg"
  cmake -B "$bld" -S "$src" \
    -DCMAKE_PREFIX_PATH="$PREFIX" \
    -DCSILK_BUILD_SHARED="$BUILD_SHARED" \
    -DCSILK_BUILD_TESTS=ON \
    -DCSILK_BUILD_FUZZERS="$FUZZERS" \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
  cmake --build "$bld" -j"$NPROC"
  ctest --test-dir "$bld" --output-on-failure --timeout 90

  if [ "$TIDY" -eq 1 ]; then
    command -v clang-tidy >/dev/null || { echo "❌ clang-tidy not found; install it or drop --tidy" >&2; exit 1; }
    mapfile -t tidy_sources < <(find "$src/src" -name '*.c' | sort)
    echo "==> clang-tidy contrib/$pkg (${#tidy_sources[@]} source files)"
    clang-tidy --quiet \
      --warnings-as-errors='*' \
      --extra-arg=-Wno-everything \
      --extra-arg=-std=gnu23 \
      -p "$bld" \
      "${tidy_sources[@]}"
  fi

  if [ "$FUZZERS" -eq 1 ]; then
    # Seed the corpus into a scratch dir so new interesting inputs don't pollute
    # the tracked seed corpora under contrib/<pkg>/fuzz/corpus.
    FUZZ_CORPUS="$(mktemp -d)"
    trap 'rm -rf "$FUZZ_CORPUS"' EXIT
    if [ -d "$src/fuzz/corpus" ]; then
      cp -r "$src/fuzz/corpus/." "$FUZZ_CORPUS/"
    fi
    mapfile -t fuzz_bins < <(find "$bld" -maxdepth 1 -type f -name 'fuzz_*' | sort)
    for bin in "${fuzz_bins[@]}"; do
      echo "==> Smoke-running $(basename "$bin") for ${FUZZ_TIME}s"
      "$bin" -max_total_time="$FUZZ_TIME" "$FUZZ_CORPUS"
    done
  fi

  cmake --install "$bld" --prefix "$PREFIX"
done

echo "✅ All selected contrib packages built, tested, and installed to $PREFIX"
