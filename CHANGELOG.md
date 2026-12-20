# Changelog

Changes since public release `22b329b`.

## Added

### Universal Allocator & Code Layout (all programs / Factorio 1.1, 2.0, 2.1+)
- **ELF `.symtab` enclosing-function grouping (`sym_fn`, `FA_SYM=1`, default on):** Zero-`malloc` `mmap` parser for `.symtab` that groups allocations by `(size_class, enclosing_function_start)` instead of 256-byte PC buckets, automatically falling back to `FA_PC_SHIFT=8` on stripped binaries.
- **Optional semantic categorization (`FA_SYM_CAT=0`) and hot/cold address-space tiering (`FA_TIER=0..3`):** Cross-function Factorio entity grouping and cold-tier placement behind opt-in flags.
- **Huge-page code & read-only data remapping (`FA_HUGE_TEXT=0/1/2`, default `0`):** Uses `AT_PHDR` to copy-remap executable `.text` (`=1`) or `.text + .rodata + .data.rel.ro` (`=2`) onto anonymous `2 MiB` THP pages via `MADV_HUGEPAGE` + `MADV_COLLAPSE`. Works on both non-PIE (Factorio 1.1) and PIE (Factorio 2.0/2.1) binaries without requiring 2 MiB file alignment.
- **Deterministic BuildID fallback (`nobid-<entry>-<size>`):** Synthesizes a binary fingerprint when an ELF has no `NT_GNU_BUILD_ID` (such as Factorio 1.1) and enforces strict non-empty BuildID matching on `FA_PGSP_REPLAY`, preventing cross-binary profile collisions.

### Profile-Guided Deterministic Slot Placement (`PGSP` v2, opt-in)
- **Pass-1 recorder (`FA_PGSP_RECORD`, BuildID-gated to Factorio 2.1.28):** Uses a **two-pass primary-then-children** collector inside `EntityOrderList::update`, `ControlBehaviorManager::update`, and `TransportLineManager::update` (`FA_PGSP_START`, `FA_PGSP_END`, `FA_PGSP_STRIDE`, `FA_PGSP_CHILDREN=1`):
  - Pass 1 records primary active entity and `TransportLine` traversal orders without cross-entity interference.
  - Pass 2 records owned subobjects and passive targets (`Inserter`: `energySource`, `controlBehavior`, `dropTarget`, `pickupTarget`, `dropTransportLine`; `AssemblingMachine`/`Furnace`: `energySource`, input/output inventories, `dropTarget`, `FluidBoxes` + array; `Lab`: `energySource`, `sciencePackProgress`, input inventory; `Radar`/`AsteroidCollector`: `energySource`, `cb`; `ControlBehavior`: `CircuitNetwork` + signals; `TransportLine`: `CompactDeque` item buffer, input/output splitters, passive neighbor lines).
  - Frequency-tiered packing orders slots as hot (`hits >= max_hits/2`), then warm (`1..hot_thresh-1`), then cold (`0`).
- **Pass-2 replay (`FA_PGSP_REPLAY`):** **Pure `LD_PRELOAD` with zero binary patching.** Pre-sizes matched arenas and places objects deterministically into their profiled slots during save load.

### Prefetch Accelerators (Factorio 2.1.28 BuildID- & prologue-gated, opt-in)
- **`FA_CB_OPT=0/1/2/3` (`FA_CB_BATCH`, `FA_CB_D1..D4`):** Batched 3-stage AMAC prefetch pipeline for `ControlBehaviorManager::update` with a lock-free 128-entry `cb_vt_cache`, `prefetchnta` on streaming behavior bodies (`=2`), and branchless `prefetcht0` on shared `CircuitNetwork` pointers.
- **`FA_EOL_OPT=0/1/2` (`FA_EOL_MASK`):** ABI-safe inner-loop prefetch bridge(s) for `EntityOrderList::update`. Curated default `FA_EOL_MASK=0x01` enables `Inserter` only (3-step entity + `energySource +0x00/+0x40` + `controlBehavior` + pickup/drop target prefetching). Additional bridges (`AssemblingMachine`, `Furnace`, `Lab`, `Asteroid`, `Projectile`) remain selectable via `FA_EOL_MASK`.
- **`FA_TL_OPT=0/1`:** Experimental `TransportLineManager::update` prefetch bridge (off by default).

