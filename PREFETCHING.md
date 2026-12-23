# Prefetching Accelerators (`FA_SCOUT` & `FA_CB_OPT`)

`factorio_alloc` includes two opt-in software-prefetching accelerators that run **universally across Factorio 1.1, 2.0, 2.1+, and future matching builds** with zero BuildID gates, zero hardcoded addresses, and zero hardcoded struct offsets.

- **`FA_SCOUT`** — dedicated self-calibrating L3-pinned helper thread for `EntityOrderList::update` with optional `ElectricNetworkManager` / `FluidFlowManager` (`FA_SCOUT_MGR`) and dual-scout split pipeline (`FA_SCOUT_THREADS=2`).
- **`FA_PIN_THREADS`** — automatic tick-thread and prefetcher CPU pinning (`src/fa_thread_pin.c`): pins the active tick thread (`Scenario::updateStep` / `EntityOrderList::update`, seamlessly following Main Menu → `GameUpdate` transitions) to `FA_MAIN_CPU` (or auto-selected highest-ranked primary core on the largest L3 domain), keeps all other game threads off that CPU via a `pthread_create` hook and `/proc/self/task` migration, and places `FA_SCOUT` thread(s) on `FA_SCOUT_CPU` (or the last allowed CPU(s) sharing that L3).
- **`FA_CB_OPT`** — batched 3-stage AMAC prefetch pipeline for `ControlBehaviorManager::update` (kept alongside `FA_SCOUT`).

Both default to `0` (off) and silently remain inactive (`on=0`) on stripped binaries, non-Factorio processes, or unsupported functions. See [README.md](README.md) for the core allocator, [PGSP.md](PGSP.md) for slot-placement profiles, and [BENCHMARKS.md](BENCHMARKS.md) for measured gains.

---

## Universal Binary Discovery (`src/fa_factorio.c`)

At startup (only when `FA_SCOUT`, `FA_CB_OPT`, `FA_PIN_THREADS`, or `FA_PGSP_RECORD` is enabled on a Factorio process), `fa_factorio_discover()` resolves symbols from `.symtab` and decodes exact ABI & struct layouts from machine code:

- **Bounds-checked x86-64 instruction decoder:** Handles legacy prefixes, REX, `0f` / `0f 38` / `0f 3a` opcodes, ModRM, SIB (including `%r12` `0x24` encodings), displacements, and immediates.
- **Safe variable-length auto-trampolines:** `fa_decode_prologue_len()` decodes instructions until `len >= 14` bytes (`<= 32`), rejecting any prologue containing RIP-relative addressing, branches, `ret`, or `int3`.
- **Auto-decoded targets:**
  - `EntityOrderList::update` — parses list count `N` (`ELm<N>EE`) and argument signature (`2`-arg on 1.1 vs `3`-arg on 2.0/2.1+) from the mangled symbol (ignoring `.cold` clones), then decodes `ActiveEntitiesEntry` stride and `count` offset from instructions.
  - `ControlBehaviorManager::update` — decodes `begin`, `end`, `map_tick`, `mt_out` base & stride, `atomic_idx`, virtual-table call slot `vt_idx` (`vt[2]` `prepare` on 2.0, `vt[1]` `update` on 2.1), `MultithreadingOutput::finish`, and `GenericOnOffControlBehavior` thunk delta + `red`/`green` `CircuitNetwork` offsets.
  - `TransportLineManager::update` — decodes group vector and sentinel offsets for PGSP recording on 2.x and the state pointer and group layout through `TransportLineUpdateState::update` on 1.1. Factorio owns the transport line loop.
  - `ElectricNetworkManager::update` — decodes Mode 1 `ElectricSourceGroup*` vector + `ESG::members` vector (`stride=0x30`) on `2.1+`, and Mode 2 `_Rb_tree` plus `ElectricNetwork::categories` (`cat_begin`/`cat_end`/`cat_stride`/`src_begin`/`src_end`) on `1.1` / `2.0`.
  - `FluidFlowManager::update` — handles both the shrink-wrapped `2.1+` fast-return guard (`pre=1`) and direct `2.0` prologue (`pre=0`), decoding `flag`, `begin`/`end`, and `2.1+` `seg_ptr_off`.
  - `HeatBufferManager::update` — decodes group vectors and buffer strides on both `1.1` and `2.0`/`2.1+`.
  - `Chunk::Chunk(Surface&, ChunkPosition const&)` & `Map::loadData` — discovered for `FA_PGSP_CHUNK=1` and `FA_PGSP_RECORD` respectively (verified `>= 14`-byte clean prologues across `1.1.110`, `2.0.77`, and `2.1.28`).

