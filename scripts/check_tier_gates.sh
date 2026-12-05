#!/usr/bin/env bash
# check_tier_gates.sh — enforce per-tier minimum test counts and line-coverage gates.
#
# Reads module tiers directly from cmake/modules.manifest:
#   - T1 (core)         : always built, ABI-locked; >= 100 tests, >= 75% line coverage
#   - T2 (supported)    : CSILK_BUILD_STABLE=ON; >= 2 test files per module, >= 70% line coverage
#   - T3 (experimental) : CSILK_BUILD_EXPERIMENTAL=ON; >= 1 test file (informational)
#   - Global src/       : >= 74% line coverage (aligned with cmake/tooling.cmake & coverage.yml)
#
# Usage:
#   scripts/check_tier_gates.sh [options]
#
# Options:
#   --min-t2-tests N           Minimum test_*.c files per T2 module (default: 2)
#   --min-global PCT           Minimum global src/ line coverage % (default: 74)
#   --min-core PCT             Minimum T1 Core line coverage % (default: 75)
#   --min-t2-cov PCT           Minimum per-module T2 line coverage % (default: 70)
#   --coverage-xml PATH        Cobertura XML from gcovr --xml (enables coverage gates)
#   --exclude-live-db-drivers  Exclude postgres/mysql/redis/mongodb.c (for local runs without DB containers)
#   --build-dir PATH           CMake build directory (uses nm on built module archives for exact ABI symbol counts)
#   --max-sys-io-lines N       Max lines in include/csilk/core/sys_io.h (default: 711)
#   --max-sys-io-inline N      Max static inline definitions in sys_io.h (default: 20)
#   --max-db-c-lines N         Max lines in src/modules/db/db.c (default: 294)
#   --max-core-c-lines N       Max lines for any single T1 Core .c file (default: 933)
#   --max-t2-c-lines N         Max lines for any single T2 supported .c file (default: 1094)
#   --max-abi-symbols N        Max frozen ABI baseline exported symbols (default: 615)
#   --max-core-abi-symbols N   Max T1 Web Core exported symbols (default: 461)
#   --t2-frozen-check          Run the T2 frozen-symbol gate: every csilk_* symbol a T2
#                              module archive exports must already appear in
#                              cmake/abi_t2/<short>_frozen_symbols.txt. Requires
#                              --build-dir pointing at a Stable build (libcsilk-<short>.a).
#   --update-t2-baseline       Regenerate cmake/abi_t2/<short>_frozen_symbols.txt from
#                              the current build output and exit (commit the diff after).
#
# Fail-closed semantics for the T2 frozen gate: --t2-frozen-check and
# --update-t2-baseline both REQUIRE --build-dir to point at a CSILK_BUILD_STABLE=ON
# build whose csilk_link_graph.txt lists the T2 module archives (libcsilk-<short>.a).
# If the given build directory is a Core-Only build (no T2 archives) or the
# archives are missing, the gate FAILS rather than skipping the check — this is
# intentional, consistent with the project's fail-closed policy for optional
# runtimes: a gate that silently passes because it cannot measure anything would
# give false confidence. Use a full Stable build directory for both flags.
#   -h, --help                 Show this help

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT"

MIN_T2_TESTS=2
MIN_GLOBAL=74
MIN_CORE=75
MIN_T2_COV=70
MAX_SYS_IO_LINES=711
MAX_SYS_IO_INLINE=20
MAX_DB_C_LINES=294
MAX_CORE_C_LINES=933
MAX_T2_C_LINES=1094
MAX_ABI_SYMBOLS=616
MAX_CORE_ABI_SYMBOLS=462
BUILD_DIR=""
COVERAGE_XML=""
EXCLUDE_LIVE_DB=0
T2_FROZEN_CHECK=0
UPDATE_T2_BASELINE=0

usage() {
    sed -n '2,31p' "$0" | sed 's/^# \{0,1\}//'
}

