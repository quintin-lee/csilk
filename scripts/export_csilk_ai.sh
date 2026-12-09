#!/usr/bin/env bash
set -euo pipefail

# Export csilk's 5 Maintenance contrib packages (vector, raft, ai, workflow, mcp)
# into a standalone quintin-lee/csilk-ai repository while preserving commit history
# via `git filter-repo`.
#
# Usage:
#   ./scripts/export_csilk_ai.sh [OPTIONS] [TARGET_DIR]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

TARGET_DIR="/tmp/csilk-ai"
CSILK_REF="v2.0.1"
NO_COMMIT=0
FORCE=0

usage() {
  cat <<'EOF'
Usage: export_csilk_ai.sh [OPTIONS] [TARGET_DIR]

Export contrib/{vector,raft,ai,workflow,mcp} into a standalone quintin-lee/csilk-ai
Git repository with preserved history (via `git filter-repo`).

Arguments:
  TARGET_DIR          Destination directory for exported repo (default: /tmp/csilk-ai)

Options:
  --csilk-ref <tag>   csilk git tag/branch pinned in generated CI (default: v2.0.1)
  --no-commit         Leave generated scaffolding unstaged for manual inspection
  --force             Remove existing TARGET_DIR before cloning
  -h, --help          Show this help message and exit
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --csilk-ref)
      shift
      CSILK_REF="${1:?--csilk-ref requires a git tag or branch}"
      ;;
    --no-commit)
      NO_COMMIT=1
      ;;
    --force)
      FORCE=1
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    -*)
      echo "Error: unknown option '$1'" >&2
      usage >&2
      exit 1
      ;;
    *)
      TARGET_DIR="$1"
      ;;
  esac
  shift
done

if ! command -v git >/dev/null 2>&1; then
  echo "Error: git is required." >&2
  exit 1
fi

if ! git filter-repo --version >/dev/null 2>&1; then
  cat >&2 <<'EOF'
Error: `git filter-repo` is not installed.
Install it with one of:
  pip install --user git-filter-repo
  sudo apt-get install git-filter-repo
  sudo pacman -S git-filter-repo
EOF
  exit 1
fi

if [ -e "$TARGET_DIR" ]; then
  if [ "$FORCE" -eq 1 ]; then
    rm -rf "$TARGET_DIR"
  else
    echo "Error: destination '$TARGET_DIR' already exists (pass --force to overwrite)." >&2
    exit 1
  fi
fi

echo "==> Cloning $REPO_ROOT -> $TARGET_DIR"
git clone --no-local "$REPO_ROOT" "$TARGET_DIR"

echo "==> Filtering history with git filter-repo"
git -C "$TARGET_DIR" filter-repo --force \
  --path contrib/ai --path-rename contrib/ai:packages/ai \
  --path contrib/vector --path-rename contrib/vector:packages/vector \
  --path contrib/raft --path-rename contrib/raft:packages/raft \
  --path contrib/workflow --path-rename contrib/workflow:packages/workflow \
  --path contrib/mcp --path-rename contrib/mcp:packages/mcp \
  --path share/csilk/workflow_ui.html --path-rename share/csilk/workflow_ui.html:packages/workflow/share/csilk/workflow_ui.html \
  --path docs/en/module-design/workflow.md --path-rename docs/en/module-design/workflow.md:docs/en/workflow.md \
  --path docs/zh-CN/module-design/workflow.md --path-rename docs/zh-CN/module-design/workflow.md:docs/zh-CN/workflow.md \
  --path docs/en/module-design/mcp-protocol.md --path-rename docs/en/module-design/mcp-protocol.md:docs/en/mcp-protocol.md \
  --path docs/zh-CN/module-design/mcp-protocol.md --path-rename docs/zh-CN/module-design/mcp-protocol.md:docs/zh-CN/mcp-protocol.md \
  --path .clang-format \
  --path .clang-tidy \
  --path LICENSE

# Clear inherited monolithic csilk tags so the exported repo starts with clean versioning.
git -C "$TARGET_DIR" for-each-ref --format='delete %(refname)' refs/tags | git -C "$TARGET_DIR" update-ref --stdin

echo "==> Updating packages/workflow/CMakeLists.txt to install workflow_ui.html"
python3 - "$TARGET_DIR/packages/workflow/CMakeLists.txt" <<'PYEOF'
import pathlib
import sys

path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
install_snippet = (
    'install(FILES share/csilk/workflow_ui.html\n'
    '    DESTINATION ${CMAKE_INSTALL_DATADIR}/csilk\n'
    ')'
)
if "workflow_ui.html" not in text:
    anchor = "install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})"
    if anchor not in text:
        sys.stderr.write(f"Error: could not find '{anchor}' in {path}\n")
        sys.exit(1)
    text = text.replace(anchor, anchor + "\n" + install_snippet, 1)
    path.write_text(text, encoding="utf-8")
