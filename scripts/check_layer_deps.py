#!/usr/bin/env python3
"""check_layer_deps.py - verify real symbol dependencies match declared CMake links.

Every csilk static archive (Web Core layers and optional modules) may only
reference ``csilk_*`` / ``_csilk_*`` symbols that are defined by itself or by a
library it (transitively) declares through ``csilk_link_module()`` in
``cmake/targets.cmake``. CMake writes the declared graph to
``<build>/csilk_link_graph.txt`` at generate time; this script compares it with
the undefined symbols reported by ``nm`` for each built archive.

It catches two classes of structural rot:

* **Upward / cyclic layer references** - e.g. ``csilk_base`` calling into
  ``csilk_runtime`` or ``csilk_runtime`` calling into ``csilk_http``.
* **Undeclared module edges** - e.g. ``csilk_mcp`` calling ``csilk_workflow``
  without linking it, which only breaks for consumers that enable one module
  but not the other.

The declared graph itself must also be acyclic.

Usage:
    python3 scripts/check_layer_deps.py build_full   # after building the libs
    python3 scripts/check_layer_deps.py --help
"""

from __future__ import annotations

import argparse
import collections
import shutil
import subprocess
import sys
from pathlib import Path

GRAPH_FILE = "csilk_link_graph.txt"
SYMBOL_PREFIXES = ("csilk_", "_csilk_")


def load_graph(build_dir: Path) -> tuple[dict[str, Path], dict[str, set[str]]]:
    path = build_dir / GRAPH_FILE
    if not path.is_file():
        sys.exit(f"error: {path} not found - configure the build with the current cmake/ first")
    archives: dict[str, Path] = {}
    deps: dict[str, set[str]] = {}
    for line in path.read_text().splitlines():
        if not line.strip():
            continue
        target, archive, declared = (line.split("|") + ["", ""])[:3]
        archives[target] = Path(archive)
        deps[target] = set(declared.split())
    return archives, deps


def closure(deps: dict[str, set[str]]) -> dict[str, set[str]]:
    out: dict[str, set[str]] = {}
    for start in deps:
        seen: set[str] = set()
        stack = list(deps[start])
        while stack:
            cur = stack.pop()
            if cur in seen:
                continue
            seen.add(cur)
            stack.extend(deps.get(cur, ()))
        out[start] = seen
    return out


def find_cycle(deps: dict[str, set[str]]) -> list[str] | None:
    WHITE, GREY, BLACK = 0, 1, 2
    color = dict.fromkeys(deps, WHITE)
    stack: list[str] = []

    def visit(node: str) -> list[str] | None:
        color[node] = GREY
        stack.append(node)
        for nxt in sorted(deps.get(node, ())):
            if nxt not in color:
                continue
            if color[nxt] == GREY:
                return stack[stack.index(nxt):] + [nxt]
            if color[nxt] == WHITE:
                found = visit(nxt)
                if found:
                    return found
        stack.pop()
        color[node] = BLACK
        return None

    for node in sorted(deps):
        if color[node] == WHITE:
            found = visit(node)
            if found:
                return found
    return None


def nm_symbols(nm: str, archive: Path) -> tuple[set[str], set[str]]:
    """Return (defined, strongly-undefined) csilk symbols of an archive."""
    res = subprocess.run([nm, "-g", archive], capture_output=True, text=True, check=True)
    defined: set[str] = set()
    undefined: set[str] = set()
    for line in res.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2 or not parts[-1].startswith(SYMBOL_PREFIXES):
            continue
        kind, sym = parts[-2], parts[-1]
        if kind == "U":
            undefined.add(sym)
        elif kind not in ("w", "v"):
            defined.add(sym)
    return defined, undefined - defined


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("build_dir", nargs="?", default="build", help="CMake build directory (default: build)")
    ap.add_argument("--nm", default=shutil.which("nm") or "nm", help="nm executable")
    args = ap.parse_args()

    build_dir = Path(args.build_dir).resolve()
    archives, deps = load_graph(build_dir)
    failures = 0

    cycle = find_cycle(deps)
    if cycle:
        print("FAIL declared link graph has a cycle: " + " -> ".join(cycle))
        failures += 1

    owner: dict[str, str] = {}
    undefined: dict[str, set[str]] = {}
    for target, archive in sorted(archives.items()):
        if not archive.is_file():
            sys.exit(f"error: {archive} missing - build the libraries first")
        defined, undef = nm_symbols(args.nm, archive)
        for sym in defined:
            owner.setdefault(sym, target)
        undefined[target] = undef

    allowed = closure(deps)
    violations: dict[tuple[str, str], list[str]] = collections.defaultdict(list)
    for target, syms in undefined.items():
        for sym in syms:
            dep = owner.get(sym)
            if dep and dep != target and dep not in allowed[target]:
                violations[(target, dep)].append(sym)

    for (target, dep), syms in sorted(violations.items()):
        syms.sort()
        sample = ", ".join(syms[:5]) + (" ..." if len(syms) > 5 else "")
        print(f"FAIL {target} -> {dep}: {len(syms)} undeclared symbol(s): {sample}")
        failures += 1

    if failures:
        print(f"\n{failures} layer dependency violation(s). Either remove the reference "
              "(register a hook via obs_registry/ext_registry) or declare the edge with "
              "csilk_link_module() in cmake/targets.cmake.")
        return 1
    print(f"OK {len(archives)} csilk libraries: symbol references match the declared link graph")
    return 0


if __name__ == "__main__":
    sys.exit(main())
