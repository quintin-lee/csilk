# SOVERSION 5 Consolidation Design

Execution plan for the SOVERSION 4 → 5 major convergence. Inputs: the SOVERSION 5
removal list in [gates.md](gates.md). Target: public export count 616 → ~500, T2
budgets re-measured, one canonical naming per API concept.

**Status: design only. Nothing here executes while SOVERSION is 4.**

## 1. Branch & cycle strategy

1. Cut `release/sv5` from master after the 1.5.x freeze; 1.5.x receives no API
   removals (frozen gate stays green).
2. Execute candidates in the order below; each candidate is one PR-shaped unit
   with its own baseline regeneration.
3. After all candidates land: `cmake/options.cmake` version bump to `2.0.0` via
   `scripts/tag-release.sh`, SOVERSION 4 → 5, regenerate both baselines, tighten
   `cmake/modules.manifest` budgets to the new measured values, write CHANGELOG
   entry.

## 2. Execution order (gate-safe)

The frozen T2 gate is bidirectional, so the order is mandatory:

1. **Code first** (per candidate): remove/rename implementations and public
   headers; update all in-tree callers (`src/`, `tests/`, `examples/`,
   `python/` ctypes names).
2. **`check_tier_gates.sh --update-t2-baseline`** for each touched T2 module —
   do this before the CI lint job can see the new export set.
3. **`check_abi_compatibility.sh --update-baseline`** for the umbrella lib.
4. **Manifest ratchet**: only *after* symbols are gone may `api_budget` drop and
   `test_ratio_floor` rise (new floors must be ≤ new measured ratios, strict).
5. **Python ABI parity**: `tests/core/test_python_abi.c` + `test_abi_layout.py`
   with `CSILK_REQUIRE_ABI_PROBE=1` must pass for every renamed public symbol.
6. Both variants: Core-Only + Stable build, full `ctest`, 6 core fuzzers for
   30 s each.

## 3. Candidates

### C1 — remove `@deprecated` marks (already marked, zero in-tree callers)

- `csilk_respond_jsonrpc_result` / `csilk_respond_jsonrpc_error`
  (`include/csilk/core/ctx/response.h`, impl `src/http/ctx/response.c`).
  Migration path: `csilk_mcp_jsonrpc_*` (contrib/mcp) or `csilk_json_*` +
  `csilk_respond_ok`. Update `tests/core/test_response_envelope.c` and
  `tests/app/test_jsonrpc_frames.c` to the mcp helper (or a local JSON-RPC
  fixture in the test) so the behavior is still covered by tests even after
  removal.
- Root shim `include/csilk/csilk.h` (one-line forward to `csilk/csilk.h`). Grep
  callers across `examples/` and `python/` first; the shim itself is kept
  available as an *internal* header only if the install package test still
  references it — verify `tests/cmake/test_package.cmake`.
- Net: −2 exports, −1 file.

### C2 — session family consolidation (`libcsilk-middleware`, 44 → ~30)

Current state: ~22 of 44 exports are session-related, split across two
generations of the API:

| Legacy generation | Consolidated target |
|---|---|
| `csilk_session_init`, `csilk_session_new`, `csilk_session_free` … | single `csilk_session_t* csilk_session_new(const csilk_session_opts_t*)` |
| `csilk_session_store_new` (3 variants) | `csilk_session_t` owns its TTL store; drop standalone store exports |
| `csilk_session_set_bind`, `csilk_session_set_*` | `csilk_session_use(c, sess)` middleware entry + `csilk_session_opts_t { ttl, max_entries, cookie_name, secure }` |
| `csilk_session_get`, `csilk_session_set` | keep, they are the stable read/write pair |

Design rules: one handle, one opts struct, one middleware entry point; everything
else either merged into those three or removed. `session_store` semantics (heap
TTL table, `atexit` cleanup) stay — they just stop being a public surface.

### C3 — ctx accessor prefix unification (`libcsilk-http`, 181 → ~120)

63 accessor exports mix four prefixes for one concept (request context
read/write). Rename the bare families to the ctx-prefixed form:

- `csilk_get_<x>` (36) → `csilk_ctx_get_<x>` — includes `get_body*`, `get_header*`,
  `get_param*`, `get_cookie`, `get_method`, `get_path*`, `get_query*`,
  `get_response*` (6), `get_status`, `get_string`, handler/ws accessors.