PYEOF

echo "==> Writing standalone csilk-ai repository scaffolding"
mkdir -p "$TARGET_DIR/scripts" "$TARGET_DIR/.github/workflows"

cat >"$TARGET_DIR/.gitignore" <<'EOF'
build*/
/build/
.cache/
*.o
*.a
*.so
*.so.*
*.dylib
compile_commands.json
.DS_Store
EOF

cat >"$TARGET_DIR/README.md" <<'EOF'
# csilk-ai

Standalone AI, Agent Workflow, Vector Index, Consensus (Raft), and MCP extension suite for the [csilk](https://github.com/quintin-lee/csilk) C23 web framework.

Extracted from `quintin-lee/csilk` (`contrib/`) with full git history preserved.

## Compatibility

| `csilk-ai` | Required `csilk` | Notes |
|---|---|---|
| `v2.0.x` | `csilk >= 2.0.0` (`SOVERSION 5`) | `workflow` additionally requires `-DCSILK_ENABLE_MQ=ON` (or `-DCSILK_BUILD_STABLE=ON`) |

## Packages & Topological Order

| Package | CMake Target | Dependencies on `csilk` | Upstream `csilk-ai` Packages |
|---|---|---|---|
| [`packages/vector`](packages/vector/README.md) | `csilk_vector::vector` | `csilk::runtime`, `csilk::base` | None |
| [`packages/raft`](packages/raft/README.md) | `csilk_raft::raft` | `csilk::runtime`, `csilk::base` | None |
| [`packages/ai`](packages/ai/README.md) | `csilk_ai::ai` | `csilk::http`, `csilk::runtime`, `csilk::base` | None |
| [`packages/workflow`](packages/workflow/README.md) | `csilk_workflow::workflow` | `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base`, `csilk::mq` | `csilk_ai`, `csilk_vector`, `csilk_raft` |
| [`packages/mcp`](packages/mcp/README.md) | `csilk_mcp::mcp` | `csilk::app`, `csilk::http`, `csilk::runtime`, `csilk::base` | `csilk_ai`, `csilk_workflow` |

## Quick Start

First build and install `csilk` (with `CSILK_BUILD_STABLE=ON` or `CSILK_ENABLE_MQ=ON`):

```bash
cmake -B build_csilk -S /path/to/csilk -DCSILK_BUILD_STABLE=ON -DCSILK_BUILD_TESTS=OFF
cmake --build build_csilk -j
cmake --install build_csilk --prefix /tmp/csilk-prefix
```

Then build, test, and install all `csilk-ai` packages in topological order:

```bash
./scripts/build_all.sh /tmp/csilk-prefix
# Optional shared libraries, clang-tidy, and libFuzzer smoke run (Clang):
CC=clang ./scripts/build_all.sh --shared --tidy --fuzzers /tmp/csilk-prefix
```

Consuming from a downstream CMake project:

```cmake
find_package(csilk 2.0.0 REQUIRED)
find_package(csilk_ai 2.0.0 REQUIRED)
find_package(csilk_workflow 2.0.0 REQUIRED)
target_link_libraries(my_app PRIVATE csilk::app csilk_ai::ai csilk_workflow::workflow)
```
EOF

cat >"$TARGET_DIR/scripts/build_all.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail

# Build, test, and install all csilk-ai packages in topological dependency order
# against an installed csilk prefix.
#
# Usage:
#   ./scripts/build_all.sh [--shared] [--tidy] [--fuzzers] [--fuzz-time N] [PREFIX]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

BUILD_SHARED="OFF"
TIDY=0
FUZZERS=0
FUZZ_TIME=30
PREFIX=""

while [ $# -gt 0 ]; do
  case "$1" in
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
      FUZZ_TIME="${1:?--fuzz-time requires a value (seconds)}"
      ;;
    -h|--help)
      echo "Usage: $0 [--shared] [--tidy] [--fuzzers] [--fuzz-time N] [PREFIX]"
      exit 0
      ;;
    *)
      PREFIX="$1"
      ;;
  esac
  shift
done

if [ -z "$PREFIX" ]; then
  PREFIX="${CSILK_PREFIX:-/tmp/csilk-prefix}"
fi

BUILD_ROOT="${CSILK_AI_BUILD_ROOT:-/tmp/csilk-ai-build}"
mkdir -p "$PREFIX" "$BUILD_ROOT"

NPROC="$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
PACKAGES=(vector raft ai workflow mcp)