Run with `FA_STATS=1` to print the exact `[FA DISCOVER]` line verifying what was decoded:
```text
# Factorio 2.1.28
[FA DISCOVER] eol:N=68,stride=0x58,cnt=0x50,3arg | cbm:beg=0x10,end=0x18,tk=0x28,mt=0x30/0x38,atm=0x80,vt=1,goocb=-512(0xb8/0x140) | tlm:beg=0x28,end=0x30,sent=0x48 | enm:m1,fl=0x90,nl=0x28,sl=0x10,esg=0x38/0x40,mem=0x28/0x30(s=0x30) | ffm:fl=0x18,b=0x20/0x28,seg=0xa8,pre=1

# Factorio 2.0.77
[FA DISCOVER] eol:N=68,stride=0x58,cnt=0x50,3arg | cbm:beg=0x8,end=0x10,tk=0x38,mt=0x48/0x38,atm=0x40,vt=2,goocb=-528(0xc8/0x150) | tlm:beg=0x20,end=0x28,sent=0x48 | enm:m2,fl=0x60,nl=0x10,sl=0x10,tr=0x160/0x170,v=0x28/0x30 | ffm:fl=0x18,b=0x20/0x28,seg=0x0,pre=0

# Factorio 1.1.110 SE
[FA DISCOVER] eol:N=60,stride=0x20,cnt=0x18,2arg | cbm:off | tlm:v11,st=0x78,beg=0x18,end=0x20,sent=0x48 | enm:m2(v11),fl=0x0,nl=0x0,sl=0x10,tr=0x160/0x170,v=0x28/0x30 | ffm:off
```

---

## EntityOrderList safety audit

**Keep the native outer loop on all three builds.** A whole-function replacement would have to reproduce simulation logic even with prefetching off. A mask can suppress hints, but skipping an unsupported list would skip its updates. Calling the original function after processing a prefix would repeat that prefix. No `FA_EOL_OPT` worker is installed or available.

The audit used the three installed binaries on the Ryzen server. For each matching `.symtab` symbol, including the 1.1 cold clone, it covered the complete symbol extent, branches outside the linear loop bodies, call targets and timer constants. The following numbers describe those binaries only. They are unsuitable as decoder constants.

| Version | Entry arguments in SysV order | Lists | Entry stride | Main bytes | Call sites (indirect subset) | Clock calls | History calls |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 2.1.28 | array, bool, iterator | 68 | `0x58` | `0x6685` | 297 (13) | 136 | 68 |
| 2.0.77 | array, bool, iterator | 68 | `0x58` | `0x7a61` | 289 (10) | 136 | 68 |
| 1.1.110 | array, iterator | 60 | `0x20` | `0x44f2` | 262 (11) | 120 | 0 |

The supplied 2.x executables matched the server files byte for byte. The supplied 1.1 executable differs. The main and cold EOL bodies matched after masking external call, jump and RIP-relative displacements identified on the server. All 255 direct calls across those two symbols resolved to the same named callees. This comparison does not establish equivalence of the entire 1.1 binaries.

The 1.1 cold clone adds four direct calls in 34 bytes. These counts describe static instructions. Some paths have separate calls for the last node and the prefetched case. The first complete instructions covering a 14-byte entry jump span 17 bytes on both 2.x builds and 15 on 1.1. A relocatable prologue alone says nothing about whether the body can be replaced.