- `csilk_set_<x>` (14) → `csilk_ctx_set_<x>` — includes `set_cookie*`, `set_header`,
  `set_response_body*` (3), `set_status`, `set_string`, `set_on_ws_*`,
  `set_file_response`, `set_request_*`.
- **Collision audit (done for sv5 planning):** the existing
  `csilk_ctx_get_*`/`csilk_ctx_set_*` families (7+6: handler_path, handler_perm_*,
  loop, request_seq, server, storage_driver, async, cipher_driver, crypto_driver,
  sse, websocket) share **no name** with the 50 renames. `csilk_set_ex`
  (deferred-cleanup, `csilk_set_ex(c, key, ptr, destructor)`) →
  `csilk_ctx_set_ex`; it is the arena-RAII pattern referenced in AGENTS.md, so
  AGENTS.md + CONTRIBUTING.md examples must be updated in the same commit.
- Keep `csilk_server_get_*`/`server_set_*` (12+4) untouched — they are
  server-lifecycle, not request context.
- Keep `csilk_swar_*`, `csilk_view_*`, `csilk_str_view*` untouched.
- Net: −50 bare-prefix exports replaced by 50 ctx-prefixed ones (count-neutral
  for the library, but the *budget* counts exports per concept: the point is
  one canonical prefix; the api_budget gate stays, the export list shrinks only
  where C1/C2 removed symbols).

### C4 — crypto surface decision

Evidence: `csilk_cipher_driver_t` VFT + `csilk_server_set_cipher_driver` /
`csilk_ctx_set_cipher_driver` have **zero in-tree consumers outside
`src/base/crypto`** (the default driver is `csilk_default_cipher_driver` in
`cipher_openssl.c`, dispatch in `cipher_dispatch.c`). Two options:

- **Option A (recommended):** keep the VFT as the single dispatch path; make
  the standalone `include/csilk/crypto/cipher.h` functions route through it
  (they already fall back to the default driver, so this is internal-only
  refactoring + doc unification). No export changes.
- **Option B:** drop the VFT, keep the standalone OpenSSL-only API; delete
  `cipher_dispatch.c`, `csilk_server_set_cipher_driver`,
  `csilk_ctx_set_cipher_driver` (−3 exports). Embedding users lose BearSSL/HSM
  pluggability — this is a product decision, owner to confirm at sv5 planning.

### C5 — remove `CSILK_BUILD_FULL` alias handling (DONE at SOVERSION 4)

Deleted the `if(DEFINED CSILK_BUILD_FULL)` block from `cmake/options.cmake`.
This is a build-system-only change: no ABI impact, no exported-symbol change.
Use `CSILK_BUILD_STABLE=ON` directly instead.

## 4. Budget targets (manifest, tightened in step 4)

| Module | Current | sv5 target | Driver |
|---|---|---|---|
| `libcsilk-middleware` | 44 | ~30 | C2 |
| `libcsilk-http` | 181 | ~179 (C1 removes 2) | C1 (+ C3 is count-neutral) |
| `libcsilk-db` | 64 | unchanged (no candidate) | — |
| T1 json family | 64 decls | 64 (frozen, canonical 4 families) | gates.md rule |

New test floors: re-measure after removals, pin one step *below* measured
ratios (same rule that produced `mq` 0.47).

## 5. New-API rule (ratchet input)

From sv5 onward, every new public `csilk_*` export must carry either
`@deprecated SOVERSION N` or a one-line convergence note in its doxygen block
(gates.md "New-API rule"). Review enforces it; the ABI gate cannot detect the
absence mechanically.

## 6. Exit checklist

- [ ] `ldd build_core/libcsilk.so | grep -qiE "sqlite|curl"` still non-zero
- [ ] `check_abi_compatibility.sh` green on regenerated baseline
- [ ] `check_tier_gates.sh --t2-frozen-check` green on regenerated T2 baselines
- [ ] `check_module_manifest.sh` green with ratcheted budgets
- [ ] `test_python_abi` + `CSILK_REQUIRE_ABI_PROBE=1 test_abi_layout.py` green
- [ ] both variants full `ctest` green; 6 core fuzzers clean at 30 s
- [ ] CHANGELOG.md + CHANGELOG.zh-CN.md sv5 entry lists every removed/renamed
      symbol with its migration path
- [ ] `tag-release.sh 2.0.0` + `check_version_sync.sh --expected 2.0.0`
