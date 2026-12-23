# Changelog

Changes since public release `22b329b`.

## Transport line prefetching

The [TL detour](PREFETCHING.md#transport-line-workers) remains opt-in with `FA_TL_OPT=0` and `FA_TL_BATCH=1` by default. Write hints and child hints are separate opt-ins. The [mode 1 report](BENCHMARKS.md#mode-1-before-tl-worker-specialization) predates these changes. The [interleaved TL comparison](BENCHMARKS.md#interleaved-tl-comparison) covers all four detour modes with the batch cap set to 8.

- `d1c6186` and `7898ae0` specialized the workers, bypassed calibration in mode 3 and removed duplicate tail hints.
- `a496660` added mode 4 for batching without hints, plus a single `[FA TL]` exit summary under `FA_STATS=1`.
- `241e65a` tapered group claims, restricted cross-group hints to owned groups, skipped context and iterator writes for empty groups and shared the CPU-gated write hint with CB.
- `49572cd` bounded calibration retries at 16, excluded same-arena neighbors and ranked child fields by score. PGSP and Scout retain their original ordering.
- `18a2828` added rolling lookahead in modes 1 and 2, staged up to two child hints and replaced the variable body loop with fixed bursts. A callback can change a later link without moving the live iterator, so deeper windows validate saved links before reuse.
- `110312f` reserves TL writes for modes 1 and 3. Mode 2 keeps NTA body reads even if `FA_TL_PREFETCHW=1`. `6b0248f` clamps D1 to 2–4 and D2 to 1–D1. Equal distances use the slot just populated by the body stage.
- `f896829` adds a T0 hint when the list node lies beyond the body burst, including on unaligned allocations. `903cddd` follows verified links during seeding and steady traversal without consulting the allocator bitmap. Child fields on another page still require a live-page check.
- `ed41248` and `a8a9118` accumulate line and resync counts per group in modes 3 and 4. With diagnostics off, both modes select workers without per-line counter updates.

All 44 quick tests and 19 Python tests passed. Targeted checks passed under GCC, Clang and UBSan. At `ed41248-dirty`, all 112 candidate runs matched the native checksum on the same host and save. With diagnostics enabled, all seven configurations increased mean TL time on both CPUs. One-ahead write hints reduced the batch-only penalty, but TL time still rose 1.55% on Ryzen and 0.88% on Intel versus native. The [next comparison](BENCHMARKS.md#next-comparison) isolates batch size with diagnostics off.

## Control behavior prefetching (2026-12-23)

`FA_CB_OPT` remains off by default. With `FA_CB_OPT=2`, the batch size stays at 64 and the lookahead distances stay at `16/10/4`. The [state write hint](PREFETCHING.md#mode-2-prefetch-hints) defaults to on where supported. Set `FA_CB_PREFETCHW=0` for full NTA reads. With `FA_STATS=1`, check `cbw` for the installed worker's setting.

- **Patch 1 and hotfix** (`5efb519`, `3f17bd9`). The pipeline uses decoded red and green wire offsets, handles disconnected wires and reuses the last vtable lookup. A fixed 128-slot dispatch ring wraps within 32 slots for `D2 < 32`. Separate T0 and NTA loops remove per-item hint selection.
- **Patch 2 and cleanup** (`cafc044`, `76bd1b0`). The [interleaved comparison](BENCHMARKS.md#patch-2-interleaved-comparison) found lower average UPS with compact and T1 variants on both CPUs. We removed `FA_CB_PROFILE` and the worker output hint. `FA_CB_PREFETCHW` now accepts `1` for state writes and `0` to disable them. The old masks `2` and `3` disable writes. Installation checks CPU support and the decoded layout once. Eligible workers replace the final `+0x1c0` read hint with `prefetchw` at the state byte, with no mask lookup or extra branch in the loop.
- **Patch 3 and cleanup** (`8e3dd3c`, `53f8880`, `a03eb29`). We tried predicting both wire fields at Stage 0 from the last behavior type with a shared bounds check. After CB time rose on every save, we removed `FA_CB_EARLY`, its two workers and the `cbearly` statistic. Stage 1 still prefetches the decoded wire fields after checking the vtable.

At `53f8880`, all 44 quick tests and 19 Python tests passed. Targeted checks passed under GCC, Clang and UBSan. In the [Patch 3 comparison](BENCHMARKS.md#patch-3-interleaved-comparison) at `a03eb29`, all 96 candidate runs matched the CB-off checksum for the same host and save. Early wire hints alone reduced average UPS by 1.11% on the Ryzen 5 5500 and 0.33% on the Core i7-12700KF. State writes alone averaged -0.35% and +0.16% UPS respectively.

## Manual recording and test fixes

- Removed Auto-PGSP. Set `FA_PGSP_RECORD` or `FA_PGSP_REPLAY` explicitly. Neither option selects a save or creates a profile directory.
- Manual PGSP [restarts sampling on each detected map load](PGSP.md#choosing-the-map), preserves allocation ordinals for replay and leaves existing profiles intact when no arenas qualify. During recording, worker zero in the optimized control update samples the behavior vector once per update.
- The thread churn test captures the process thread count before creating workers so a recently joined thread cannot inflate the baseline.

## Experimental PGSP layouts and Scout hints

- Cross-arena projection infers traversal order for unranked allocations from a related arena and preserves the hot and warm slot assignments. The offline solver uses a traversal trace to find an order that improves its training and validation scores while keeping the primary entity walk score at least as high. Both tools produce ordinary v2 replay files and can be combined. [Offline PGSP workflow](PGSP.md#experimental-offline-workflow)
- Manual recording can capture up to eight sampled ticks with `FA_PGSP_TRACE`. A trace can also produce a layout-specific plan for a single Scout with `FA_SCOUT_PLAN`. The helper resolves hints through slab placement and issues prefetch instructions without reading the predicted objects. [Compiled PGSP hints](PREFETCHING.md#compiled-pgsp-hints)
- On 2.x, the recorder can advance from observed entity-list updates when control behavior callbacks are absent or stop running. Opt in to the shared scenario step clock with `FA_PGSP_STEP=1`. Replay also rejects malformed tier counts, overlapping profile tables and slot assignments in slab padding. [PGSP recording](PGSP.md#2-two-pass-primary-then-children-recording)
- Functional tests cover the offline tools and synthetic record-to-replay workflow. UPS and Factorio checksum results for these experiments are pending.

## Scout experiments

- `FA_SCOUT_WAIT=1` uses bounded hardware waits between jobs on supported CPUs. `FA_KEEPALIVE=1` lets a single Scout periodically prefetch shared allocation headers found during entity-list calibration. Both flags default to `0`. [Configuration guide](PREFETCHING.md#experimental-low-power-waits)
- The six-save, two-server screen found no consistent gain from hardware waits. Keep-alive improved median UPS by 0.64% on Ryzen `clux` against fixed-lead Scout over three 2,000-tick repetitions. [Benchmark results](BENCHMARKS.md#scout-hardware-waits-and-keep-alive-hints-2026-12-22)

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

### Prefetch accelerators (opt-in)
- **`FA_SCOUT=0/1/2/3` (`FA_SCOUT_LEAD_KB`, `FA_SCOUT_CHILDREN`, `FA_SCOUT_CPU`):** Dedicated L3-pinned helper/scout prefetch thread triggered at `EntityOrderList::update` entry and sleeping via `futex` during multi-threaded phases. Replaces `FA_EOL_OPT` / `FA_EOL_MASK` / `FA_TL_OPT` with zero main-thread inner-loop instructions and Tick-1 speedup even with no PGSP profile. Auto-detects L3 size and topology via sysfs (`lead = L3/16`, `1024 KiB` on 16 MiB L3).
- **`FA_CB_OPT=0/1/2/3`** controls the three-stage AMAC pipeline for `ControlBehaviorManager::update`. It uses a thread-local 128-entry vtable cache and `prefetcht0` for shared circuit networks. Tune the batch with `FA_CB_BATCH` and the three distances with `FA_CB_D1`, `FA_CB_D2` and `FA_CB_D3`.

### Modular Codebase Split & Generic N-Hop PGSP BFS Scanner
- **Modular `src/` layout + `Makefile`:** Split `factorio_alloc.c` (unity entry point) into `src/{fa_types.h,fa_unwrap.c,fa_sym.c,fa_pool.c,fa_cb.c,fa_pgsp.c,fa_scout.c,fa_alloc.c}` while preserving zero-warning `-Werror` builds, unity `FA_TESTING` support, and `tests/check_prologue.sh` compatibility.
- **Generic N-hop BFS PGSP (`FA_PGSP_HOPS=0..6`, `FA_PGSP_HUB_CAP`, `FA_PGSP_INNER_MAX`, `FA_PGSP_SCAN_MAX`):** Added an opt-in struct-offset-free wave-by-wave BFS live-slot pointer scanner with `std::vector` pointer-pair filtering, fan-in hub capping, and built-in RAM-aware sparsity filtering (`pgsp_arena_should_emit`). `FA_PGSP_HOPS=0` keeps the faster targeted Round 3 child-chaser.

### Universal Factorio (1.1 / 2.0 / 2.1+) & Hardware-Agnostic Architecture
- **Zero-hardcode binary discovery (`src/fa_factorio.c`):** Bounds-checked x86-64 instruction decoder (handling `%r12` SIB encodings), safe variable-length auto-trampolines (`install_trampoline_auto` / `install_detour_replace`), `.symtab` symbol parsing (`EntityOrderList::update` list count `N`, 2-arg vs 3-arg ABI), and machine-code struct-offset decoding for `EntityOrderList::update`, `ControlBehaviorManager::update` (`vt_idx`, `MultithreadingOutput::finish`, `GenericOnOffControlBehavior` delta/red/green), and `TransportLineManager::update` (both 2.0/2.1 and 1.1 `TransportLineUpdateState`). Removes all `FA_FACTORIO_2128_BUILD_ID` gates.
- **Object-graph auto-calibrator (`fa_calibrate_list_plan`):** Shared 64-entity sampler that discovers exact `node_off`, `body_bytes`, up to 6 high-cardinality owned/target child pointer offsets (rejecting `std::vector` trailing pointers and shared hubs), and 2-hop sub-pointers at runtime — used by both `FA_SCOUT` and `FA_PGSP_RECORD` (`FA_PGSP_HOPS=0`).
- **Hardware-agnostic `FA_SCOUT` (`src/fa_scout.c`):** Dynamic `cache/index{0..7}` L2/L3 sysfs discovery, strict non-sibling L3-peer pinning (gracefully disables on 1-core VMs / SMT-sibling-only `taskset`), `cpuinfo_max_freq` preference for hybrid P+E CPUs, dynamic main-thread migration repinning, L2-sized `scout_ht`, and `clock_gettime`-calibrated `~30 µs` grace spin.
- **Wave-0 PGSP protection (`pgsp_has_w0`):** Always emits primary Wave-0 arenas (e.g. `TransportLine` at 1.9%–3.7% active on 297–517 MiB maps) while filtering sparse dead Wave-1+ child arenas. Multi-sample `CircuitNetwork` child-offset auto-discovery captures `loadFlatMap` signal arrays automatically.
- **Portable build & hot-tier scaling:** Added `make portable` (`-march=x86-64-v3`), removed the `8 GiB` `hot_gb` clamp so large-HugeTLB servers use their full 1 GiB pool for hot allocations, and added `tests/cases/universal.c` covering the x86 decoder, symbol parsers, 2.0/2.1 decoders, and synthetic object-graph auto-calibrator.

### Wave 1 & Wave 2: Dual-Server Universal Optimizations
- **Online hardware-agnostic Scout auto-tuner (`FA_SCOUT_AUTO=1` default, `src/fa_scout.c`):** Main-thread `rdtsc` A/B tuner across `{off, L3/32, L3/16, L3/8}` with per-surface lag backoff. Fixed the Intel i7-12700KF Factorio `1.1` regression (`fse`: `-2.83%` → **`+4.40%`**, `fse_latest`: `-1.34%` → **`+5.47%`**) and boosted `2.1.28` `ammo` (`+4.97%` → **`+8.15%`**) and `abucnasty` (`+6.94%` → **`+8.39%`**).
- **2D spatial Morton Chunk packing (`FA_PGSP_CHUNK=0` default):** Discovers `Chunk::Chunk(Surface&, ChunkPosition const&)`, polls active node links, and packs hot / 1-ring warm / cold chunks per surface in Morton Z-order.
- **Universal 1.1 ENM category & HBM decoders + `%rdx` clobber fix (`src/fa_factorio.c`, `src/fa_pgsp.c`):** Added `fa_decode_en_cat_code()` and `fa_decode_hbm_code()`, fixed a `%rdx` register clobber candidate bug, and stopped marking Wave-4 ENM/FFM/HBM arenas as `pgsp_has_w0` so sparse passive arenas obey the sparsity gate (`fse` dropped from bloated arenas to `93` arenas / `25 MiB`).
- **Compact `page_live_bm` & range-only `fa_safe_prefetch` (`src/fa_types.h`, `src/fa_pool.c`):** 256× smaller committed-live bitmap for safe-mem checks and zero-metadata-load bounds checks for non-faulting `PREFETCH*`.
- **Critical-path priority ranking, gap-free 2-zone `FA_PGSP_HOT_SLICE=1` (opt-in `0`), and multi-surface re-calibration (`src/fa_pgsp.c`):** Prevents later waves from overriding wave-0 rank order, eliminates the virtual gap when `FA_PGSP_HOT_SLICE=1`, and merges child offsets when a 4× larger list (`>= 64` entities) is seen.
- **Direct `_ZThn` thunk-bypassing dispatch (`src/fa_cb.c`):** Resolves direct jump targets in `cb_decode_thunk()` to skip trampoline jumps inside `FA_CB_OPT`.
- **Opt-in per-surface post-load churn sharding (`FA_SURF_SHARD=0` default):** Shards non-PGSP callers inside `hook_eol_scout_*` when `next_arena < 6144`. Kept opt-in after dual-server `2×1500` testing showed mixed results across CPUs.

### Round 6: Extended Prefetching & PGSP (`ENM` / `FFM` / `TLM` / Dual-Scout)
- **Universal `ENM`/`FFM`/`TLM` decoders & 3-hop calibrator (`src/fa_factorio.c`):** Added `fa_decode_enm_code` (Mode 1 `2.1+` ESG + `ESG::members` vector; Mode 2 `1.1`/`2.0` `_Rb_tree`), `fa_decode_ffm_code` (shrink-wrapped `2.1+` fast-return guard + `2.0` direct prologue), 2-pass `fa_decode_tlm_2x_code` (all 12 detour offsets, `node_delta`, `ThreadContext` vtable), and 3-hop `fa_calibrate_ptr_array_plan`.
- **Extended PGSP Wave-0 recording (`FA_PGSP_EXT`, default `0` opt-in):** Extends Wave-0 recording to `ElectricNetworkManager::update` (incl. `2.1+` `ESG::members`) and `FluidFlowManager::update`, allowing any winning worker to record once per tick. Defaults to `0` because `2.1.28` megabases spilling past `6 GiB` HugeTLB prefer keeping hot slots for EOL/CBM/TLM (`+0.55%–+0.68%` on `1.1.110 SE` saves that fit inside `6 GiB`).
- **Manager scout prefetching (`FA_SCOUT_MGR=0..3`, default `0`):** Adds `rdtsc` time-paced prefetching for ENM/FFM with atomic CAS ownership across parallel threads and `scout_safe_mem()` support for `KIND_LARGE_HEAD` spans.
- **Universal `TransportLineManager::update` detour (`FA_TL_OPT=0..3`, `FA_TL_BATCH=1..16`, defaults `0`/`1`):** New `src/fa_tl.c` replaces the old synchronous `n3` detour with 2-ahead body + 1-ahead calibrated children (`=1`/`=2`) or group batching + native 1-ahead body (`=3`), eliminating the Round 3 `+2.89%` regression.
- **Dual-scout split pipeline (`FA_SCOUT_THREADS=1..2`, `FA_SCOUT_CPU2`, defaults `1`/`-1`):** Optional second L3-peer physical core running a 4096-entry lock-free SPSC ring to offload 1/2/3-hop child chasing (or handle `FluidFlowManager` concurrently). Reached `+1.09%` over Round 5 on `1.1.110 SE` `fse.zip` (`7.274 ms`, `+37.59%` vs `glibc`); opt-in on 6C/12T CPUs where `2.1.28` lost `-0.73%` to `-2.08%`.
- **Contributor benchmarks integrated:** Added Ryzen 9 9950X3D (Zen 5 V-Cache CCD0/CCD1) and Intel i7-12700KF results (from earlier commit `6d9b28d`) to `BENCHMARKS.md`.

## Round 5 Verified Universal Benchmarks (`192.168.1.130`, `free_hugepages == 6`, identical checksums)

### Factorio 2.1.28 (2,000 ticks, 3 reps shuffled)

| Save | `base` | `r3_all` (hardcoded) | `univ_nopgsp` | `univ_r3pgsp` | `univ_all_v3` (zero offsets) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`mrx8024-8M-ammo`** | `9.958 ms` | `9.105 ms` | `9.507 ms` | **`9.034 ms`** (+0.78% vs `r3_all`) | `9.191 ms` (-0.94% vs `r3_all`) |
| **`clux-5M-prom-106`** | `16.211 ms` | `15.314 ms` | `15.311 ms` | **`14.802 ms`** (+3.46% vs `r3_all`) | `14.900 ms` (+2.78% vs `r3_all`) |
| **`mrx8024-8M-prom`** | `25.123 ms` | `23.424 ms` | `23.710 ms` | **`22.835 ms`** (+2.58% vs `r3_all`) | `22.973 ms` (+1.96% vs `r3_all`) |
| **`dmb_abucnasty`** | `11.422 ms` | `10.309 ms` | `10.783 ms` | **`10.250 ms`** (+0.58% vs `r3_all`) | `10.395 ms` (-0.83% vs `r3_all`) |

### Factorio 1.1.110 SE (1,000 ticks, 3 reps shuffled)

| Save | `stock` (glibc) | `base` | `univ_nopgsp` | `univ_all_v3` (zero offsets) |
| :--- | :---: | :---: | :---: | :---: |
| **`fse.zip`** | `10.046 ms` | `7.678 ms` (+30.84%) | `7.604 ms` (+32.11%) | **`7.302 ms` (+37.58% vs stock, +5.14% vs base)** |
| **`fse_latest.zip`** | `12.907 ms` | `10.170 ms` (+26.91%) | `9.873 ms` (+30.73%) | **`9.455 ms` (+36.51% vs stock, +7.56% vs base)** |

### Factorio 2.0.77 (`test20.zip`, 200 ticks)
- Auto-decoded `eol:N=68,stride=0x58,cnt=0x50,3arg`, `cbm:beg=0x8,end=0x10,tk=0x38,mt=0x48/0x38,atm=0x40,vt=2,goocb=-528(0xc8/0x150)`, and `tlm:beg=0x20,end=0x28,sent=0x48` with `cb=2(on=1)`, `scout=1(on=1)`, PGSP record+replay hooks `eol=1 cbm=1 tlm=1`, and identical checksum `3841123232`.

## Round 4 Verified Benchmarks (`192.168.1.130`, 2,000 ticks, 3 reps shuffled)

| Save | `base` | `base_scout` (no PGSP) | `r3_all` (`FA_EOL_OPT=1`) | `new_all` (`FA_SCOUT=1`) | vs `base` | vs `r3_all` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`mrx8024-8M-ammo`** | `9.968 ms` (100.32 UPS) | `9.455 ms` (+5.43%) | `9.062 ms` (+10.00%) | **`9.031 ms` (110.73 UPS)** | **+10.38%** | **+0.35%** |
| **`clux-5M-prom-106`** | `16.189 ms` (61.77 UPS) | `15.388 ms` (+5.20%) | `15.153 ms` (+6.83%) | **`14.870 ms` (67.25 UPS)** | **+8.87%** | **+1.91%** |
| **`mrx8024-8M-prom`** | `25.030 ms` (39.95 UPS) | `23.491 ms` (+6.55%) | `23.263 ms` (+7.60%) | **`22.757 ms` (43.94 UPS)** | **+9.99%** | **+2.22%** |
| **`dmb_abucnasty`** | `11.425 ms` (87.53 UPS) | `10.651 ms` (+7.26%) | `10.238 ms` (+11.59%) | **`10.208 ms` (97.96 UPS)** | **+11.92%** | **+0.29%** |

- **All checksums matched identically** across all 4 Factorio 2.1.28 saves and Factorio 1.1.110 SE (`fse.zip`: `cb=2(...,on=0) scout=1(on=0)`, foreign 2.1.28 PGSP rejected cleanly). `free_hugepages == 6` verified before and after every run.
- **PGSP N-hop ablation (pure `LD_PRELOAD`, 2,000 ticks, 3 reps shuffled):**
  - `ammo`: `base` `9.947 ms` | `pgsp_r3` **`9.239 ms` (+7.66%)** | `h1` `9.310 ms` | `h2_512_ramflt` `9.311 ms` (`-0.71%` vs `r3`, zero hardcoded offsets).
  - `prom`: `base` `25.047 ms` | `pgsp_r3` **`23.603 ms` (+6.12%)** | `h1` `23.685 ms` | `h2_512_ramflt` `23.729 ms` (`-0.43%` vs `r3`, zero hardcoded offsets).
- **Pruned in Round 4:** 8-step AMAC pipeline inside `fa_scout.c` (regressed `~0.05–0.10 ms` on PGSP-packed layouts vs direct body+children prefetching); `FA_EOL_OPT`, `FA_EOL_MASK`, `FA_TL_OPT` removed in favor of `FA_SCOUT`.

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