### Dispatch and simulation work

- **Both 2.x builds** set and clear a LogisticRobot state flag around calls for movement, orders, conditional work and charging in the first list. HeatInterface (zero-based list 43) dispatches through a five-way jump table, does floating-point arithmetic and writes back the result. There is no update call there. Nonempty FlameThrowerExplosion and FlyingTextEntity lists take separate `Logging::logAndAbortOrThrow` paths. Exception landing pads restore temporary state before `_Unwind_Resume`.
- **2.1.28** calls `Lab::performResearch()`, stores its returned status, conditionally deactivates the entity, then conditionally makes a five-argument virtual call on its energy source. The call uses RDI, RSI, RDX, ECX and R8D. **2.0.77** calls `Lab::update()` directly. Both versions call `InfinityInventorySettings::update` with a map, inventory, spoiling flag and an item-stack pointer. One generic `void (*)(void *)` cannot represent these bodies.
- **1.1.110** calls `LogisticRobot::update()` directly. ArtilleryWagon and ArtilleryTurret instead contain state changes, targeting, shooting and sound logic. `Shooter::update` takes arguments in registers and on the stack. Their exception paths run separate cleanup lambdas in the cold clone. Beam performs position calculations inline. SimpleSmoke calls a helper that terminates via the logger.
- **Ordinary calls** include Inserter with only `this` in RDI and Furnace through `CraftingMachine::update()`. AssemblingMachine uses a vtable **byte** displacement of `0x12d8`, `0x12a0` and `0xb20` in table order. Inserter's node is at `+0xb8`, `+0xb8` and `+0xb0` respectively. Projectile's node is at `+0x88`, `+0x90` and `+0x90`. Neither the node adjustment nor the virtual slot is universal.

### Iterator and timing contract

The array address arrives in RDI. Entry `k` starts at `array + k * stride`. Its address is the sentinel, its first word is the head and a node's first word is its successor. Empty means the head equals the sentinel. The iterator address arrives in RDX on 2.x and RSI on 1.1. Its first word holds the live node pointer. The normal call loops publish the head, publish the successor before dispatch, then resume from the iterator after the call. A callback can change the successor. The native epilogue clears the iterator once after the last list. There are compiler-specific exceptions. The inlined 2.x HeatInterface loop carries the successor in a register, and 1.1 HeatInterface carries it across `applySettings`.

Each list clears its double duration and 32-bit visit count before checking for an empty list. Nonempty lists use two `std::chrono::_V2::system_clock::now()` calls. All 196 timer pairs convert the signed difference to double and divide by 1,000,000 to get milliseconds.

- On 1.1 the duration lives at `+0x10` and the count at `+0x18`.
- On 2.x the previous duration at `+0x28` enters the history at `+0x10` even for an empty list. Version 2.0 evicts the oldest entry inline when full before calling `CompactDeque<double>::emplace_back`. Version 2.1 delegates eviction to `CircularBuffer<double>::emplace_back`. The game then clears the duration at `+0x28` and the count at `+0x50`.
- The 2.x Boolean rotates extrema. When true it copies the running maximum from `+0x38` to `+0x30` and the running minimum from `+0x48` to `+0x40`, clearing the two running slots. A completed timed list updates the maximum and the minimum, treating zero as an unset minimum. Both Boolean values run the timers. Calling this a verbose-enable flag would give misleading statistics.

The normal inter-list work consists of history, timing, extrema and counts. No separate per-list verbose recorder call appeared. Keeping Factorio's complete path preserves the collection mechanism for `--benchmark-verbose all`. Actual timings and checksums still require separate validation.

### Options within the patching boundary

