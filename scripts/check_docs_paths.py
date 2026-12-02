#!/usr/bin/env python3
"""check_docs_paths.py - scan documentation for references to missing source paths.

The project layout was consolidated under `src/modules/` and `include/csilk/`.
Many older design documents still point at the pre-1.0 layout. This gate finds
`(src|include)/...c|h` references in Markdown that do not resolve to a real
file, resolves each to its current location (explicit override map first, then
a unique basename lookup), and fails CI so the docs cannot silently rot again.

Usage:
    python3 scripts/check_docs_paths.py            # report only, exit 1 on drift
    python3 scripts/check_docs_paths.py --fix     # rewrite stale paths in place
    python3 scripts/check_docs_paths.py --help

Historical records (CHANGELOG*) and implementation plans
(docs/superpowers/plans/) are intentionally excluded: they legitimately
mention files that were later removed or are not yet created.
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from collections import defaultdict
from pathlib import Path

# A source path ends in .c or .h, but NOT .h.in (e.g. version.h.in).
PATH_RE = re.compile(
    r"(?<![A-Za-z0-9_./-])(?:contrib/[A-Za-z0-9_.-]+/)?(?:src|include)/[A-Za-z0-9_./-]+\.(?:c|h)(?![A-Za-z0-9_.])"
)

ROOT = Path(__file__).resolve().parent.parent
OVERRIDE_MAP = ROOT / "docs" / "legacy_paths.map"
EXCLUDED_DIRS = {"html", "node_modules", ".git", "build_core", "build_full", "build_stable"}
EXCLUDED_NAMES = ("CHANGELOG",)
# Plans describe future file layouts, so their source-path mentions are
# intentionally not resolved against the current tree.
EXCLUDED_PATH_PARTS = ("docs/superpowers/plans",)


def doc_files() -> list[Path]:
    out: list[Path] = []
    for base in (ROOT / "docs", ROOT):
        for p in base.rglob("*.md"):
            rel = p.relative_to(ROOT)
            if any(part in EXCLUDED_DIRS for part in rel.parts):
                continue
            if any(tag in p.name for tag in EXCLUDED_NAMES):
                continue
            if any(str(p).startswith(str(ROOT / part)) for part in EXCLUDED_PATH_PARTS):
                continue
            if base == ROOT and rel.parent != Path("."):
                continue  # only root-level markdown at the top level
            if p not in out:
                out.append(p)
    return sorted(out)


def load_overrides() -> dict[str, str]:
    result: dict[str, str] = {}
    if not OVERRIDE_MAP.exists():
        return result
    for raw in OVERRIDE_MAP.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "|" not in line:
            print(f"⚠️  malformed override line (skipped): {line}", file=sys.stderr)
            continue
        old, new = (part.strip() for part in line.split("|", 1))
        result[old] = new
    return result


def build_basename_index() -> dict[str, list[str]]:
    index: dict[str, list[str]] = defaultdict(list)
    search_roots = [ROOT / "src", ROOT / "include"]
    contrib_dir = ROOT / "contrib"
    if contrib_dir.is_dir():
        for pkg in sorted(contrib_dir.iterdir()):
            if not pkg.is_dir():
                continue
            for sub in ("src", "include"):
                if (pkg / sub).is_dir():
                    search_roots.append(pkg / sub)
    for base in search_roots:
        for path in base.rglob("*"):
            if not path.is_file():
                continue
            if path.suffix not in (".c", ".h") and not path.name.endswith(".h.in"):
                continue
            rel = path.relative_to(ROOT).as_posix()
            index[path.name].append(rel)
            if path.name.endswith(".h.in"):
                index[path.name[:-3]].append(rel)  # version.h.in -> version.h
    return index


def resolve(path: str, overrides: dict[str, str], index: dict[str, list[str]]) -> str | None:
    if (ROOT / path).is_file():
        return path
    if path in overrides:
        candidate = overrides[path]
        if candidate == "REMOVED":
            return "REMOVED"
        if not (ROOT / candidate).is_file():
            print(f"⚠️  override target missing for {path}: {candidate}", file=sys.stderr)
            return None
        return candidate
    matches = index.get(os.path.basename(path), [])
    if len(matches) == 1:
        return matches[0]
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fix", action="store_true", help="rewrite stale paths in place")
    args = ap.parse_args()

    overrides = load_overrides()
    index = build_basename_index()
    files = doc_files()

    stale: dict[str, list[Path]] = defaultdict(list)
    unresolved: dict[str, list[Path]] = defaultdict(list)
    resolved: dict[str, str] = {}

    for f in files:
        text = f.read_text(encoding="utf-8", errors="replace")
        for path in set(PATH_RE.findall(text)):
            if (ROOT / path).is_file():
                continue
            target = resolve(path, overrides, index)
            if target is None:
                unresolved[path].append(f)
            else:
                stale[path].append(f)
                resolved[path] = target

    if not stale and not unresolved:
        print(f"✅ Docs path check PASSED: {len(files)} Markdown files, 0 stale references.")
        return 0

    print(f"🔍 Docs path check: {len(files)} Markdown files scanned.")
    if stale:
        print(f"  {len(stale)} distinct stale path(s), {sum(len(v) for v in stale.values())} occurrence(s):")
        for path in sorted(stale):
            print(f"    {path} -> {resolved[path]}  ({len(stale[path])} files)")
    if unresolved:
        print(f"  {len(unresolved)} unresolved path(s) (add an override to docs/legacy_paths.map):")
        for path in sorted(unresolved):
            print(f"    {path}  ({len(unresolved[path])} files)")

    if not args.fix:
        print("\n❌ Docs path check FAILED. Re-run with --fix to apply the mappings above,")
        print("   or add explicit overrides for unresolved paths.")
        return 1

    changed = 0
    for f in files:
        original = f.read_text(encoding="utf-8", errors="replace")
        text = original
        for old, new in sorted(resolved.items(), key=lambda kv: len(kv[0]), reverse=True):
            repl = "(removed)" if new == "REMOVED" else new
            text = re.sub(
                rf"(?<![A-Za-z0-9_./-]){re.escape(old)}(?![A-Za-z0-9_.])",
                lambda _m, r=repl: r,
                text,
            )
        if text != original:
            f.write_text(text, encoding="utf-8")
            changed += 1
    print(f"\n✅ Rewrote stale paths in {changed} file(s). Re-run without --fix to verify.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
