# Configuration reference

[Back to README](../README.md)

## Environment variables

All **Pool and lifecycle** and **Allocation layout** flags preserve vanilla Factorio simulation checksums.

### Pool and lifecycle

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` | Number of 1 GiB HugeTLB pages to use (up to 128). `0` detects the free reservation automatically. `-1` forces the THP fallback. |
| `FA_LAZY` | `1` | Commit each 1 GiB slice on demand. `0` commits the reservation up front. |
| `FA_FORCE_INIT` | `0` | Treat a non-Factorio executable as a target process. |
| `FA_INHERIT` | `0` | Keep `LD_PRELOAD` in the environment for child processes spawned by target processes when set to `1`. |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` in the environment for child processes spawned by target processes when set to `1`. |
| `FA_STATS` | `0` | `1` prints pool usage, arena capacity and retention, flags and the top 25 arenas on exit. `2` also shows per-module diagnostics and lists up to 128 arenas with a peak of at least four pool pages, and the [hooks and patches](#hooks-and-patches) of every feature. |

When `arenas: 16384/16384` appears, check the `[FA ARENAS]` line to see whether the limit blocked any promotions.

- `refused` counts registered allocation keys that reached the promotion threshold and needed a new arena after the table filled. Each caller and size class combination counts once per surface tag, even if it keeps allocating. Multiple callers in the same function can count separately. Joining an existing arena costs no new ID and adds no refusal.
- `empty_slabs` counts completely free slabs still held by arenas at exit, including nurseries. `empty_KiB` is their combined capacity in KiB. These pages remain available to their arenas. The figure does not measure resident memory.
- `busy` counts arenas skipped because a worker held the lock during the snapshot. If it is nonzero, the empty slab totals cover only the inspected arenas.

### Allocation layout

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_UNWRAP` | `1` | Recognize static C++ allocation wrapper epilogues. |
| `FA_SYM` | `1` | Group promoted allocations by enclosing ELF function and size class. `0` selects caller-PC bucketing. |
| `FA_PROMOTE` | `32` | Allocations at a site before promotion to a dedicated arena (`0` disables). |
| `FA_PC_SHIFT` | `8` | Caller-PC bucket width in bits (`8` gives 256-byte buckets) when `FA_SYM=0` or symbols are unavailable. |
| `FA_GEOM_SLAB` | `2` | Geometric slab growth (`0` fixed, `1` up to 1 MiB, `2` up to 2 MiB). |
| `FA_FULL_RECYCLE` | `1` | Reclaim fully emptied dedicated slabs (`0` keeps one cached slab). |
| `FA_RECYCLE_HYST` | `1` | Keep the sole initial slab of small scratch arenas to avoid allocation and recycling churn. |
| `FA_WTLS` | `1` | Per-arena thread-local magazines on worker threads for objects up to 8256 bytes. |
| `FA_NEXT_FIT` | `1` | Fill the previous slab in slot order (`0` starts with the lowest slab and free slot). |
| `FA_ALIGN64` | `1` | 64-byte alignment for size classes at least 240 bytes (`2` starts at 192 bytes, `0` disables). |
| `FA_ODD64` | `1` | Odd-64-byte strides for classes at least 512 bytes (`2` starts at 256 bytes, `0` keeps power-of-two coloring only). |
| `FA_COLOR` | `1` | Add a cache line to selected power-of-two slots. `FA_ODD64` covers the same slots, so this only matters with `FA_ODD64=0`. |
| `FA_SLACK_COLOR` | `1` | Stagger slab and span bases within natural tail slack. |
| `FA_COLOR_KB` | `4` | Reserve coloring slack in KiB (`0`–`60`) for slabs at least 512 KiB. |
| `FA_EVEN_COLOR` | `1` | Apply reserved coloring slack to even-64-byte and small (up to 160-byte) classes. |
| `FA_A48` | `0` | Round the 48-byte class up to 64 bytes when enabled. |
| `FA_A600` | `1` | Round the 577–608-byte class to 640 or 704 bytes depending on `FA_ODD64`. `0` uses 608-byte slots. |
| `FA_ALLOW_8B` | `0` | Pack allocations of 1–8 bytes into 8-byte slots when enabled. |
| `FA_TIGHT` | `0` | Use 2128-byte and 4640-byte slots for the 2120-byte and 4640-byte classes when enabled. |

### Optional features (vanilla-exact)

The supported x86-64 Linux builds of Factorio 2.1.28 are graphical standalone (`full`), Steam and headless. [Executable identification](INTERNALS.md#executable-identification) is automatic.

| Variable | Default | Vanilla checksum | Description |
| :--- | :---: | :---: | :--- |
| `FA_ALL_OPT` | `0` | Yes | The `2.1.28` preset enables `FA_HUGE_TEXT=2`, `FA_CB_OPT=2` on AMD / `1` on Intel (via CPUID), `FA_CB_SKIP=3`, `FA_CB_PREP=1`, `FA_EN_OPT=1`, `FA_EN_SPARSE=1`, `FA_EN_WINDOW=1`, `FA_EOL_OPT=2`, `FA_EOL_WIN=4`, `FA_RADAR_OPT=1`, `FA_RADAR_SCAN=4`, `FA_CHART_BATCH=1`, `FA_AC_BLEND=2`, `FA_AC_NURBS=1`, `FA_CRAFT_FLOW=1`, `FA_CRAFT_ITEMS=1`, `FA_CRAFT_STEP=1`, `FA_EN_LAZY=3`, `FA_RADAR_QUEUE=1`, `FA_ORBIT_SLOTS=1`, `FA_HUB_COUNTS=1`, `FA_FLOW_FANOUT=1`, `FA_REPACK=2`, `FA_TL_SCHEDULE=1`, `FA_PACK_21=3`, `FA_EOL_PRED=1`, `FA_AC_SPAWN=1` and `FA_INS_STACKS=1`. The last two stay off by default when `FA_AC_FANOUT` or `FA_INS_LAB`, respectively, is set, as these work on the same code. `FA_OPT_ALL` is an alias. A nonempty `FA_ALL_OPT` takes precedence. Individual flags override in either direction. |
| `FA_HUGE_TEXT` | `0` (`2` w/ `FA_ALL_OPT`) | Yes | Executable remapping (`0` off, `1` executable, `2` executable and read-only segments). |
| `FA_CB_OPT` | `0` (`2` AMD / `1` Intel w/ `FA_ALL_OPT`) | Yes | Control behavior worker mode (`0`–`3`, see [technical internals](INTERNALS.md#control-behavior-prefetching-fa_cb_opt)). |
| `FA_CB_PREFETCHW` | `1` | Yes | Enable the guarded `FA_CB_OPT=2` state write hint when supported. |
| `FA_CB_BATCH` | `64` | Yes | Maximum behaviors claimed at a time (clamped to `8`–`128`). |
| `FA_CB_D1` | `16` | Yes | Stage 0 lookahead distance in behaviors. |
| `FA_CB_D2` | `10` | Yes | Stage 1 lookahead distance in behaviors. |
| `FA_CB_D3` | `4` | Yes | Stage 2 lookahead distance in behaviors. |
| `FA_EN_OPT` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | AVX2 `ElectricSourceGroup::getDemand`/`useDemand` detours (`0` off, `1` zero-skip + condstore, `2` +prefetch, `3` branchless + condstore, `4` +production). |
| `FA_EN_SPARSE` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Sparse full-power energy replay scoped to `ElectricNetworkManager::update` (`0` off, `1` replay + prefetch, `2` diagnostic verify, `3` replay no-prefetch). |
| `FA_EN_SPARSE_THRESH` | `25` | Yes | Max percentage of changed 4-wide blocks for sparse replay (clamped to `1`–`100`). |
| `FA_EN_WINDOW` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Parallel `getDemand` calculation (`0` off, `1` two threads, `2` diagnostics only, `3` two threads with serial verification, `4` three threads, `5` four threads). |
| `FA_EN_WINDOW_MIN` | `4096` | Yes | Minimum total source count for a parallel window of at least two eligible groups (clamped to `256`–`65536`). |
| `FA_EOL_OPT` | `0` (`2` w/ `FA_ALL_OPT`) | Yes | Synchronous main-thread `EntityOrderList::update` AMAC prefetcher (`0` off, `1` 6-list, `2` 8-list, `3` 8-list deep, `4` 16-list, `5` 19-list, `6` 19-list + `PREFETCHW`). |
| `FA_EOL_WIN` | `0` (`4` w/ `FA_ALL_OPT`) | Yes | Sliding-window and state-gated 2-hop EOL prefetcher used with `FA_EOL_OPT=1` or `2` (`0` off, `1` inserter K=4, `2` inserter K=6, `3` K=4 + state-gated 1-hop, `4` K=4 + state-gated 2-hop, `5` all-8 K=4 + inserter mode 4, `6` all-8 K=4, `7` diagnostic). |
| `FA_EOL_MASK` | `0` | Yes | Bitmask override for `FA_EOL_OPT` (decimal or `0x` hex). Zero uses the mode's default lists. Bits 0–7 select inserters, assembling machines, furnaces, labs, asteroids, projectiles, asteroid collectors and radars, respectively. |
| `FA_RADAR_OPT` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | BMI2 `PDEP` replacement for `Chart::beingProcessed` (`0` off, `1` in-place stub, `2` shadow verify, `3` C detour). |
| `FA_RADAR_SCAN` | `0` (`4` w/ `FA_ALL_OPT`) | Yes | BMI2 `Radar::update` sector search geometry optimization (`0` off, `1` ordered axes, `2` shadow verify, `3` ordered + prefetch, `4` columns-first, `5` columns-first + prefetch). |
| `FA_CHART_BATCH` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | [Chart batching](INTERNALS.md#chart-batching) for Linux 2.1.28 with BMI2. `1` enables both paths, `2` checks predictions while Factorio does the work, `3` submits only, `4` drains only and `5` prefetches while Factorio handles every request. Independent of radar options. |
| `FA_AC_BLEND` | `0` (`2` w/ `FA_ALL_OPT`) | Yes | Linux 2.1.28, Space Age. Limit temporary angle rows during collector arm targeting. `1` handles zero extension, `2` includes partial extension and `3` checks the mode 2 bound while retaining full native work. Independent of `FA_AC_RELAXED`. See [collector arm blending](INTERNALS.md#collector-arm-blending). |
| `FA_ORBIT_SLOTS` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Linux 2.1.28, Space Age. `1` reuses [cargo slot counts](INTERNALS.md#orbital-cargo-slots) within one logistics update. `2` checks each hit against Factorio. Enable `FA_STATS=2` for counters. |
| `FA_AC_FANOUT` | `0` | Yes | Linux 2.1.28, Space Age with AVX2. `1` projects [new chunks against collectors](INTERNALS.md#collector-fanout) in groups of four. `2` compares the native offer stream. Use `FA_STATS=2` for counters. |
| `FA_AC_NURBS` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Linux 2.1.28, Space Age. `1` evaluates [quadratic arm splines](INTERNALS.md#collector-arm-splines) in one pass. `2` compares the point and tangent bit for bit while keeping native results. Independent of `FA_AC_BLEND`. |
| `FA_RADAR_QUEUE` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Experimental Linux 2.1.28 radar cache for fully charted areas. `1` uses the queue, `2` checks its choices and returns the existing scan result. Both select `FA_RADAR_SCAN=4` if unset. An explicit scan mode other than `4` disables the queue. Requires BMI2 and matching chart hooks. See [radar diagnostics](INTERNALS.md#radar). |
| `FA_CRAFT_STEP` | `0` (`1` w/ `FA_ALL_OPT`) | Yes (Exp 47) | Skip idle output probes and pair electric [crafting calculations](INTERNALS.md#crafting-machines). `1` live, `2` shadow. Explicit `FA_CRAFT_OPT` or `FA_CRAFT_MID` takes precedence and prevents the step hook from installing. |
| `FA_CRAFT_ITEMS` | `0` (`1` w/ `FA_ALL_OPT`) | Yes (Exp 47) | Shorten [item checks](INTERNALS.md#crafting-machines) for ingredients and products. `1` live, `2` shadow. |
| `FA_CRAFT_FLOW` | `0` (`1` w/ `FA_ALL_OPT`) | Yes (Exp 47) | Reuse validated [item statistics indices](INTERNALS.md#crafting-machines) for the shared item and quality map. `1` live, `2` shadow. |
| `FA_FLOW_FANOUT` | `0` (`1` w/ `FA_ALL_OPT`) | Yes (Exp 68) | Single-lookup 8-precision `FlowStatistics` fanout across items, fluids, kills/builds, electricity, and pollution. `0` disables fanout, `1` runs it live and `2` checks results in shadow mode. |
| `FA_POLL_QUAD` | `0` | Yes (Exp 69) | Fetch all four pollution neighbors (`+Y`, `-Y`, `+X`, `-X`) from three grid columns in `Surface::update`, validate preconditions before any store, and apply sequential no-FMA transfers. `1` live, `2` shadow. Mutually exclusive with `FA_POLLUTION_PREFETCH`. Opt-in (not in `FA_ALL_OPT=1`). |
| `FA_LAB_SLOTS` | `0` | Yes (Exp 71) | Cache first-match `researchUnitIngredients` → `stackData` slot indices in a thread-local 8-entry MRU table across `Lab::performResearch` Pass 1 and Pass 2 (re-validated after `EnergySource::drain`). Preserves duplicate-pack first-match order and falls back on refills, missing packs, duplicate ingredient IDs, and NaN/cap edge cases. `1` live, `2` shadow. Opt-in (not in `FA_ALL_OPT=1`). |
| `FA_TT_VIEW` | `0` | Yes (Exp 72) | Cache repeated dense `Chunk::militaryTargets[force_idx]` intrusive linked lists (`len >= 2`) as compact, ordered `EntityWithOwner*` arrays within a single `TurretTargetManager` batch (`prepare` → read-only parallel `update` → `finish`). Discarded at `finish()` and gated on `tt_batch_active` so calls outside a batch fall straight through to native. `1` live, `2` shadow. Opt-in (not in `FA_ALL_OPT=1`). |
| `FA_TL_FRONT` | `0` | Yes (Exp 73) | Prefetch the source `TransportLine` deque head (`items.data + 32 * items.head`) before the self-recursive downstream call at `TransportLine::update+0x2b1` when the source line is nonempty and `firstItemDistance < speed`. Re-reads all live state on return. `1` live (inline asm fast path when `FA_STATS < 2`), `2` shadow/diagnostic. Opt-in (not in `FA_ALL_OPT=1`). |
| `FA_PACK_21` | `0` (`3` w/ `FA_ALL_OPT`) | Yes | Factorio 2.1.28 tight size-class packing (`0`–`3`, Exp 9). |
| `FA_REPACK` | `0` (`2` w/ `FA_ALL_OPT`) | Yes | Online repacking of empty POD `Inventory::data` buffers (`0`–`2`, Exp 7). |
| `FA_TL_SCHEDULE` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Transport-line group scheduling (`0` off, `1` bounded suffix promotion, `2` shadow/audit/replay, `3` boundary census, `4` identity control; Exp 33–34). |
| `FA_TL_SCHED_WIN` | `256` | Yes | Maximum suffix promotion window (clamped to `1`–`256`). |
| `FA_TL_SCHED_THRESH` | `64` | Yes | Minimum group count for scheduling (clamped to `1`–`65536`). |

With both presets enabled, `FA_RELAXED=1` selects `FA_CB_SKIP=1` and `FA_EOL_SORT=7`. Hub counts stay enabled. Bitmap preparation requires `FA_CB_SKIP=3`, so it turns off unless you explicitly select mode `3`. Individual flags override preset defaults, including `0`.

Set `FA_FLOW_FANOUT=0` to restore the Exp 67 preset. For Exp 54, also set `FA_CB_PREP=0 FA_HUB_COUNTS=0`. For `all_opt_max` in Exp 49, also set `FA_EOL_PRED=0 FA_AC_SPAWN=0 FA_INS_STACKS=0`. To reproduce the original `all_opt` baseline of Exp 49, disable the nine modes added there as well.

```bash
FA_CRAFT_FLOW=0 FA_CRAFT_ITEMS=0 FA_CRAFT_STEP=0 FA_EN_LAZY=0 \
FA_RADAR_QUEUE=0 FA_ORBIT_SLOTS=0 FA_REPACK=0 FA_TL_SCHEDULE=0 FA_PACK_21=0 \
FA_EOL_PRED=0 FA_AC_SPAWN=0 FA_INS_STACKS=0 FA_CB_PREP=0 FA_HUB_COUNTS=0 FA_FLOW_FANOUT=0
```

For the Exp 43 baseline, also set `FA_AC_BLEND=0 FA_AC_NURBS=0`. For the baseline through Exp 42, also set `FA_CB_SKIP=0 FA_CHART_BATCH=0`.

The control behavior lookaheads are nonnegative and ordered `D1 >= D2 >= D3`. Values outside this order are clamped. Batches of length `D1` or less skip the pipeline.

The four energy options (`FA_EN_OPT`, `FA_EN_SPARSE`, `FA_EN_WINDOW`, and `FA_EN_LAZY`) share AVX2 demand hooks. If the CPU or OS lacks AVX2 support, all four stay inactive even when explicitly requested. On supported CPUs, `FA_EN_SPARSE`, `FA_EN_WINDOW`, and `FA_EN_LAZY` can each install these hooks even with `FA_EN_OPT=0`. To disable all energy changes while keeping the other `FA_ALL_OPT=1` settings, set `FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=0 FA_EN_LAZY=0`.

## Self-determinism and relaxed optimizations

Standard falloc optimizations preserve **vanilla-exact determinism**: every tick produces the exact same simulation checksum as unmodded Factorio.

**Self-determinism** relaxes compatibility with vanilla checksums while keeping **strict run-to-run consistency** (repeated runs on the same save produce identical checksums) and, for address-independent modes, **cross-CPU consistency** (Intel == AMD). Gameplay, visuals, and 60 FPS behavior remain equivalent, making these modes well suited for singleplayer play. Do not use them in multiplayer, not even with the same build and flags everywhere: with `FA_RELAXED=1`, a game which was saved and loaded goes on differently from one which kept running (Exp 65), so a client which joins would no longer match the server.

| Variable | Default | Vanilla checksum | Self-deterministic | Description |
| :--- | :---: | :---: | :---: | :--- |
| `FA_RELAXED` | `0` | No | Yes (Intel == AMD) | Enables the verified self-deterministic relaxed preset (`FA_EOL_SORT=7`, `FA_CB_SKIP=1`). Individual flags override. |
| `FA_CB_SKIP` | `0` (`3` w/ `FA_ALL_OPT`, `1` w/ `FA_RELAXED`) | Mode 3: Yes<br>Mode 2: Yes<br>Mode 1: No\* | Yes (Intel == AMD) | Event-driven dirty-network `ControlBehavior` dispatch across 12 classes + parallel idle combinator drain. Requires `FA_CB_OPT > 0`. Modes: `0` off, `1` relaxed two-segment (`always_items` + `woken_items`, zero merge copy), `2` diagnostic + full-object shadow exactness verifier (runs full vanilla), `3` vanilla-exact native order via bitmap or sorted merge. |
| `FA_EOL_SORT` | `0` (`7` w/ `FA_RELAXED`) | No | Modes 4, 7, 8, 9, 10: Yes (address-independent, Intel == AMD)<br>Modes 1, 2, 3, 5, 6: Address-dependent | Periodic staggered `EntityOrderList` re-linking. Modes: `0` off, `1` Inserter by node address, `2` all 8 hot lists by node address, `3` Inserter by target + node address (other 7 by address), `4` all 8 by 2D Morton (`pos.x, pos.y`), `5` all 8 by Chunk Morton + node address, `6` diagnostic (mode 2 + timing/inversion counters), `7` row-major `(cx, cy) + unitNumber` (skips Projectile & Radar), `8` `unitNumber` only (skips Projectile & Radar), `9` row-major `(cy, cx) + unitNumber` (skips Projectile & Radar), `10` [order in which the save loaded them](INTERNALS.md#sorting-by-load-order) (skips Projectile & Radar, Linux 2.1.28, otherwise becomes `7`). |
| `FA_EOL_SORT_PERIOD` | `64` | — | Yes | Ticks between staggered sorts per list (clamped to `1`–`4096`). |
| `FA_EN_LAZY` | `0` (`3` w/ `FA_ALL_OPT`) | Mode 3: Yes<br>Mode 2: Yes<br>Mode 1: No | Yes | `ElectricSourceGroup` lazy fast-path. Modes: `0` off, `1` `BEACON_STEADY` + surplus-power multi-tick `PREFUNDED`, `2` diagnostic + live bitwise Beacon shadow verifier, `3` vanilla-exact `BEACON_STEADY` only (verified exact on 4/4 saves on Intel & AMD). |
| `FA_EN_LAZY_PERIOD` | `16` | — | Yes | Multi-tick period `K` for `FA_EN_LAZY=1` (clamped to `2`–`64`). |
| `FA_EN_LAZY_MIN` | `64` | — | Yes | Minimum source count for a group to enter `FA_EN_LAZY` (clamped to `4`–`4096`). |

\* `FA_CB_SKIP=1` may coincidentally match vanilla checksums on some saves, but can diverge when wake order affects execution order. Use `FA_CB_SKIP=3` when vanilla checksum compatibility is required.

### Recommended presets

- **Vanilla-exact `2.1.28` preset:** `FA_ALL_OPT=1` (auto-selects `FA_CB_OPT=1` on Intel, `FA_CB_OPT=2` on AMD).
- **Relaxed preset:** `FA_ALL_OPT=1 FA_RELAXED=1`.

### Experimental R&D flags

These experiments are off by default on `2.1.28-experiemental`. The table records the status of vanilla checksum checks. See [EXPERIMENTS.md](../EXPERIMENTS.md) for completed experiments.

| Variable | Default | Vanilla checksum | Description |
| :--- | :---: | :---: | :--- |
| `FA_POLLUTION_PREFETCH` | `0` | Local checks only | `1` enables [pollution prefetch](INTERNALS.md#pollution-prefetch) on Linux 2.1.28. The hook needs no expansion or CPU features beyond the build target. Factorio still performs all pollution updates in order. |
| `FA_INS_LAB` | `0` | Unverified | Skip [rejected belt-to-lab pickups](INTERNALS.md#inserters-feeding-labs). `1` live, `2` shadow. Requires the inserter loop with `FA_EOL_OPT=2 FA_EOL_WIN=4` or window `5`. Leave `FA_INS_MOTION` and `FA_EOL_DYN` off. |
| `FA_EOL_PRED` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | [Order-predicted prefetch](INTERNALS.md#entity-updates) for the thruster and lab loops. `1` live, `2` live with prediction counters. Vanilla-exact. Requires `FA_EOL_OPT=2` with `FA_EOL_WIN` `0` or `4`, `FA_EOL_DYN` and `FA_EOL_TRACE` off. |
| `FA_EOL_PRED_MASK` | `0` | Yes | Limits `FA_EOL_PRED` to single loops, same bits as `FA_EOL_MASK` (labs `0x8`, thrusters `0x1000`). Zero selects both. |
| `FA_SP_CHUNKS` | `0` | Yes | Linux 2.1.28, Space Age. Moves and checks [asteroid chunks](INTERNALS.md#asteroid-chunks) of space platforms in blocks. `1` live, `2` shadow, native results are compared. Vanilla-exact. Needs the symbol table. Stays off when `FA_SP_OPT` is on. |
| `FA_AC_SPAWN` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Linux 2.1.28, Space Age. Vectorised [collector search](INTERNALS.md#asteroid-chunks) for new asteroid chunks. `1` live, `2` shadow, native calls are compared. Vanilla-exact. Needs the symbol table. Works on the same code as `FA_AC_FANOUT`: the preset leaves `FA_AC_SPAWN` off when `FA_AC_FANOUT` is set, and with both set by hand `FA_AC_FANOUT` stays off. |
| `FA_INS_STACKS` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Linux 2.1.28. Inserters taking from an inventory [pass over empty and repeated stacks](INTERNALS.md#inserter-stack-search) four at a time. `1` live, `2` shadow. Vanilla-exact. Needs the symbol table. The preset leaves it off when `FA_INS_LAB` is set. Both can be forced on by hand, but the combination has not been tested. |
| `FA_CB_PREP` | `0` (`1` w/ `FA_ALL_OPT` and `FA_CB_SKIP=3`) | Yes | Builds the list of `FA_CB_SKIP=3` with a bitmap instead of a sort and merge. Same order. `1` live, `2` shadow, both lists are built and compared. No effect with other modes of `FA_CB_SKIP`. |
| `FA_HUB_COUNTS` | `0` (`1` w/ `FA_ALL_OPT`) | Yes | Linux 2.1.28, Space Age. Takes the [item totals of a platform hub](INTERNALS.md#platform-hub-totals) from its requester instead of walking all slots. `1` live, `2` shadow, the native walk is compared. Vanilla-exact. Needs the symbol table, has no dependencies on other flags. |
| `FA_TL_SEEK` | `0` | Unverified | Linux 2.1.28. Shorten [inserter belt lookups](INTERNALS.md#inserter-belt-lookups). `1` uses live results. `2` checks predictions and runs the original code. Use `FA_STATS=2` for counters. |
| `FA_CB_INS` | `0` | Yes | Evaluate simple `InserterControlBehavior` controls inline in `fa_cb.c` (`0`–`4`, Exp 19). |
| `FA_EOL_TRACE` | `0` | Yes | Predictive Inserter visit-order prefetcher (`0`–`5`, Exp 18). |
| `FA_EOL_DYN` | `0` | Yes | Dynamic lazy-scout prefetch table + `FA_EOL_OPT` hook (`0`–`5`, Exp 24). |
| `FA_EOL_DYN_PERIOD` | `128` | Yes | Ticks between lazy scout rebuilds for `FA_EOL_DYN` (clamped to `4`–`4096`). |
| `FA_EOL_DYN_CPU` | `-1` | Yes | Optional CPU pin override for the `FA_EOL_DYN` scout thread. |
| `FA_CRAFT_OPT` | `0` | Yes | CraftingMachine full-power fast path & 1-entry setup cache (`0`–`4`, Exp 21). |
| `FA_PHASE_OPT` | `0` | Yes | Dedicated phased 704-byte Inserter arena (`0`, `1`/0B, `2`/16B, `3`/32B, `4`/48B, Exp 17). |
| `FA_TL_PHASE` | `0` | Yes | Dedicated phased 320-byte `TransportLine` arena covering the 25 `312`-byte constructor/loader/unmerge sites across 9 functions (`0`=off, `1`/`48`=48B, `2`=0B control, `16`/`32`=16B/32B, Exp 70). |
| `FA_PHASE_EOL_PF` | `0` | Yes | Also prefetch `e2+0x2a0` in Inserter EOL when `FA_PHASE_OPT` is active. |
| `FA_PHASE_DIAG` | `0` | Yes | Sample Inserter EOL layout/distances (`0`–`1`). |
| `FA_COLOC_OPT` | `0` | Yes | Constructor-scoped vertical `[Parent | Child]` entity co-location (`0`–`3`, Exp 14). |
| `FA_AC_OPT` | `0` | Yes | `SpacePlatform::prospectChunksToCollector` AVX2 4-wide detour (`0`–`2`, Exp 13). |
| `FA_SP_OPT` | `0` | Yes | `SpacePlatform::update()` AsteroidChunk 2-wide AVX2 bridge (`0`–`1`, Exp 11). |
| `FA_CN_OPT` | `0` | Yes | `CircuitNetwork::nextTick` + `SignalMapping::operator+=` AVX2 (`0`–`1`, Exp 11). |
| `FA_LN_OPT` | `0` | Yes | `LogisticNetwork::isInNetworkArea` AVX2 (`0`–`1`, Exp 11). |
| `FA_SURF_PART` | `0` | Yes | Surface/SpacePlatform-partitioned arenas (`0`–`3`, Exp 6). |
| `FA_CHURN_ISO` | `0` | Yes | Churn-arena isolation in Zone-1 (`0`–`2`, Exp 9). |
| `FA_SCOUT` | `0` | Yes | Surgical entity prefetcher thread (`0`–`5`, Exp 8). |
| `FA_SCOUT_LEAD_KB` | `0` | Yes | Optional prefetch lead distance in KiB for `FA_SCOUT`. |
| `FA_SCOUT_CPU` | `-1` | Yes | Optional CPU pin override for the `FA_SCOUT` thread. |

### Process detection

The allocator checks whether the executable name starts with `factorio`. It does not check the game version. Use the [main branch](https://github.com/rsttls/factorio_alloc/tree/main) for other Factorio versions. The game hooks need matching ELF symbols and machine code even with `FA_SYM=0`.

### Other Linux programs

By default, non-Factorio programs use a 4 GiB pool with the THP fallback. They can allocate beyond the pool through the OS fallback. For allocator testing, the following command forces target initialization with the THP fallback.

```bash
FA_FORCE_INIT=1 FA_POOL_GB=-1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so your_program
```

## Hooks and patches

With `FA_STATS=2` the report on exit lists how many places in the game's code each feature wanted to change and how many it did change. Hooks replace the entry of a function, patches change code or a table inside one. The numbers are taken once, after installation, by comparing the code with its original bytes, so a patch which was undone does not count.

```
[FA HOOKS] CB_SKIP hooks 247/247 patches 0/0 on
[FA HOOKS] EOL_OPT hooks 0/0 patches 9/9 on
[FA HOOKS] total hooks 266/266 patches 42/42
```

| State | Meaning |
|---|---|
| `on` | Everything is installed. |
| `on, works without the missing ones` | The sites do not depend on each other, for example one loop per entity type. |
| `switched itself off` | At least one site was missing, so the feature is not used. |
| `off, the game's code was not recognized` | The feature stopped before it changed anything. |
| `ON WITH MISSING HOOKS` | A bug, please report it. |

Up to eight missing sites per feature follow with the function and the reason: the function is too short, its first instructions can't be moved, the code is not writable, or an earlier step failed. Features which only use the hooks of another one are not listed, for example `FA_EN_WINDOW` and `FA_CB_PREP`. `FA_HUGE_TEXT` and the allocator do not change the game's code.