Scout already wraps EOL entry and leaves traversal to Factorio. Keep that path available. A possible in-thread experiment would wrap only independently callable, verified function entries and always forward to their original trampolines. Leave EOL and every special case under native control. Start with one direct, single-argument target such as Inserter. Require symbol and instruction agreement, a safe prologue, verified caller and live list context, and unchanged handling of nested calls, exceptions, PGSP recording and tick pinning. Decline ambiguous call sites. Do not retain node pointers across callbacks. A virtual target shared across lists cannot be inferred from its slot alone.

First measure the cost of forwarding with zero hints. Native Inserter already issues 11, 10 and 10 one-ahead T0 hints respectively. A wrapper cannot remove those instructions. Additional one-ahead reads could duplicate native work. Only consider extra hints after a checksum, timing and whole-tick overhead check. A per-entity wrapper has a different cost from replacing the outer loop.

---

## `FA_SCOUT` — Dedicated Self-Calibrating Scout Thread (`src/fa_scout.c`)

Single-threaded `entityUpdate` is often `47%–63%` of a megabase tick while other physical cores sharing the same L3 cache sit idle. `FA_SCOUT` spawns one helper thread that walks ahead of Factorio's `EntityOrderList::update` loop using its own core's MSHRs/load buffers and **zero main-thread inner-loop instructions**.

### Compiled PGSP hints