for pkg in "${PACKAGES[@]}"; do
  echo "============================================================"
  echo "==> Building & testing packages/$pkg (prefix=$PREFIX)"
  echo "============================================================"
  src="$REPO_ROOT/packages/$pkg"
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
    command -v clang-tidy >/dev/null || { echo "clang-tidy not found" >&2; exit 1; }
    mapfile -t tidy_sources < <(find "$src/src" -name '*.c' | sort)
    echo "==> clang-tidy packages/$pkg (${#tidy_sources[@]} files)"
    clang-tidy --quiet \
      --warnings-as-errors='*' \
      --extra-arg=-Wno-everything \
      --extra-arg=-std=gnu23 \
      -p "$bld" \
      "${tidy_sources[@]}"
  fi

  if [ "$FUZZERS" -eq 1 ]; then
    fuzz_corpus="$(mktemp -d)"
    if [ -d "$src/fuzz/corpus" ]; then
      cp -r "$src/fuzz/corpus/." "$fuzz_corpus/"
    fi
    mapfile -t fuzz_bins < <(find "$bld" -maxdepth 1 -type f -name 'fuzz_*' | sort)
    for bin in "${fuzz_bins[@]}"; do
      echo "==> Smoke-running $(basename "$bin") for ${FUZZ_TIME}s"
      "$bin" -max_total_time="$FUZZ_TIME" "$fuzz_corpus"
    done
    rm -rf "$fuzz_corpus"
  fi

  cmake --install "$bld" --prefix "$PREFIX"
done

echo "✅ All csilk-ai packages built, tested, and installed to $PREFIX"
EOF
chmod +x "$TARGET_DIR/scripts/build_all.sh"

cat >"$TARGET_DIR/.github/workflows/ci.yml" <<EOF
name: csilk-ai CI

on:
  push:
    branches: [main, master]
    tags: ['v*']
  pull_request:
  schedule:
    - cron: '0 4 * * 1'

jobs:
  build-and-test:
    name: Build, Test, Tidy & Fuzz (\${{ github.event_name == 'schedule' && 'csilk@master' || 'csilk@${CSILK_REF}' }})
    runs-on: ubuntu-24.04
    steps:
      - uses: actions/checkout@v5

      - name: Install dependencies
        run: |
          sudo apt-get update
          sudo apt-get install -y --no-install-recommends \\
            cmake clang clang-tidy pkg-config git ca-certificates \\
            libuv1-dev libnghttp2-dev libssl-dev \\
            zlib1g-dev libyaml-dev libcurl4-openssl-dev

      - name: Checkout csilk
        uses: actions/checkout@v5
        with:
          repository: quintin-lee/csilk
          ref: \${{ github.event_name == 'schedule' && 'master' || '${CSILK_REF}' }}
          path: _csilk

      - name: Build & install csilk prefix
        run: |
          cmake -B _csilk_build -S _csilk \\
            -DCMAKE_C_COMPILER=clang \\
            -DCMAKE_BUILD_TYPE=Release \\
            -DCSILK_BUILD_STABLE=OFF \\
            -DCSILK_ENABLE_MQ=ON \\
            -DCSILK_BUILD_SHARED=ON \\
            -DCSILK_BUILD_TESTS=OFF \\
            -DCSILK_BUILD_EXAMPLES=OFF
          cmake --build _csilk_build -j\$(nproc)
          cmake --install _csilk_build --prefix /tmp/csilk-prefix

      - name: Build, test, tidy, and fuzz packages (static)
        run: CC=clang bash ./scripts/build_all.sh --tidy --fuzzers /tmp/csilk-prefix

      - name: Build & test packages (shared)
        run: CC=clang bash ./scripts/build_all.sh --shared /tmp/csilk-prefix
EOF

if [ "$NO_COMMIT" -eq 0 ]; then
  git -C "$TARGET_DIR" add .gitignore README.md packages/workflow/CMakeLists.txt scripts/build_all.sh .github/workflows/ci.yml
  git -C "$TARGET_DIR" commit -m "chore(repo): 🧹 bootstrap standalone quintin-lee/csilk-ai repository"
fi

cat <<EOF

✅ Standalone csilk-ai repository prepared at: $TARGET_DIR
Next steps once git@github.com:quintin-lee/csilk-ai.git is created:
  git -C "$TARGET_DIR" remote add origin git@github.com:quintin-lee/csilk-ai.git
  git -C "$TARGET_DIR" branch -M master
  git -C "$TARGET_DIR" push -u origin master
  git -C "$TARGET_DIR" tag -a v2.0.0 -m "Release v2.0.0"
  git -C "$TARGET_DIR" push origin v2.0.0
EOF
