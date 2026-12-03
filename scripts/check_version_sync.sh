#!/usr/bin/env bash
#
# check_version_sync.sh — Verify CMake version matches git tag or expected release version.
#
# Usage:
#   ./scripts/check_version_sync.sh                      # Verify CMake version == latest git tag
#   ./scripts/check_version_sync.sh --expected 0.5.1     # Verify CMake version == 0.5.1
#   ./scripts/check_version_sync.sh --ci                 # CI mode
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

EXPECTED_VERSION=""
CI_MODE=false

while [[ $# -gt 0 ]]; do
  case "$1" in
    --expected|--target|-e|-t)
      EXPECTED_VERSION="${2:-}"
      shift 2
      ;;
    --ci)
      CI_MODE=true
      shift
      ;;
    -h|--help)
      echo "Usage: $0 [--expected <version>] [--ci]"
      exit 0
      ;;
    *)
      echo "Unknown option: $1"
      exit 1
      ;;
  esac
done

# Extract version from CMakeLists.txt / cmake/options.cmake
CMAKE_VERSION=$(grep -E '^set\(CSILK_VERSION_(MAJOR|MINOR|PATCH)' "$PROJECT_DIR/CMakeLists.txt" "$PROJECT_DIR/cmake/options.cmake" 2>/dev/null \
  | grep -oE '[0-9]+' \
  | tr '\n' '.' \
  | sed 's/\.$//')

if [ -z "$CMAKE_VERSION" ]; then
  echo "ERROR: Could not extract version from CMakeLists.txt or cmake/options.cmake"
  exit 1
fi

echo "CMake version: $CMAKE_VERSION"

# Verify @version Doxygen tags in include/ and src/ match CMAKE_VERSION
STALE_HEADERS=$(grep -rnE "@version [0-9]+\.[0-9]+\.[0-9]+" --include="*.h" --include="*.c" "$PROJECT_DIR/include" "$PROJECT_DIR/src" 2>/dev/null \
  | grep -v "@version ${CMAKE_VERSION}$" || true)

if [ -n "$STALE_HEADERS" ]; then
  echo "✗ Stale @version tags found (expected @version $CMAKE_VERSION):"
  echo "$STALE_HEADERS"
  exit 1
fi
echo "✓ Header/source @version tags OK ($CMAKE_VERSION)"

# Packaging manifests and tooling must track the same version.  These files
# are not covered by the @version sweep above, so drift there ships stale
# packages under the current tag.
VERSION_MISMATCH=0

check_version_ref() {
  local label="$1" file="$2" value="$3"
  if [[ ! -f "$PROJECT_DIR/$file" ]]; then
    return 0
  fi
  if [[ -z "$value" ]]; then
    echo "✗ Could not parse a version string from $file"
    VERSION_MISMATCH=1
  elif [[ "$value" != "$CMAKE_VERSION" ]]; then
    echo "✗ $file version $value does not match CMake $CMAKE_VERSION"
    VERSION_MISMATCH=1
  else
    echo "✓ $label version OK ($value)"
  fi
}

CONAN_VERSION=$(sed -n 's/^[[:space:]]*version = "\([0-9][0-9.]*\)"/\1/p' "$PROJECT_DIR/conanfile.py" 2>/dev/null | head -n1)
VCPKG_VERSION=$(sed -n 's/.*"version-semver"[[:space:]]*:[[:space:]]*"\([0-9][0-9.]*\)".*/\1/p' "$PROJECT_DIR/cmake/ports/csilk/vcpkg.json" 2>/dev/null | head -n1)
PY_VERSION=$(sed -n 's/^__version__ = "\([0-9][0-9.]*\)"/\1/p' "$PROJECT_DIR/python/csilk/_version.py" 2>/dev/null | head -n1)
SKEL_VERSION=$(sed -n 's/^VERSION = "\([0-9][0-9.]*\)"/\1/p' "$PROJECT_DIR/scripts/csilkskel" 2>/dev/null | head -n1)

check_version_ref "conanfile.py" "conanfile.py" "$CONAN_VERSION"
check_version_ref "vcpkg.json" "cmake/ports/csilk/vcpkg.json" "$VCPKG_VERSION"
check_version_ref "python/_version.py" "python/csilk/_version.py" "$PY_VERSION"
check_version_ref "csilkskel" "scripts/csilkskel" "$SKEL_VERSION"

if [[ "$VERSION_MISMATCH" -ne 0 ]]; then
  echo "✗ Version drift detected; run ./scripts/tag-release.sh <version> or fix the files above."
  exit 1
fi

# If expected version was explicitly provided, verify CMake matches it
if [ -n "$EXPECTED_VERSION" ]; then
  EXPECTED_CLEAN="${EXPECTED_VERSION#v}"
  echo "Expected version: $EXPECTED_CLEAN"
  if [ "$CMAKE_VERSION" = "$EXPECTED_CLEAN" ]; then
    echo "✓ Version sync OK: $CMAKE_VERSION matches expected $EXPECTED_CLEAN"
    exit 0
  else
    echo "✗ Version mismatch: CMake=$CMAKE_VERSION, expected=$EXPECTED_CLEAN"
    exit 1
  fi
fi

# Otherwise, verify CMake matches latest git tag
GIT_TAG=$(git -C "$PROJECT_DIR" describe --tags --abbrev=0 2>/dev/null || echo "")
GIT_TAG_CLEAN="${GIT_TAG#v}"

echo "Latest git tag: ${GIT_TAG:-<none>}"

if [ -z "$GIT_TAG_CLEAN" ]; then
  echo "WARNING: No git tags found. Cannot verify version sync against git tag."
  exit 0
fi

if [ "$CMAKE_VERSION" = "$GIT_TAG_CLEAN" ]; then
  echo "✓ Version sync OK: $CMAKE_VERSION"
  exit 0
else
  echo "✗ Version mismatch: CMakeLists.txt=$CMAKE_VERSION, git tag=$GIT_TAG_CLEAN"
  echo ""
  echo "To fix:"
  echo "  1. Update CSILK_VERSION_MAJOR/MINOR/PATCH in cmake/options.cmake to match the release tag"
  echo "  2. Or create a new git tag:  git tag v$CMAKE_VERSION"
  echo "  3. Or run: ./scripts/tag-release.sh"
  exit 1
fi