while (( $# > 0 )); do
    case "$1" in
        --min-t2-tests) MIN_T2_TESTS="${2:?}"; shift 2 ;;
        --min-global)   MIN_GLOBAL="${2:?}"; shift 2 ;;
        --min-core)     MIN_CORE="${2:?}"; shift 2 ;;
        --min-t2-cov)   MIN_T2_COV="${2:?}"; shift 2 ;;
        --coverage-xml) COVERAGE_XML="${2:?}"; shift 2 ;;
        --build-dir)    BUILD_DIR="${2:?}"; shift 2 ;;
        --max-sys-io-lines) MAX_SYS_IO_LINES="${2:?}"; shift 2 ;;
        --max-sys-io-inline) MAX_SYS_IO_INLINE="${2:?}"; shift 2 ;;
        --max-db-c-lines) MAX_DB_C_LINES="${2:?}"; shift 2 ;;
        --max-core-c-lines) MAX_CORE_C_LINES="${2:?}"; shift 2 ;;
        --max-t2-c-lines) MAX_T2_C_LINES="${2:?}"; shift 2 ;;
        --max-abi-symbols) MAX_ABI_SYMBOLS="${2:?}"; shift 2 ;;
        --max-core-abi-symbols) MAX_CORE_ABI_SYMBOLS="${2:?}"; shift 2 ;;
        --t2-frozen-check) T2_FROZEN_CHECK=1; shift ;;
        --update-t2-baseline) UPDATE_T2_BASELINE=1; shift ;;
        --exclude-live-db-drivers) EXCLUDE_LIVE_DB=1; shift ;;
        -h|--help)      usage; exit 0 ;;
        *)
            echo "❌ Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [ "$UPDATE_T2_BASELINE" -eq 1 ] && [ -z "$BUILD_DIR" ]; then
    echo "❌ --update-t2-baseline requires --build-dir (a Stable build with libcsilk-<module>.a)" >&2
    exit 2
fi

exec python3 - "$ROOT" "$MIN_T2_TESTS" "$MIN_GLOBAL" "$MIN_CORE" "$MIN_T2_COV" "$COVERAGE_XML" "$EXCLUDE_LIVE_DB" "$MAX_SYS_IO_LINES" "$MAX_SYS_IO_INLINE" "$MAX_DB_C_LINES" "$BUILD_DIR" "$MAX_CORE_C_LINES" "$MAX_T2_C_LINES" "$MAX_ABI_SYMBOLS" "$MAX_CORE_ABI_SYMBOLS" "$T2_FROZEN_CHECK" "$UPDATE_T2_BASELINE" <<'PYEOF'
import glob
import os
import pathlib
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

root = pathlib.Path(sys.argv[1])
min_t2_tests = int(sys.argv[2])
min_global = float(sys.argv[3])
min_core = float(sys.argv[4])
min_t2_cov = float(sys.argv[5])
coverage_xml = sys.argv[6]
exclude_live_db = int(sys.argv[7]) != 0
max_sys_io_lines = int(sys.argv[8])
max_sys_io_inline = int(sys.argv[9])
max_db_c_lines = int(sys.argv[10])
build_dir = sys.argv[11]
max_core_c_lines = int(sys.argv[12])
max_t2_c_lines = int(sys.argv[13])
max_abi_symbols = int(sys.argv[14])
max_core_abi_symbols = int(sys.argv[15])
t2_frozen_check = int(sys.argv[16]) != 0
update_t2_baseline = int(sys.argv[17]) != 0

manifest_path = root / "cmake/modules.manifest"
tests_cmake = (root / "cmake/tests.cmake").read_text()
cmakelists = (root / "CMakeLists.txt").read_text()
all_test_reg = tests_cmake + "\n" + cmakelists

modules = []
for raw in manifest_path.read_text().splitlines():
    line = raw.strip()
    if not line or line.startswith("#") or "|" not in line:
        continue
    fields = line.split("|")
    if len(fields) != 12:
        print(f"❌ Malformed manifest row: {line}", file=sys.stderr)
        sys.exit(1)
    modules.append({
        "option": fields[0],
        "target": fields[1],
        "short": fields[2],
        "pc": fields[3],
        "guard": fields[4],
        "header": fields[5],
        "sources_var": fields[6],
        "tier": fields[7],
        "ext_runtime": fields[8],
        "api_budget": int(fields[9]),
        "coupling_max": int(fields[10]),
        "test_ratio_floor": float(fields[11]),
    })

failures = 0

def fail(msg):
    global failures
    print(f"  ❌ {msg}", file=sys.stderr)
    failures += 1

def test_dir_for_short(short):
    return short

def src_prefixes_for_short(short):
    return [f"src/modules/{short}/"]

# 1. Test count & CMake registration gate
print("🔍 Checking per-tier test counts against cmake/modules.manifest ...")

core_dirs = ["core", "app", "middleware", "protocols", "security", "crypto", "reflection"]
core_test_files = []
for d in core_dirs:
    core_test_files.extend(sorted(glob.glob(str(root / f"tests/{d}/test_*.c"))))
core_test_count = len(core_test_files)
print(f"  T1 core ({', '.join(core_dirs)}): {core_test_count} test files")
if core_test_count < 100:
    fail(f"T1 core test count {core_test_count} < 100")