This experimental path uses the [manual traversal trace](PGSP.md#optional-traversal-trace). Give the compiler the original training profile and its trace, even when testing a different layout. Use a new output file for every combination.

```sh
python3 -B tools/pgsp_plan.py original.pgsp original.pgsp.trace original.plan
python3 -B tools/pgsp_plan.py original.pgsp original.pgsp.trace projected.plan --layout projected.pgsp --mode children
```

Set `FA_PGSP_REPLAY=projected.pgsp FA_SCOUT=1 FA_SCOUT_PLAN=projected.plan FA_STATS=1` for the second example. The replay file must match the layout used at compilation. Use a fresh process for each save. The profile format does not identify a save or a mod set.

- The compiler pairs visits by surface, list, ordinal and primary or child role across the first and last captured EOL samples. It merges the two passes by parent position. Default `--mode residual` skips successive forward slots in each stream. `--mode all` retains forward runs and `--mode children` restricts the plan to children. All modes suppress immediate repeats. Each hint targets the slot's first cache line. The compiler limits plans to 64 surfaces and 4,194,304 hints.
- The loader checks the replay and plan CRCs, sorted references, bounds and unique stream positions. It retains a read-only index. Minting a slab publishes pool-relative lines using its actual stride and color. Recycling the slab clears its entries. A hint can be stale if a slot changes hands inside a live slab.
- The EOL owner compares list counts before entering the original update. Fewer than 128 entities, more than 25% aggregate count deviation, or multiple plausible surfaces skip the job. The helper issues range-checked prefetch instructions only. It never follows the iterator or reads predicted objects. Cancellation is checked every 16 entries. The first call is limited to one lead window. Subsequent calls use the surface's smoothed duration to pace the stream.
- Use manual PGSP replay with a single Scout in mode 1 or 2. Manager walks, dual Scout, the child pipeline, keep-alive, fill-buffer probing and mode 3 are incompatible. A rejected file or configuration disables Scout. `FA_SCOUT_CHILDREN` does not filter a compiled plan. The existing tuner can still turn Scout off. Inspect `[FA SCOUT PLAN]` for total hints, hints issued, unavailable slots and unmatched surface calls.

### Experimental child prefetch pipeline

With `FA_SCOUT_PIPE=1`, Scout requests the entity body first and reads its child pointers after visiting eight more entities. Each list has a separate queue. Scout drains the remaining entries at the sentinel and discards queued work when it skips ahead. The existing page checks run again before reading a queued object's fields.

`FA_SCOUT_PIPE=2` uses the same queue but limits body hints to the first line and lines containing child pointers. It skips the list node's line, combines duplicate field hints and fetches only the first line of each distinct child target. It never follows a child to a deeper object. Both modes charge the estimated full plan against the lead window, so reducing the number of hints does not automatically increase the distance in entities. The automatic tuner can still change that window or turn Scout off.

These options affect only single-threaded Scout prefetch hints on uniform entity lists. Demand-load mode, two-Scout operation, manager walks and body-only mode keep their original behavior. `FA_STATS=1` reports the effective pipeline as `pipe=` and the tuner's decision as `auto=`.

### Experimental Scout fill-buffer budget

With `FA_FB_BUDGET=1`, the single Scout thread measures the issue time of 1–32 hints on warm and flushed private cache lines after startup pinning. It looks for three consecutive burst sizes where the median penalty exceeds one third of a cold load. A flat ramp, unavailable CLFLUSH or an implausible latency leaves issuing uncapped. The result estimates issue pressure. It cannot count live hardware misses.

On a sustained slowdown, Scout reserves groups of two or three hints per entity and lets each group expire after one estimated miss latency. The window stays at least five hints below the estimated capacity. When the window fills, Scout skips hints and continues walking. Body and child hints share one allowance. Lead accounting still charges all the lines the ordinary walker would have requested, including the same child validation.

For a reproducible capped comparison, `FA_FB_BUDGET=2` skips the probe and allows three hints per entity and six per 256 TSC ticks. Compare with `0` using the same fixed lead, `FA_SCOUT_AUTO=0`, `FA_SCOUT_PIPE=0`, and the same PGSP layout. Include a separate Scout-off reference. Both policies apply only to single-Scout entity list prefetching. Manager walks, control behaviors, dual Scout, the child pipeline and demand loads keep their existing behavior.

With `FA_STATS=1`, inspect `[FA SCOUT FB]` for the effective mode, estimated knee, latency, burst, window, allowed versus nominal hints and number of entities throttled by a full window. A zero burst means no cap was applied. A fixed cap has no measured knee.

### Experimental low-power waits

`FA_SCOUT_WAIT=1` lets each Scout monitor its job counter during the roughly 30 µs idle interval between surfaces. It uses `UMONITOR/UMWAIT` on CPUs advertising WAITPKG or `MONITORX/MWAITX` on CPUs advertising MONITORX. Otherwise it keeps the normal `PAUSE` loop. Early wakes share the original deadline. Once it expires, the worker takes the usual futex path. Pacing inside active walks is unchanged.

With `FA_STATS=1`, check `[FA SCOUT WAIT]` for the selected mode and number of hardware waits issued per worker. The count includes early returns and does not measure time in a low-power state. For a comparison, hold Scout lead and placement fixed and vary only `FA_SCOUT_WAIT`.

Hardware waits showed no consistent whole-tick gain across the six saves on the Ryzen 5 5500 and Core i7-12700KF. The option defaults to `0`. [Benchmark results](BENCHMARKS.md#scout-hardware-waits-and-keep-alive-hints-2026-12-22)

### Experimental keep-alive hints

`FA_KEEPALIVE=1` reuses Scout's entity list calibration samples. A field that points to the same validated allocation at least eight times contributes the allocation's first cache line. Candidates follow the existing child filters, including the slot size limit of less than 4 KiB. Scout keeps up to 2,048 distinct lines (128 KiB of targets) across lists. This needs no extra recording pass or profile change.

Scout rotates through up to 16 lines at the start of a surface walk and roughly every 4 MiB of nominal prefetch traffic at pacing checks. It checks the pool bounds and page bitmap before issuing each `PREFETCHT2`. An address can be reused after calibration, so Scout never dereferences a saved address. These hints do not advance the lead counter. The hardware decides whether to fetch or retain a line.

With `FA_STATS=1`, inspect `[FA SCOUT KEEP]` for eligibility (`active`), distinct lines, hints issued and stale or out-of-range hints skipped. A run with zero hints did not exercise the optimization. Compare against the same fixed lead with `FA_KEEPALIVE=0`.

On the Ryzen 5 5500, keep-alive improved median UPS by 0.64% on `clux` versus fixed-lead Scout and was faster in all three 2,000-tick pairs. Steady-state validation is pending, and the option defaults to `0`. [Benchmark results](BENCHMARKS.md#scout-hardware-waits-and-keep-alive-hints-2026-12-22)

### Key Properties
- **Tick-1 speedup without PGSP:** `+4.75%–5.96%` over `base` on Factorio 2.1.28 and `+0.97%–3.01%` over `base` on Factorio 1.1.110 SE with no profile recording needed.
- **Stacks synergistically with PGSP:** Beats hardcoded `r3_all` (`FA_EOL_OPT=1`) on all 4 Factorio 2.1.28 megabases (`+0.58%` to `+3.46%`).
- **Auto-calibrated per-list child prefetching:** On first sight of each list `k`, `fa_calibrate_list_plan()` samples up to 64 live entities via `page_metas` to discover exact `node_off` (e.g., `+0xb8`, `+0x88` for `Projectile`, `+0xc8` for `CargoPod`, `+0xb0`/`+0x90` on 1.1), `body_bytes`, up to 6 high-cardinality child pointer offsets, and 2-hop sub-pointers. After 16 runs it re-calibrates once and locks.
- **Hardware-agnostic CPU & cache adaptation:**
  - Scans `/sys/devices/system/cpu/cpu<N>/cache/index{0..7}/level` dynamically to find L2 and L3 sizes and `shared_cpu_list` (never hardcodes `index3`).
  - Pins to a **strict non-sibling physical core sharing the same L3** as the main thread, preferring highest `cpuinfo_max_freq` (P-cores on hybrid Intel CPUs) and primary SMT threads. Gracefully disables (`cpu=-1, runs=0`) if no valid peer exists (e.g., 1-core VMs or `taskset -c 0` / SMT-sibling-only `taskset -c 0,6`).
  - Checks main-thread CPU migration every 64 calls and dynamically re-pins if the OS moves the main thread to another CCD/L3 or onto the scout's physical core. Repinning preserves the current trial or selected lead fraction and recomputes its distance for the new L3 size. A manual lead stays fixed.
  - Sizes its 2-way LRU `*iter_ptr` pacing hash table (`scout_ht`) dynamically to fit `<= L2 / 2` (e.g., `256 KiB` on Zen 3 512 KiB L2 / 16 MiB L3).
  - Calibrates its `~30 µs` grace spin via `clock_gettime(CLOCK_MONOTONIC)` on startup before sleeping via `futex` during multi-threaded phases.
  - Skips tiny surfaces (`< 128` total entities) for 63 of 64 ticks using a race-free sum of Factorio's own per-list counts after each `EntityOrderList::update` returns.

---

## `FA_CB_OPT` — Batched AMAC Pipeline (`src/fa_cb.c`)

Replaces `ControlBehaviorManager::update` on Factorio `2.0` and `2.1+` with a batched, 3-stage software-prefetch pipeline:

- **Atomic batching (`FA_CB_BATCH=64`):** Cuts cross-core `lock xadd` contention by 8× vs Factorio's default batch size of `8`.
- Each worker copies the decoded layout once per update. Consecutive behaviors with the same vtable reuse the previous lookup. A 128-entry thread-local cache stores the pointer adjustment and direct jump target in 32-byte entries. Unresolved thunk targets fall back to virtual dispatch.
- With the default distances, Stage 0 prefetches the behavior pointer 16 items ahead. Stage 1 prefetches its body 10 items ahead. The installer selects a specialized worker once for the configured mode and hints. Mode 1 uses `prefetcht0` and mode 2 uses `prefetchnta` for body reads. It targets the decoded red and green wire fields, issuing one hint when they share a cache line. Stage 2 prefetches the networks four items ahead. A disconnected wire uses the behavior address as a safe fallback.
- Each worker reserves a fixed 128-slot dispatch ring. For `D2 < 32`, the index wraps within the first 32 slots. A batch with at most `D1` items uses virtual dispatch. Mode 3 always uses that path.
- During [manual PGSP recording](PGSP.md#clock-and-sampling), worker zero samples the control vector once before taking batches.

On Factorio `1.1` (which has no `ControlBehaviorManager::update`), `FA_CB_OPT` automatically stays `on=0`.

### Mode 2 prefetch hints

Stage 0 prefetches just the behavior with `prefetcht0`. We removed speculative wire hints after they increased CB time on all four saves on both CPUs in the [Patch 3 comparison](BENCHMARKS.md#patch-3-interleaved-comparison). At batch 64 and `16/10/4`, the Ryzen 5 5500 did best with `FA_CB_PREFETCHW=0` and the Core i7-12700KF with `FA_CB_PREFETCHW=1`. The write hint changed average UPS by less than 0.4% on either CPU over two repetitions per save.

For `GenericOnOffControlBehavior`, Stage 1 targets the base, red and green wire fields, `+0x100`, `+0x180` and `+0x1c0`. Mode 2 defaults to replacing the final read hint with `prefetchw` at the decoded state byte. Set `FA_CB_PREFETCHW=0` to keep all six read targets.

The installer requires CPU support for PRFCHW and a decoded state offset in `0x1c0..0x1ff` at least 64 bytes after each wire field. Otherwise it keeps the read at `+0x1c0`. The two offsets can occupy different physical cache lines on an unaligned base. The write worker always targets the actual state byte. Neither worker tests the write setting inside the loop.

With `FA_STATS=1`, check `cb=2(b=64,16/10/4,on=1)` for the active detour and distances. The following `cbw=1(state=0x1d8)` indicates an installed write worker and its decoded offset. A disabled or unavailable write hint reports `cbw=0`.

---

## Usage

### Zero-Profile Tick-1 Mode (No PGSP Recording Needed)
```bash
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_SCOUT=1 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

### Full Stacked Mode (with PGSP v2 Profile)
```bash
FA_PGSP_REPLAY=/path/to/save.pgsp \
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_SCOUT=1 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

### Auditing Auto-Discovery & Calibrated Lists
Run once with `FA_STATS=2` to see `[FA DISCOVER]`, `[FA SCOUT]` (`cpu`, `l2`, `l3`, `ht`, `lead`, `cal`, `runs`, `ents`, `waits`, `resyncs`, `repins`), and per-list `[scout k=...]` discovered offsets:
```bash
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_SCOUT=1 FA_STATS=2 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 200 --benchmark-runs 1
```

---

## Environment Variables

### `FA_SCOUT` (Entity Prefetch Thread)
| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_SCOUT` | `0` | Dedicated L3-pinned scout prefetch thread on `EntityOrderList::update` (`0`=off, `1`=`prefetcht0`, `2`=`prefetcht2`, `3`=demand load). |
| `FA_SCOUT_LEAD_KB` | `0` *(auto)* | Scout lead window in KiB (`0`=auto `L3/16`, clamped `[256, 4096]` KiB; `1024 KiB` on 16 MiB L3). |
| `FA_SCOUT_AUTO` | `1` | Hardware-agnostic online main-thread `rdtsc` A/B auto-tuner across `{off, L3/32, L3/16, L3/8}` when `FA_SCOUT_LEAD_KB=0` (warmup 32 ticks, 2×4×16=128 ticks, re-arms every 16,384 ticks) plus per-surface lag backoff. Automatically turns Scout `off` on saves/CPUs where it contends with L3/DRAM (e.g., turning `1.1.110 SE` `fse` on i7-12700KF from `-2.83%` to `+4.40%`). |
| `FA_SCOUT_CHILDREN` | `1` | Prefetch auto-calibrated 1-hop/2-hop entity child pointers (`1`) or entity bodies only (`0`). |
| `FA_SCOUT_PLAN` | *(unset)* | Read a [compiled hint stream](#compiled-pgsp-hints) paired with a manual PGSP replay file. |
| `FA_SCOUT_PIPE` | `0` | Experimental single-Scout pipeline. Set to `1` to delay child reads by eight entities on calibrated uniform lists, or `2` to also reduce the number of lines fetched. Requires `FA_SCOUT=1` or `2`, `FA_SCOUT_THREADS=1` and child prefetching. |
| `FA_FB_BUDGET` | `0` | Experimental Scout hint cap. Set to `1` for the startup probe or `2` for a fixed cap. Requires `FA_SCOUT=1` or `2`, `FA_SCOUT_THREADS=1` and `FA_SCOUT_PIPE=0`. |
| `FA_SCOUT_WAIT` | `0` | Set to `1` to use bounded hardware waits between jobs on supported CPUs. |
| `FA_KEEPALIVE` | `0` | Set to `1` to refresh shared headers. Requires `FA_SCOUT=1` or `2`, one Scout, child prefetching, `FA_SCOUT_PIPE=0` and `FA_FB_BUDGET=0`. |
| `FA_SCOUT_CPU` | `-1` *(auto)* | Pin scout thread to a specific logical CPU (`-1`=auto non-sibling physical core sharing L3 with the main thread, or the last allowed L3-peer CPU when `FA_PIN_THREADS>0`). |
| `FA_SCOUT_MGR` | `0` | Opt-in bitmask for time-paced manager prefetching (`bit 0`=`ElectricNetworkManager`, `bit 1`=`FluidFlowManager`; `0..3`). |
| `FA_SCOUT_THREADS` | `1` | `1`=single scout thread; `2`=dual-scout split pipeline (Scout 0 prefetches bodies, Scout 1 chases 1/2/3-hop children via 4096-entry SPSC ring or handles `FluidFlowManager`). Recommended mainly for `1.1 SE` or `8C+`/large-L3 CPUs (`-0.7%` to `-2.1%` on 6C/12T `2.1.28`). |
| `FA_SCOUT_CPU2` | `-1` *(auto)* | Pin second scout thread to a specific logical CPU (`-1`=auto second distinct non-sibling physical core sharing L3). |

### `FA_PIN_THREADS` (Tick Thread & Prefetcher CPU Pinning)
| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_PIN_THREADS` | `0` | `0`=off; `1`=pin the active tick thread to one core, move all other game threads to the remaining CPUs of the process, and place `FA_SCOUT` on `FA_SCOUT_CPU` (or the last allowed L3-peer CPU when auto); `2`=also confine other game threads to the tick thread's L3 cache domain (e.g., X3D CCD0 without needing external `taskset`). |
| `FA_MAIN_CPU` | `-1` *(auto)* | Explicit logical CPU for the active tick thread (`-1`=auto primary SMT thread with largest L3, highest CPPC/preferred-core rank or max frequency, avoiding CPU 0). |

### `FA_CB_OPT` (`ControlBehaviorManager` Pipeline)
| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_CB_OPT` | `0` | `ControlBehaviorManager::update` batched AMAC prefetch detour (`0`=off, `1`=`prefetcht0`, `2`=`prefetchnta` body reads with `prefetcht0` for pointers and networks, `3`=batch only). |
| `FA_CB_PREFETCHW` | `1` | Enable the [mode 2 state write hint](#mode-2-prefetch-hints) when supported. Only `1` enables it. |
| `FA_CB_BATCH` | `64` | Work batch size per worker thread (`8`–`128`) for `FA_CB_OPT`. |
| `FA_CB_D1`..`FA_CB_D3` | `16`/`10`/`4` | Pipeline lookahead distances for Stages 0–2 in `FA_CB_OPT`. |

---

## See Also
- [README.md](README.md) — Core allocator architecture, build/test instructions, and base environment variables
- [PGSP.md](PGSP.md) — Profile-Guided Deterministic Slot Placement (`FA_PGSP_*`)
- [BENCHMARKS.md](BENCHMARKS.md) — Round 5 universal benchmarks and `10k→36k` steady-state deep dive
- [CHANGELOG.md](CHANGELOG.md) — Optimization history and pruned experiments
