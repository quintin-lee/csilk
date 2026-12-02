#!/usr/bin/env bash
set -euo pipefail

# Build, test, and install all contrib packages in topological dependency order
# against an installed csilk prefix.
#
# Usage:
#   ./contrib/build_all.sh [--web-only] [--with-wasm] [--shared] [PREFIX]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WEB_ONLY=0
WITH_WASM=0
BUILD_SHARED="OFF"
PREFIX=""

for arg in "$@"; do
  case "$arg" in
    --web-only)
      WEB_ONLY=1
      ;;
    --with-wasm)
      WITH_WASM=1
      ;;
    --shared)
      BUILD_SHARED="ON"
      ;;
    -h|--help)
      echo "Usage: $0 [--web-only] [--with-wasm] [--shared] [PREFIX]"
      echo "  --web-only   Build only active Web/Protocol extensions (grpc, permission, http3)"
      echo "  --with-wasm  Also build experimental WAMR package"
      echo "  --shared     Build shared libraries"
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

if [ "$WEB_ONLY" -eq 1 ]; then
  PACKAGES=(grpc permission http3)
else
  PACKAGES=(csv vector raft grpc permission http3 ai workflow mcp)
fi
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