for m in modules:
    if m["tier"] == "core":
        continue
    tdir = test_dir_for_short(m["short"])
    files = sorted(glob.glob(str(root / f"tests/modules/{tdir}/test_*.c")))
    unregistered = []
    for f in files:
        stem = pathlib.Path(f).stem
        if stem not in all_test_reg:
            unregistered.append(stem)
    if unregistered:
        fail(f"{m['short']} ({m['tier']}): unregistered tests in cmake/tests.cmake: {unregistered}")

    cnt = len(files)
    if m["tier"] == "supported":
        status = "✔" if cnt >= min_t2_tests else "✖"
        print(f"  {status} T2 supported   {m['short']:15s}: {cnt:2d} test file(s) (min {min_t2_tests})")
        if cnt < min_t2_tests:
            fail(f"T2 module '{m['short']}' has {cnt} test file(s), minimum required is {min_t2_tests}")
    elif m["tier"] == "experimental":
        status = "✔" if cnt >= 1 else "✖"
        print(f"  {status} T3 experimental {m['short']:15s}: {cnt:2d} test file(s) (informational)")
        if cnt < 1:
            fail(f"T3 module '{m['short']}' has 0 test files")

# 2. Module metadata threshold gates (manifest columns 9-12)
print("\n🔍 Checking module metadata thresholds from cmake/modules.manifest ...")

abi_baseline = root / "cmake/abi_baseline_symbols.txt"
baseline_symbols = set()
if abi_baseline.is_file():
    for raw in abi_baseline.read_text().splitlines():
        sym = raw.strip()
        if sym and not sym.startswith("#"):
            baseline_symbols.add(sym)

abi_mark = "✔" if len(baseline_symbols) <= max_abi_symbols else "✖"
print(f"  {abi_mark} Frozen ABI baseline symbol ceiling: {len(baseline_symbols)} (budget {max_abi_symbols})")
if len(baseline_symbols) > max_abi_symbols:
    fail(f"ABI baseline has {len(baseline_symbols)} symbols > budget {max_abi_symbols}")

# Export-symbol prefixes attributable to each optional module, matched longest-prefix
# first so overlapping module prefixes resolve deterministically.
api_prefixes = {
    "db": ["csilk_db_", "csilk_stmt_", "csilk_migration_"],
    "mq": ["csilk_mq_", "csilk_wal_", "csilk_ctx_get_mq", "csilk_server_get_mq"],
    "observability": ["csilk_admin_", "csilk_otlp_", "csilk_flamegraph_", "csilk_ctx_get_span_id", "csilk_ctx_get_trace_id", "csilk_trace_middleware"],
    "middleware": ["csilk_session_", "csilk_waf_", "csilk_rate_limit", "csilk_sliding_", "csilk_circuit_breaker_", "csilk_csrf_", "csilk_auth_middleware"],
    "openapi": ["csilk_generate_openapi_", "csilk_serve_openapi", "csilk_serve_swagger_"],
}

prefix_owner = []
for mod_short, plist in api_prefixes.items():
    for p in plist:
        prefix_owner.append((len(p), p, mod_short))
prefix_owner.sort(reverse=True)

prefix_counts = {m["short"]: 0 for m in modules if m["tier"] != "core"}
for sym in baseline_symbols:
    for _, p, mod_short in prefix_owner:
        if sym.startswith(p):
            if mod_short in prefix_counts:
                prefix_counts[mod_short] += 1
            break

core_prefix_count = len(baseline_symbols) - sum(prefix_counts.values())

nm_counts = {}
nm_defined = {}
core_nm_defined = set()
core_layer_nm_counts = {}
if build_dir:
    graph_file = pathlib.Path(build_dir) / "csilk_link_graph.txt"
    nm_bin = shutil.which("nm") or "nm"
    if graph_file.is_file():
        target_info = {m["target"]: (m["short"], m["tier"]) for m in modules}
        for raw in graph_file.read_text().splitlines():
            if not raw.strip() or "|" not in raw:
                continue
            target, archive = (raw.split("|") + [""])[:2]
            info = target_info.get(target)
            arch_path = pathlib.Path(archive)
            if info and arch_path.is_file():
                short_name, tier = info
                res = subprocess.run([nm_bin, "-g", str(arch_path)], capture_output=True, text=True, check=True)
                defined = set()
                for line in res.stdout.splitlines():
                    parts = line.split()
                    if len(parts) < 2:
                        continue
                    kind, sym = parts[-2], parts[-1]
                    if kind not in ("U", "w", "v"):
                        defined.add(sym)
                # defined = all defined global symbols; nm_counts only counts baseline ones
                baseline_defined = defined & baseline_symbols
                if tier == "core":
                    core_nm_defined.update(baseline_defined)
                    core_layer_nm_counts[short_name] = len(baseline_defined)
                else:
                    nm_counts[short_name] = len(baseline_defined)
                    nm_defined[short_name] = defined

if core_layer_nm_counts:
    core_api = len(core_nm_defined)
    core_src = "nm"
else:
    core_api = core_prefix_count
    core_src = "prefix-remainder"
core_mark = "✔" if core_api <= max_core_abi_symbols else "✖"
print(f"  {core_mark} T1 core exported symbols: {core_api} (budget {max_core_abi_symbols}, {core_src})")
if core_layer_nm_counts:
    layer_summary = ", ".join(f"{k}={v}" for k, v in sorted(core_layer_nm_counts.items()))
    print(f"    ℹ T1 core per-layer (nm): {layer_summary}")