## Changed & Fixed
- **Zero-warning build:** Replaced `strncpy` on `PgspFileHeader.build_id` with bounded `memcpy`; builds cleanly under `-Wall -Wextra -Werror`.
- **Documentation & defaults:** Removed stale benchmark tables from `README.md`, moved extended benchmark data to `BENCHMARKS.md`, documented all new flags and PGSP v2 two-pass usage, and aligned the documented `FA_ALLOW_8B` default (`0`) and virtual pool size (`128 GiB`).
- **Universal fallback safety:** Factorio 2.1.28 hooks remain off (`on=0`) on Factorio 1.1, other Factorio versions, and non-Factorio programs (`gcc`, `z3`, `python3`, etc.) even when opt-in flags are set.

---

## Optimization Progression & Internal Experiments

Internal config names used during development:
- `glibc`: stock system `glibc` (no `LD_PRELOAD`)
- `mimalloc`: `libmimalloc.so` 3.7 with `6 × 1 GiB` huge pages and `MIMALLOC_PURGE_DELAY=-1`
- `falloc_public`: public release `22b329b`
- `fa_pcshift`: `FA_SYM=0` (legacy 256 B PC-shift bucketing)
- `fa_symfn` / `base`: default `FA_SYM=1` (zero hooks)
- `fa_symfn_ht`: `base` + `FA_HUGE_TEXT=1` (Factorio 1.1)
- `code_opt`: `base` + `FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_EOL_OPT=1` (no PGSP)
- `pgsp2` / `v2_all`: single-pass PGSP v2 (with `Inserter` + `Radar` + `AsteroidCollector` bridges in `v2_all`)
- `pgsp_r3` / `r3_all`: two-pass PGSP v2 with expanded child-pointer chasing (curated `FA_EOL_MASK=0x01`, `Inserter` only)
- `r3_all_2k`: `r3_all` using a 2,000-tick PGSP v2 profile (`FA_PGSP_START=50 FA_PGSP_END=2050 FA_PGSP_STRIDE=10`)

### What Won
- **Two-pass PGSP v2 + expanded child-pointer chasing (`pgsp_r3` / `r3_all`):** Largest single gain after HugeTLB. Splitting primary-list recording from child-pointer chasing lifted pure `LD_PRELOAD` replay from `+3.0%–5.0%` (`pgsp2`) to `+5.3%–8.1%` (`pgsp_r3`) over `base` on Factorio 2.1.28, cutting `Lab` time by `-30.1%`, `AssemblingMachine` by `-18.3%`, and `Furnace` by `-5.7%`.
- **`FA_HUGE_TEXT=1/2`:** Cut `iTLB-load-misses:u` by `-52%` to `-66%` on PIE Factorio 2.1.28 and added `+0.36%` to `+0.45%` on non-PIE Factorio 1.1.
- **`FA_CB_OPT=2` + branchless Stage 2:** Cut `controlBehaviorUpdate` latency while avoiding branch-mispredict spikes.
- **`FA_EOL_OPT=1` (`Inserter`, `FA_EOL_MASK=0x01`):** Consistently improved `Inserter` update time on top of PGSP-packed layouts.

### Pruned / Rejected Experiments
- **`FA_PGSP_COLD_TIER=1`:** Slight regression (`-0.27%`); sleeping/unranked entities are still occasionally woken or read as targets.
- **`FA_CB_D4=2` (conditional Stage 3 signal prefetch):** Added `+34M` branch mispredicts; replaced by `FA_CB_D4=0` + branchless Stage 2.
- **`FA_EOL_OPT=2` (`prefetchnta` on `Inserter` bodies):** Slower than `FA_EOL_OPT=1` (`prefetcht0`).
- **`Radar` & `AsteroidCollector` EOL bridges:** Slight regressions (compute / spatial-scan bound); removed.
- **`AssemblingMachine`, `Furnace`, `Lab` EOL bridges & `FA_TL_OPT=1`:** Slightly regressed once PGSP v2 packed entities and child pointers sequentially (`FA_TL_OPT=1` added `+2.89%` on `transportLinesUpdate`); excluded from the default mask.
- **Disabling SMT (`taskset` physical cores only):** Regressed `-2.0%` to `-2.3%` on Zen 3; SMT effectively hides DRAM latency.
