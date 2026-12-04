# SOVERSION 5 — ABI Baseline Preview (theoretical)

**Status: pre-build theoretical preview — not regenerated from actual build output.**

This shows what `cmake/abi_baseline_symbols.txt` and
`cmake/abi_t2/middleware_frozen_symbols.txt` will look like after stage C
execution (C1 jsonrpc removal, C2 session consolidation, B2 ctx prefix
unification, B3 crypto decision pending).

Actual regeneration must happen **after** code changes are built, via:
```
scripts/check_tier_gates.sh --update-t2-baseline --build-dir <stable-build>
scripts/check_abi_compatibility.sh --update-baseline <lib>
```

---

## 1. Main ABI baseline (`cmake/abi_baseline_symbols.txt`)

Current: **615 symbols**

### Removed by C1 (jsonrpc, already `@deprecated`)
- `csilk_respond_jsonrpc_error`
- `csilk_respond_jsonrpc_result`

### Removed by C1 (root shim)
- No symbol — `include/csilk/csilk.h` is a header-only forwarder, no exports.

### Removed/Renamed by C2 (session consolidation)

| Current symbol | Fate | Replacement |
|---|---|---|
| `csilk_session_init` | removed | merged into `csilk_session_new` |
| `csilk_session_init_server` | removed | merged into `csilk_session_new` |
| `csilk_session_start` | removed | merged into `csilk_session_new` |
| `csilk_session_destroy` | removed | `csilk_session_free` |
| `csilk_session_get_ex` | removed | merged into `csilk_session_get` |
| `csilk_session_set_bind_client` | removed | merged into `csilk_session_opts_t.bind_client` |
| `csilk_session_set_ex` | removed | merged into `csilk_session_set` |
| `csilk_session_set_len` | removed | merged into `csilk_session_set` |
| `csilk_session_set_max` | removed | merged into `csilk_session_opts_t.max_entries` |

### Added by C2
- `csilk_session_new`
- `csilk_session_free`

### Renamed by C2 (ctx accessor prefix unification — count-neutral)

All 50 bare `csilk_get_*`/`csilk_set_*` → `csilk_ctx_get_*`/`csilk_ctx_set_*`
(see `sv5-mapping.md` B2 for full mapping). These are **name changes only**;
the symbol count stays the same but the baseline entries must be updated.

### Pending by B3 (crypto surface)
- Option A: 0 changes
- Option B: remove `csilk_ctx_set_cipher_driver`, `csilk_server_set_cipher_driver` (−2)

### Estimated post-SOV5 main baseline
| Scenario | Estimated count |
|----------|-----------------|
| B3 Option A | 615 − 2 (jsonrpc) − 9 (session removed) + 2 (session new/free) = **610** |
| B3 Option B | **608** |

*(B2 renames are count-neutral; only names change.)*

---

## 2. T2 middleware frozen baseline (`cmake/abi_t2/middleware_frozen_symbols.txt`)

Current: **49 symbols**

### Removed by C2 (session consolidation)

The middleware frozen baseline currently lists 13 session-related symbols.
After C2, the following are removed:

| Removed | Reason |
|---------|--------|
| `csilk_session_init` | merged into `csilk_session_new` |
| `csilk_session_init_server` | merged into `csilk_session_new` |
| `csilk_session_start` | merged into `csilk_session_new` |
| `csilk_session_destroy` | → `csilk_session_free` |
| `csilk_session_get_ex` | merged into `csilk_session_get` |
| `csilk_session_set_bind_client` | → `csilk_session_opts_t.bind_client` |
| `csilk_session_set_ex` | merged into `csilk_session_set` |
| `csilk_session_set_len` | merged into `csilk_session_set` |
| `csilk_session_set_max` | → `csilk_session_opts_t.max_entries` |

### Added by C2
- `csilk_session_new`
- `csilk_session_free`

### Kept (store layer untouched)
`csilk_session_store_*` (7 symbols), `csilk_session_set`, `csilk_session_get`,
`csilk_session_get_id` — all retained.

### Estimated post-SOV5 middleware frozen baseline
| Scenario | Estimated count |
|----------|-----------------|
| After C2 | 49 − 9 removed + 2 added = **42** |

---

## 3. Regeneration commands (run after code changes, stage C5)

```bash
# From a CSILK_BUILD_STABLE=ON build dir (e.g. build_full):
scripts/check_tier_gates.sh --update-t2-baseline --build-dir build_full
scripts/check_abi_compatibility.sh --update-baseline build_full/libcsilk.so

# Then verify:
scripts/check_tier_gates.sh --build-dir build_full --t2-frozen-check
scripts/check_abi_compatibility.sh build_full/libcsilk.so
scripts/check_module_manifest.sh
```

---

## 4. Manifest ratchet (stage C5)

After baselines are regenerated, tighten `cmake/modules.manifest`:

| Module | Current budget | Current floor | SOV5 target | Rule |
|--------|---------------|---------------|-------------|------|
| middleware | 44 | 0.72 | ~30 / floor ↑ | api_budget ↓, test_ratio_floor ↑ |
| http | 181 | n/a | ~179 (jsonrpc −2) | api_budget ↓ |

`test_ratio_floor` only moves up, `api_budget` only moves down
(see `scripts/check_module_manifest.sh` enforcement).