if core_api > max_core_abi_symbols:
    fail(f"T1 core exports {core_api} symbols > budget {max_core_abi_symbols}")

def loc_of(directory):
    total = 0
    for path in pathlib.Path(directory).rglob("*"):
        if path.suffix in (".c", ".h") and path.is_file():
            total += sum(1 for _ in path.open(errors="ignore"))
    return total

# Derive each module's include namespace from its manifest umbrella header with
# the ".h" suffix removed, e.g. csilk/drivers/db.h -> "csilk/drivers/db". Using
# the full path (not just the parent dir) avoids collisions between modules that
# share a directory (drivers/, protocols/, etc.) and excludes core headers.
module_namespace = {
    m["short"]: m["header"][:-2] if m["header"].endswith(".h") else m["header"]
    for m in modules if m["tier"] != "core"
}

for m in modules:
    if m["tier"] == "core":
        continue
    short = m["short"]
    sdir = f"src/modules/{short}"
    tdir = f"tests/modules/{short}"

    # test-density ratio
    src_loc = loc_of(sdir) if pathlib.Path(sdir).is_dir() else 0
    test_loc = loc_of(tdir) if pathlib.Path(tdir).is_dir() else 0
    ratio = (test_loc / src_loc) if src_loc > 0 else 0.0
    floor = m["test_ratio_floor"]
    mark = "✔" if ratio >= floor else "✖"
    print(f"  {mark} {short:14s} test/src LOC {ratio:5.2f} (floor {floor:4.2f}; "
          f"{test_loc}/{src_loc})")
    if floor > 0 and ratio < floor:
        fail(f"module '{short}' test/src LOC ratio {ratio:.2f} < floor {floor:.2f}")

    # cross-module coupling (distinct optional module namespaces included)
    ns = module_namespace[short]
    coupled = set()
    src_root = pathlib.Path(sdir)
    if src_root.is_dir():
        for path in src_root.rglob("*"):
            if path.suffix not in (".c", ".h") or not path.is_file():
                continue
            for line in path.open(errors="ignore"):
                if '#include "csilk/' not in line:
                    continue
                for other, other_ns in module_namespace.items():
                    if other != short and other_ns in line:
                        coupled.add(other)
    cmax = m["coupling_max"]
    mark = "✔" if len(coupled) <= cmax else "✖"
    print(f"  {mark} {short:14s} coupling {len(coupled)} (max {cmax}) "
          f"[{', '.join(sorted(coupled)) or 'none'}]")
    if len(coupled) > cmax:
        fail(f"module '{short}' couples to {len(coupled)} modules "
             f"({', '.join(sorted(coupled))}) > max {cmax}")

    # exported-symbol budget from the frozen ABI baseline (exact nm count when --build-dir is given)
    if short in nm_counts:
        actual_api = nm_counts[short]
        api_src = "nm"
    else:
        actual_api = prefix_counts.get(short, 0)
        api_src = "prefix"
    abudget = m["api_budget"]
    mark = "✔" if actual_api <= abudget else "✖"
    print(f"  {mark} {short:14s} exported symbols {actual_api} (budget {abudget}, {api_src})")
    if abudget > 0 and actual_api > abudget:
        fail(f"module '{short}' exports {actual_api} symbols > budget {abudget}")

    # external runtime class is declarative (enum validated by check_module_manifest.sh)
    print(f"  ℹ {short:14s} external runtime: {m['ext_runtime']}")

# 3. Structural file budgets (guard against monolithic-header/TU regressions)
print("\n🔍 Checking structural file budgets ...")
budgets = [
    ("include/csilk/core/sys_io.h", max_sys_io_lines, "lines"),
    ("include/csilk/core/sys_io.h", max_sys_io_inline, "static inline"),
    ("src/modules/db/db.c",         max_db_c_lines,   "lines"),
]
for rel, limit, metric in budgets:
    path = root / rel
    if not path.is_file():
        fail(f"budget target missing: {rel}")
        continue
    text = path.read_text(errors="ignore")
    actual = len(text.splitlines()) if metric == "lines" else text.count("static inline")
    mark = "✔" if actual <= limit else "✖"
    print(f"  {mark} {rel}: {actual} {metric} (budget {limit})")
    if actual > limit:
        fail(f"{rel} has {actual} {metric} > budget {limit}")

