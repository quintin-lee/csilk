#!/usr/bin/env bash
set -euo pipefail

# Build, test, and install all contrib packages in topological dependency order
# against an installed csilk prefix.
#
# Usage:
#   ./contrib/build_all.sh [--with-wasm] [--shared] [PREFIX]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WITH_WASM=0
BUILD_SHARED="OFF"
PREFIX=""

for arg in "$@"; do
  case "$arg" in
    --with-wasm)
      WITH_WASM=1
      ;;
    --shared)
      BUILD_SHARED="ON"
      ;;
    -h|--help)
      echo "Usage: $0 [--with-wasm] [--shared] [PREFIX]"
      exit 0
      ;;
    *)
      PREFIX="$arg"
      ;;
  esac
done

if [ -z "$PREFIX" ]; then
  PREFIX="${CSILK_PREFIX:-/tmp/csilk-contrib-prefix}"
fi

BUILD_ROOT="${CSILK_CONTRIB_BUILD_ROOT:-/tmp/csilk-contrib-build}"
mkdir -p "$PREFIX" "$BUILD_ROOT"

NPROC="$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"

PACKAGES=(csv vector raft grpc permission http3 ai workflow mcp)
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
    -DCSILK_BUILD_TESTS=ON
  cmake --build "$bld" -j"$NPROC"
  ctest --test-dir "$bld" --output-on-failure --timeout 90
  cmake --install "$bld" --prefix "$PREFIX"
done

echo "✅ All selected contrib packages built, tested, and installed to $PREFIX"