# Cross-module private header penetration check under src/modules/
mod_private_leaks = []
modules_root = root / "src/modules"
if modules_root.is_dir():
    for mdir in sorted(modules_root.iterdir()):
        if not mdir.is_dir() or mdir.name == "common":
            continue
        for path in sorted(mdir.rglob("*")):
            if path.suffix not in (".c", ".h") or not path.is_file():
                continue
            for idx, line in enumerate(path.open(errors="ignore"), 1):
                m_inc = re.search(r'#\s*include\s*"([^"]+)"', line)
                if not m_inc:
                    continue
                inc_path = m_inc.group(1)
                m_mod = re.search(r'(?:^|/)modules/([^/]+)/', inc_path)
                if m_mod and m_mod.group(1) not in (mdir.name, "common"):
                    mod_private_leaks.append(f"{path.relative_to(root)}:{idx}: {inc_path}")
mark = "✔" if not mod_private_leaks else "✖"
print(f"  {mark} src/modules cross-module private includes: {len(mod_private_leaks)} (budget 0)")
for leak in mod_private_leaks:
    fail(f"cross-module private header include: {leak}")

# T2 core-struct-header penetration check (only internal/module_spi.h + internal/obs_registry.h allowed)
t2_forbidden_headers = (
    "internal/ctx_internal.h",
    "internal/srv_internal.h",
    "internal/srv_impl.h",
    "internal/internal.h",
)
t2_core_struct_leaks = []
for m in modules:
    if m["tier"] != "supported":
        continue
    sdir = root / "src/modules" / m["short"]
    if not sdir.is_dir():
        continue
    for path in sorted(sdir.rglob("*")):
        if path.suffix not in (".c", ".h") or not path.is_file():
            continue
        rel_path = str(path.relative_to(root)).replace("\\", "/")
        for idx, line in enumerate(path.open(errors="ignore"), 1):
            m_inc = re.search(r'#\s*include\s*"([^"]+)"', line)
            if not m_inc:
                continue
            inc_path = m_inc.group(1)
            if any(inc_path.endswith(f) for f in t2_forbidden_headers):
                t2_core_struct_leaks.append(f"{rel_path}:{idx}: {inc_path}")
mark = "✔" if not t2_core_struct_leaks else "✖"
print(f"  {mark} T2 modules forbidden core-struct includes: {len(t2_core_struct_leaks)} (budget 0)")
for leak in t2_core_struct_leaks:
    fail(f"T2 module includes forbidden core struct header: {leak}")

# Residual T2 supported module internal/ include allowlist (empty — 0 leaks permitted)
t2_allowed_internal = {}
t2_internal_leaks = []
seen_t2_internal_files = set()
for m in modules:
    if m["tier"] != "supported":
        continue
    sdir = root / "src/modules" / m["short"]
    if not sdir.is_dir():
        continue
    for path in sorted(sdir.rglob("*")):
        if path.suffix not in (".c", ".h") or not path.is_file():
            continue
        rel_path = str(path.relative_to(root)).replace("\\", "/")
        allowed_set = t2_allowed_internal.get(rel_path, set())
        for idx, line in enumerate(path.open(errors="ignore"), 1):
            m_inc = re.search(r'#\s*include\s*"([^"]+)"', line)
            if not m_inc:
                continue
            inc_path = m_inc.group(1)
            if re.search(r'(?:^|/)internal/', inc_path):
                seen_t2_internal_files.add(rel_path)
                if inc_path not in allowed_set:
                    t2_internal_leaks.append(f"{rel_path}:{idx}: {inc_path}")
stale_allowlist = [
    f for f in sorted(t2_allowed_internal)
    if not (root / f).is_file() or f not in seen_t2_internal_files
]
mark = "✔" if (not t2_internal_leaks and not stale_allowlist) else "✖"
print(f"  {mark} T2 unallowlisted internal/ includes: {len(t2_internal_leaks)} (stale allowlist: {len(stale_allowlist)})")
for leak in t2_internal_leaks:
    fail(f"T2 module includes unallowlisted internal header: {leak}")
for stale in stale_allowlist:
    fail(f"stale t2_allowed_internal entry (missing file or no longer includes internal/): {stale}")

# T1 Core single-file LOC ceiling check
core_c_files = []
max_core_file = ("", 0)
over_core_limit = []
for cdir in ("src/base", "src/runtime", "src/http", "src/app"):
    croot = root / cdir
    if not croot.is_dir():
        continue
    for path in sorted(croot.rglob("*.c")):
        if not path.is_file():
            continue
        lines = sum(1 for _ in path.open(errors="ignore"))
        core_c_files.append((lines, str(path.relative_to(root))))
        if lines > max_core_file[1]:
            max_core_file = (str(path.relative_to(root)), lines)
        if lines > max_core_c_lines:
            over_core_limit.append((str(path.relative_to(root)), lines))
mark = "✔" if not over_core_limit else "✖"
print(f"  {mark} T1 Core .c max lines: {max_core_file[1]} ({max_core_file[0]}; "
      f"{len(core_c_files)} files, budget {max_core_c_lines})")
for rel_c, lines in over_core_limit:
    fail(f"T1 Core file {rel_c} has {lines} lines > budget {max_core_c_lines}")

# T2 Supported single-file LOC ceiling check
t2_c_files = []
max_t2_file = ("", 0)
over_t2_limit = []
for m in modules:
    if m["tier"] != "supported":
        continue
    sdir = root / "src/modules" / m["short"]
    if not sdir.is_dir():
        continue
    for path in sorted(sdir.rglob("*.c")):
        if not path.is_file():
            continue
        lines = sum(1 for _ in path.open(errors="ignore"))
        rel_c = str(path.relative_to(root)).replace("\\", "/")
        t2_c_files.append((lines, rel_c))
        if lines > max_t2_file[1]:
            max_t2_file = (rel_c, lines)
        if lines > max_t2_c_lines:
            over_t2_limit.append((rel_c, lines))
mark = "✔" if not over_t2_limit else "✖"
print(f"  {mark} T2 supported .c max lines: {max_t2_file[1]} ({max_t2_file[0]}; "
      f"{len(t2_c_files)} files, budget {max_t2_c_lines})")
for rel_c, lines in over_t2_limit:
    fail(f"T2 supported file {rel_c} has {lines} lines > budget {max_t2_c_lines}")

# Public header CSILK_INTERNAL leakage check (only types.h #define + max 2 log macros in log.h)
pub_internal_leaks = []
log_h_internal_count = 0
pub_inc_root = root / "include/csilk"
if pub_inc_root.is_dir():
    for path in sorted(pub_inc_root.rglob("*.h")):
        if not path.is_file():
            continue
        rel_path = str(path.relative_to(root)).replace("\\", "/")
        for idx, line in enumerate(path.open(errors="ignore"), 1):
            if not re.search(r"\bCSILK_INTERNAL\b", line):
                continue
            if rel_path == "include/csilk/core/types.h" and re.match(
                r"\s*#\s*define\s+CSILK_INTERNAL\b", line
            ):
                continue
            if rel_path == "include/csilk/core/log.h":
                log_h_internal_count += 1
                if log_h_internal_count > 2:
                    pub_internal_leaks.append(f"{rel_path}:{idx}: exceeds max 2 log decls")
            else:
                pub_internal_leaks.append(f"{rel_path}:{idx}: {line.strip()}")
mark = "✔" if not pub_internal_leaks else "✖"
print(
    f"  {mark} Public headers non-log CSILK_INTERNAL leaks: {len(pub_internal_leaks)} "
    f"(budget 0; log.h={log_h_internal_count}/2)"
)
for leak in pub_internal_leaks:
    fail(f"public header exposes CSILK_INTERNAL: {leak}")

# Base / runtime / src/internal HTTP protocol header boundary check (forbid llhttp/nghttp2)
http_proto_leaks = []
for bdir in ("src/base", "src/runtime", "src/internal"):
    broot = root / bdir
    if not broot.is_dir():
        continue
    for path in sorted(broot.rglob("*")):
        if path.suffix not in (".c", ".h") or not path.is_file():
            continue
        rel_path = str(path.relative_to(root)).replace("\\", "/")
        for idx, line in enumerate(path.open(errors="ignore"), 1):
            m_inc = re.search(r'#\s*include\s*[<"]([^>"]+)[>"]', line)
            if not m_inc:
                continue
            inc_path = m_inc.group(1)
            if inc_path == "llhttp.h" or inc_path.startswith("nghttp2/"):
                http_proto_leaks.append(f"{rel_path}:{idx}: {inc_path}")
mark = "✔" if not http_proto_leaks else "✖"
print(f"  {mark} Base/runtime/internal llhttp+nghttp2 includes: {len(http_proto_leaks)} (budget 0)")
for leak in http_proto_leaks:
    fail(f"lower layer includes HTTP protocol header: {leak}")

# Base layer must not see request-context / server internals (csilk_ctx_s,
# csilk_server_s layouts).  Context-aware wrappers belong in src/http/.
base_ctx_leaks = []
_base_forbidden = ("internal/ctx_internal.h", "internal/srv_internal.h", "internal/srv_impl.h",
                   "csilk/core/server/server.h")
for path in sorted((root / "src/base").rglob("*")):
    if path.suffix not in (".c", ".h") or not path.is_file():
        continue
    rel_path = str(path.relative_to(root)).replace("\\", "/")
    for idx, line in enumerate(path.open(errors="ignore"), 1):
        m_inc = re.search(r'#\s*include\s*[<"]([^>"]+)[>"]', line)
        if m_inc and m_inc.group(1) in _base_forbidden:
            base_ctx_leaks.append(f"{rel_path}:{idx}: {m_inc.group(1)}")
mark = "✔" if not base_ctx_leaks else "✖"
print(f"  {mark} Base ctx/server internal includes: {len(base_ctx_leaks)} (budget 0)")
for leak in base_ctx_leaks:
    fail(f"base layer includes ctx/server internals: {leak}")

# contrib/ package lifecycle metadata (Owner / Tier / Review-By)
import datetime
_contrib_tiers = {"active", "maintenance", "experimental", "deprecated"}
_today = datetime.date.today()
contrib_root = root / "contrib"
if contrib_root.is_dir():
    print("\n🔍 Checking contrib/ package metadata ...")
    for pkg_dir in sorted(p for p in contrib_root.iterdir() if p.is_dir()):
        readme = pkg_dir / "README.md"
        name = pkg_dir.name
        if not readme.is_file():
            fail(f"contrib/{name}: missing README.md with csilk-contrib-meta block")
            continue
        m_meta = re.search(r"<!--\s*csilk-contrib-meta(.*?)-->", readme.read_text(errors="ignore"), re.S)
        if not m_meta:
            fail(f"contrib/{name}: README.md lacks <!-- csilk-contrib-meta ... --> block")
            continue
        fields = dict(
            (k.strip().lower(), v.strip())
            for k, v in (ln.split(":", 1) for ln in m_meta.group(1).splitlines() if ":" in ln)
        )
        owner, tier, review = fields.get("owner", ""), fields.get("tier", ""), fields.get("review-by", "")
        problems = []
        if not owner:
            problems.append("no Owner")
        if tier not in _contrib_tiers:
            problems.append(f"unknown Tier '{tier}'")
        try:
            review_date = datetime.date.fromisoformat(review)
            if review_date < _today:
                problems.append(f"Review-By {review} has passed")
        except ValueError:
            problems.append(f"invalid Review-By '{review}'")
        mark = "✔" if not problems else "✖"
        print(f"  {mark} contrib/{name:12s} tier={tier or '?':13s} owner={owner or '?'} review-by={review or '?'}")
        for prob in problems:
            fail(f"contrib/{name}: {prob}")

# T2 frozen-symbol gate (SOVERSION 4 convergence ratchet).
# Every csilk_* symbol a T2 module archive defines must already appear in
# cmake/abi_t2/<short>_frozen_symbols.txt. New symbols fail unless the baseline
# is deliberately regenerated via --update-t2-baseline and committed.
t2_frozen_root = root / "cmake" / "abi_t2"
# Environment-conditional exports listed in cmake/abi_variant_symbols.txt are
# exempt from BOTH directions of the T2 frozen check: e.g. the PostgreSQL
# driver symbols exist only when libpq is found at configure time (CI
# installs libpq-dev, most dev machines do not), so their absence/presence
# must not count as new or removed exports.
variant_file = root / "cmake" / "abi_variant_symbols.txt"
variant_exempt = set()
if variant_file.is_file():
    for _raw in variant_file.read_text(errors="ignore").splitlines():
        _sym = _raw.strip()
        if _sym and not _sym.startswith("#"):
            variant_exempt.add(_sym)
if update_t2_baseline:
    print("\n🔍 Regenerating T2 frozen-symbol baselines from build output ...")
    if not nm_defined:
        fail("--update-t2-baseline needs a usable --build-dir (no module archives found via csilk_link_graph.txt)")
    for m in modules:
        if m["tier"] != "supported":
            continue
        short = m["short"]
        out_path = t2_frozen_root / f"{short}_frozen_symbols.txt"
        symbols = sorted(s for s in nm_defined.get(short, set()) if s.startswith("csilk_") and s not in variant_exempt)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        with out_path.open("w") as fh:
            fh.write(f"# Frozen exported-symbol baseline for the {short} T2 module (SOVERSION 4 convergence).\n")
            fh.write(f"# Source: nm -g on build/libcsilk-{short}.a (CMake target csilk_{short}).\n")
            fh.write("# Any NEW csilk_* exported symbol not in this list fails check_tier_gates.sh --t2-frozen-check.\n")
            fh.write("# To regenerate after an intentional API addition, run the gate with --update-t2-baseline and commit the diff.\n")
            fh.write("#\n")
            for sym in symbols:
                fh.write(f"{sym}\n")
        print(f"  ✔ Wrote {out_path.relative_to(root)} ({len(symbols)} symbols)")
    sys.exit(1 if failures else 0)

if t2_frozen_check:
    print("\n🔍 Checking T2 frozen-symbol baselines (cmake/abi_t2/) ...")
    if not nm_defined:
        fail("--t2-frozen-check needs a usable --build-dir (no module archives found via csilk_link_graph.txt)")
    for m in modules:
        if m["tier"] != "supported":
            continue
        short = m["short"]
        frozen_path = t2_frozen_root / f"{short}_frozen_symbols.txt"
        if not frozen_path.is_file():
            fail(f"T2 module '{short}': missing frozen baseline {frozen_path.relative_to(root)}")
            continue
        frozen = set()
        for raw in frozen_path.read_text(errors="ignore").splitlines():
            sym = raw.strip()
            if sym and not sym.startswith("#"):
                frozen.add(sym)
        actual = {s for s in nm_defined.get(short, set()) if s.startswith("csilk_")}
        new_syms = sorted((actual - frozen) - variant_exempt)
        removed_syms = sorted((frozen - actual) - variant_exempt)
        if new_syms:
            fail(f"T2 module '{short}' exports {len(new_syms)} symbol(s) not in "
                 f"{frozen_path.name}: {', '.join(new_syms)} "
                 f"(intentional? regenerate with --update-t2-baseline and commit the diff)")
        if removed_syms:
            fail(f"T2 module '{short}' has {len(removed_syms)} frozen symbol(s) no longer "
                 f"exported: {', '.join(removed_syms)} "
                 f"(intentional removal? regenerate with --update-t2-baseline and commit the diff)")
        mark = "✔" if not (new_syms or removed_syms) else "✖"
        detail = ", ".join(removed_syms) if removed_syms else "none"
        print(f"  {mark} T2 {short:14s} frozen symbols: {len(frozen)} (actual {len(actual)}; removed-but-still-listed: {detail})")

# 4. Optional Cobertura XML coverage gate
if coverage_xml:
    xml_path = pathlib.Path(coverage_xml)
    if not xml_path.is_file():
        print(f"❌ Coverage XML not found: {xml_path}", file=sys.stderr)
        sys.exit(1)

    print(f"\n🔍 Checking per-tier line coverage gates from {xml_path} ...")
    canonical_excludes = {
        "src/modules/observability/flamegraph.c",
        "src/modules/db/redis_storage.c",
    }
    live_db_excludes = {
        "src/modules/db/postgres.c",
        "src/modules/db/mysql.c",
        "src/modules/db/mysql_async.c",
        "src/modules/db/redis.c",
        "src/modules/db/mongodb.c",
    }

    tree = ET.parse(xml_path)
    xml_root = tree.getroot()

    # Aggregate line hits per source file path (normalized relative to repo root)
    file_lines = {}
    for cls in xml_root.findall(".//class"):
        fname = cls.attrib.get("filename", "").replace("\\", "/")
        if not fname.startswith("src/"):
            idx = fname.find("src/")
            if idx >= 0:
                fname = fname[idx:]
            else:
                continue
        if fname in canonical_excludes:
            continue
        if exclude_live_db and fname in live_db_excludes:
            continue
        lines_map = file_lines.setdefault(fname, {})
        for ln in cls.findall("./lines/line"):
            num = int(ln.attrib["number"])
            hits = int(ln.attrib.get("hits", "0"))
            lines_map[num] = max(lines_map.get(num, 0), hits)

    def calc_cov(prefixes):
        total = 0
        covered = 0
        matched_files = 0
        for fname, lmap in file_lines.items():
            if any(fname.startswith(p) for p in prefixes):
                matched_files += 1
                total += len(lmap)
                covered += sum(1 for h in lmap.values() if h > 0)
        pct = (100.0 * covered / total) if total > 0 else 0.0
        return pct, covered, total, matched_files

    g_pct, g_cov, g_tot, g_files = calc_cov(["src/"])
    print(f"  Global src/        : {g_pct:6.2f}% ({g_cov}/{g_tot} lines across {g_files} files, gate >= {min_global:.0f}%)")
    if g_tot == 0 or g_pct < min_global:
        fail(f"Global src/ line coverage {g_pct:.2f}% < {min_global:.0f}%")

    c_prefixes = ["src/base/", "src/runtime/", "src/http/", "src/app/"]
    c_pct, c_cov, c_tot, c_files = calc_cov(c_prefixes)
    print(f"  T1 Core            : {c_pct:6.2f}% ({c_cov}/{c_tot} lines across {c_files} files, gate >= {min_core:.0f}%)")
    if c_tot == 0 or c_pct < min_core:
        fail(f"T1 Core line coverage {c_pct:.2f}% < {min_core:.0f}%")

    for m in modules:
        if m["tier"] != "supported":
            continue
        prefixes = src_prefixes_for_short(m["short"])
        m_pct, m_cov, m_tot, m_files = calc_cov(prefixes)
        mark = "✔" if (m_tot > 0 and m_pct >= min_t2_cov) else "✖"
        print(f"  {mark} T2 {m['short']:14s}: {m_pct:6.2f}% ({m_cov}/{m_tot} lines, {m_files} files, gate >= {min_t2_cov:.0f}%)")
        if m_tot == 0:
            fail(f"T2 module '{m['short']}' has 0 instrumented lines in {xml_path}")
        elif m_pct < min_t2_cov:
            fail(f"T2 module '{m['short']}' line coverage {m_pct:.2f}% < {min_t2_cov:.0f}%")

if failures > 0:
    print(f"\n❌ Tier gate check FAILED with {failures} problem(s).", file=sys.stderr)
    sys.exit(1)

print("\n✅ All tier gates PASSED.")
PYEOF
