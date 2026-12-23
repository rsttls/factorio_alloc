# Profile-Guided Deterministic Slot Placement (`PGSP` v2)

PGSP is an opt-in, two-pass layout optimizer in `factorio_alloc` that turns pointer-chasing across Factorio's entity, control-behavior, and transport-line lists into nearly sequential DRAM streaming.

- **Pass 1 (`FA_PGSP_RECORD`)** samples active entity traversal order and hot child pointers during a short benchmark run (zero hardcoded offsets; works across Factorio **1.1, 2.0, and 2.1+**).
- **Pass 2 (`FA_PGSP_REPLAY`)** is **pure `LD_PRELOAD` with zero binary patching**. It pre-sizes matched arenas during save load and places objects deterministically into their profiled hot → warm → cold slots.

See [README.md](README.md) for the core allocator, [PREFETCHING.md](PREFETCHING.md) for `FA_SCOUT` and `FA_CB_OPT`, and [BENCHMARKS.md](BENCHMARKS.md) for measured speedups.

---

## How It Works

### 1. Universal Cross-Version Discovery (Zero Hardcoded Offsets)
When `FA_PGSP_RECORD` is set, `factorio_alloc` resolves target hooks at startup from `.symtab` and decodes struct offsets directly from machine code (see [PREFETCHING.md](PREFETCHING.md) for decoder details):

- **`EntityOrderList::update`** — supports both Factorio `1.1` (2-arg ABI, `stride=0x20`, `count=+0x18`) and `2.0`/`2.1+` (3-arg ABI, `stride=0x58`, `count=+0x50`).
- **`ControlBehaviorManager::update`** — Factorio `2.0`/`2.1+` (can drive the tick counter when it runs before the first entity update; decodes `begin`, `end`, `GenericOnOffControlBehavior` delta, and `red`/`green` `CircuitNetwork` offsets).
- **`TransportLineManager::update`** — supports both `2.0`/`2.1+` and `1.1` (`TransportLineUpdateState::update`, which also serves as the tick counter on `1.1` where `ControlBehaviorManager` does not exist).

Every profile embeds the executable's `NT_GNU_BUILD_ID` (or a synthesized `nobid-<entry>-<size>` fingerprint when absent, as on Factorio 1.1). `FA_PGSP_REPLAY` strictly rejects mismatched profiles so a profile from one Factorio binary is never applied to another.

### 2. Two-Pass Primary-Then-Children Recording

#### Choosing the map

Set `FA_PGSP_RECORD` to a new output path and load the target save. **The last map loaded before a clean exit supplies the samples.** Quit directly from that save. Loading another map, including a menu simulation that calls `Map::loadData`, starts a new window. There is no save-name detection.

The allocator assigns ordinals from process startup because replay consumes allocations in that order. The recording hook clears the previous map's snapshot, ranks, trace, pending BFS work and calibration on entry to `Map::loadData`. It counts simulation ticks only after the load returns. This keeps menu time out of the save's sampling window while retaining allocations made during loading. Use the same startup sequence for replay. A direct load in a fresh process is easiest to reproduce.

With `FA_STATS=1`, check the hooks line for `mapload=1`. If the hook is unavailable, the recorder warns and counts from process startup. In that case, load the save directly. Exiting without any eligible arenas leaves the output path untouched and prints a warning.

#### Clock and sampling

On 2.x the first control-behavior or entity-list callback selects the clock. The entity-list fallback counts a new tick when a surface repeats. If control behavior stops running, the next repeated surface takes over for the rest of that recording. With `FA_CB_OPT` enabled, worker zero records control behaviors before the optimized update. If the detour is off or unavailable, PGSP tries to wrap the original update.

Set `FA_PGSP_STEP=1` on 2.x to use the `Scenario::updateStep` hook shared with thread pinning. If the hook fails, PGSP retains the normal clock. Factorio 1.1 uses transport-line updates. Check `clock=` and `ticks_seen=` with `FA_STATS=1`.

Fixed sampling can miss objects that wake periodically. For example, ticks 50, 60 and 70 all end in zero. With `FA_PGSP_ROTATE=1`, the default window samples ticks 50, 63, 76, 89, 92, …, 1050. Both schedules take 101 samples. Rotation advances by three positions per interval, or by one for strides divisible by three, so it visits every phase. If the last interval is short, the sample is capped at `FA_PGSP_END`. Record a new profile to try this option. Replay needs no additional flag.

Inside each sampled tick (`FA_PGSP_START..FA_PGSP_END` once per `FA_PGSP_STRIDE` interval), PGSP records in two separate passes so child pointers never scramble primary traversal order:

- **Pass 1 (Wave 0 — primary lists):** Walks the active intrusive lists in `EntityOrderList`, `ControlBehaviorManager`, and `TransportLineManager` in exact simulation order.
- **Pass 2 (Wave 1 — auto-calibrated children, `FA_PGSP_HOPS=0`, default):**
  - Uses the shared 64-entity object-graph auto-calibrator (`fa_calibrate_list_plan`) to discover up to 6 high-cardinality owned/target child pointer offsets (plus 2-hop sub-pointers) per list, rejecting `std::vector` trailing pointers and shared hubs (`Surface`, `ForceData`, `Prototype`, etc.).
  - For `TransportLineManager`, allows same-arena `inner_off == 0` pointers so neighbor lines (`outl`/`inl`) are captured while skipping intrusive sibling links.
  - For `ControlBehaviorManager`, performs multi-sample `CircuitNetwork` child-offset auto-discovery (up to 32 distinct red/green networks) to capture signal arrays (`loadFlatMap`).

Each recorded arena is packed in **frequency-tiered order**:
1. **Hot** (`hits >= max_hits / 2`) in primary traversal order
2. **Warm** (`1 .. hot_thresh - 1`)
3. **Cold** (`0` hits during the sampling window)

### 3. Wave-0 Protection & Wave-1+ RAM-Aware Sparsity Filtering
Not every arena referenced by a child pointer is worth pre-allocating inside a limited `1 GiB` HugeTLB budget:

- **Wave-0 primary arenas (`pgsp_has_w0`) are always emitted.** Even low-density primary arenas like `TransportLine` (`1.9%–3.7%` active across `297–517 MiB` on megabases) deliver some of the largest PGSP compaction gains.
- **Wave-1+ child-only arenas** must have at least `64` hot objects (`hcnt >= 64`) and pass RAM-aware sparsity thresholds (`>100 MiB` dropped if `<5%` active and `hcnt < 2048`; `>10 MiB` dropped if `<2%` active and `hcnt < 1024`) so giant passive arenas (`ResourceEntity`, `Surface::Chunk`, etc.) never evict hot entities from `1 GiB` HugeTLB pages.

### 4. Generic N-Hop BFS Mode (`FA_PGSP_HOPS=1..6`, Opt-In)
Setting `FA_PGSP_HOPS` to `1..6` switches recording to a wave-by-wave Breadth-First Search live-slot pointer scanner over every 8-byte word up to `FA_PGSP_SCAN_MAX` bytes, using `std::vector` pointer-pair filtering and fan-in hub capping (`FA_PGSP_HUB_CAP`).

In practice, `FA_PGSP_HOPS=0` (auto-calibrated 1/2-hop Pass 2) is slightly faster and produces smaller profiles, so it remains the default.

---

## Usage

### Pass 1 — Record a Profile

Read [Choosing the map](#choosing-the-map) before recording interactively. The default window ends at tick 1050 after the load.

**Factorio 2.0 / 2.1+**
```bash
FA_PGSP_RECORD=/path/to/save.pgsp \
FA_PGSP_START=50 FA_PGSP_END=1050 FA_PGSP_STRIDE=10 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1100 --benchmark-runs 1
```

**Factorio 1.1 (e.g., Space Exploration):**
```bash
FA_PGSP_RECORD=/path/to/fse.pgsp \
FA_PGSP_START=50 FA_PGSP_END=1050 FA_PGSP_STRIDE=10 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --mod-directory ./mods --benchmark saves/fse.zip --benchmark-ticks 1100 --benchmark-runs 1
```

Add `FA_STATS=1` during recording to inspect the `[FA DISCOVER]` and `[FA PGSP] recorded ...` summary lines. Typical profile sizes with `FA_PGSP_HOPS=0` are `21–47 MiB` for 2.1.28 megabases and `24–27 MiB` for 1.1.110 SE.

### Pass 2a — Replay as Pure `LD_PRELOAD` (Zero Binary Patching)
```bash
FA_PGSP_REPLAY=/path/to/save.pgsp \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

### Pass 2b — Replay Stacked with Prefetching & Huge-Page Code Remapping
```bash
FA_PGSP_REPLAY=/path/to/save.pgsp \
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_SCOUT=1 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```
*(On Factorio 1.1, `FA_CB_OPT=2` safely stays `on=0` because `ControlBehaviorManager::update` does not exist; `FA_HUGE_TEXT`, `FA_SCOUT=1`, and `FA_PGSP_REPLAY` all activate automatically.)*

### Long-Run Stability
On Factorio 2.1.28 across four megabases, a single 2,000-tick profile maintained its speedup over `36,000` ticks (`0..10k` vs subtracted `10k→36k` steady-state) with only **`0.01–0.55 pp`** drift — see [BENCHMARKS.md](BENCHMARKS.md).

---

## Environment Variables

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_PGSP_RECORD` | *(unset)* | Output path for Pass-1 PGSP v2 recording (`.symtab` + auto-decoded offsets across Factorio 1.1, 2.0, 2.1+). |
| `FA_PGSP_REPLAY` | *(unset)* | Input path for Pass-2 PGSP v2 replay (pure `LD_PRELOAD`, zero binary patching, strictly BuildID-verified). |
| `FA_PGSP_TIGHT` | `0` | Experimental manual replay. Set to `16` or `32` to round new streaming arenas to that byte quantum. Reuse the same v2 profile for both runs. |
| `FA_PGSP_TRACE` | `0` | Capture the first 1–8 sampled ticks in an [optional traversal trace](#optional-traversal-trace) during manual two-pass recording. |
| `FA_PGSP_STEP` | `0` | Request the shared scenario-step recording clock on 2.x. |
| `FA_PGSP_START` | `50` | First recording tick after load to snapshot arena ordinals and begin sampling. |
| `FA_PGSP_END` | `1050` | Last recording tick to sample, inclusive. |
| `FA_PGSP_STRIDE` | `10` | Tick interval between PGSP samples. |
| `FA_PGSP_ROTATE` | `0` | Experimental recording only. Set to `1` to vary the sampled tick within each stride interval, keeping the sample count and profile format unchanged. |
| `FA_PGSP_CHILDREN` | `1` | Enable Pass-2 child-pointer chasing (auto-calibrated 1/2-hop + multi-sample `CircuitNetwork` when `FA_PGSP_HOPS=0`). |
| `FA_PGSP_HOPS` | `0` | Generic struct-offset-free N-pass BFS live-slot pointer scanner (`0`=auto-calibrated Pass 2, `1`–`6`=BFS hop depth). |
| `FA_PGSP_HUB_CAP` | `32` | Per-sample fan-in threshold above which shared hubs are skipped during BFS expansion (`wave >= 2`). |
| `FA_PGSP_INNER_MAX` | `0` | Maximum inner-object byte offset accepted by the BFS slot resolver (`0`=exact slot starts only). |
| `FA_PGSP_SCAN_MAX` | `4096` | Maximum slot size (bytes) scanned by BFS during `FA_PGSP_RECORD` (`64`–`65528`). |
| `FA_PGSP_EXT` | `0` | Opt-in Wave-0 recording for `ElectricNetworkManager::update` (incl. `2.1+` `ESG::members`) and `FluidFlowManager::update`. Recommended on saves that fit in `1 GiB` HugeTLB pages (e.g., `+0.55%–+0.68%` on Factorio `1.1.110 SE`); left `0` by default because saves spilling past `6 GiB` HugeTLB (`2.1.28` megabases) lost `-0.88%` to `-1.31%` when extra electric/fluid arenas displaced hotter EOL/CBM slabs. |
| `FA_PGSP_COLD_TIER` | `0` | Place unranked/cold PGSP slabs in a separate region behind hot pages (`0`=off, `1`=on; note: caused `-0.27%` regression on 2.1.28 when spilling past 1 GiB HugeTLB). |
| `FA_PGSP_CHUNK` | `0` | Universal 2D spatial Morton Chunk packing (`Chunk::Chunk(Surface&, ChunkPosition const&)`, hot/1-ring warm/cold tiers sorted per surface by Morton Z-order). |
| `FA_PGSP_HOT_SLICE` | `0` | Opt-in hot-first HugeTLB zone packing on replay (`1`=gap-free 2-zone packing `[0..zone1)` hot + contiguous `[zone1..)` rest; `2`=legacy 3-zone). Kept `0` default after `3×2000` dual-server testing showed mixed results (`-0.08%` to `-0.98%` on several saves). |

### Tight packing experiment

Manual replay considers classes of at least 256 B with at least 16 MiB profiled and 1 MiB ranked. The first request that promotes the arena sets the stride. A power-of-two result gets one extra quantum, so a 512 B request can use 528 B or 544 B. The allocator keeps the original class when rounding would save no space or when an explicitly over-aligned request promotes the arena. Recording keeps the original layout.

Larger or incompatible aligned requests use the original nursery and consume their own replay ordinal. With `FA_STATS=1`, compare matched and completed counts and check each `[FA PGSP TIGHT]` line for the stride, actual placements, and skipped ordinals. Missing lines mean no arena qualified. Start with `FA_SCOUT=0 FA_PGSP_HOT_SLICE=0` so Scout pacing and reserved zone sizes do not affect the comparison.

---

## Checking sampling coverage

To evaluate a sampling change, record the same save twice with the same build and settings, changing only the sampling option. Make a third recording over a later window. For example, compare fixed and rotating samples from ticks 50–1050 against every tick from 1051–1151. Use at least 1,200 benchmark ticks for all three recordings.

```bash
python3 tools/pgsp_coverage.py fixed.bin rotating.bin later.bin
python3 -B -m unittest discover -s tools
```

The Python 3 tool compares v2 profiles offline. It counts a later-active allocation as missed when its earlier target fell outside both the hot and warm slots. **Recovered** counts misses avoided by the candidate, and **lost** counts new misses. The denominator includes only arenas present in all three profiles with matching allocation site, slot size and ordinal count.

Use the same save and executable for all recordings. Profiles identify the executable but do not identify the save. Even when counts match, allocation order can vary between runs. Treat this as an estimate and measure whole-tick replay time separately.

## Experimental offline workflow

1. Follow [Pass 1](#pass-1--record-a-profile) with a fresh `FA_PGSP_RECORD=original.pgsp`, `FA_PGSP_HOPS=0`, `FA_PGSP_TRACE=3` and `FA_STATS=1`. On 2.x, add `FA_PGSP_STEP=1` to request the scenario step clock. On 1.1, the recorder uses the transport line clock when discovered. Check `clock=`, `ticks_seen=`, the recorded arena count and the trace stats. Projection only requires the profile. The solver and hint compiler need at least two complete trace samples.
2. From the repository root, build candidates with Python 3. Use a fresh output path for each command.

   ```sh
   python3 -B tools/pgsp_project.py original.pgsp projected.pgsp
   python3 -B tools/pgsp_solve.py original.pgsp original.pgsp.trace solved.pgsp
   python3 -B tools/pgsp_solve.py original.pgsp original.pgsp.trace combined.pgsp --project
   python3 -B tools/pgsp_plan.py original.pgsp original.pgsp.trace combined.plan --layout combined.pgsp
   ```

   The last command requires a produced `combined.pgsp`. Omit `--layout` to compile hints for `original.pgsp`. The layout tools can skip writing when they find no qualifying changes, and the hint compiler can skip writing when it finds no usable surface.

3. Use [Pass 2a](#pass-2a--replay-as-pure-ld_preload-zero-binary-patching) with the selected v2 file as `FA_PGSP_REPLAY`. Check the replay stats with `FA_STATS=1`. For compiled hints, set `FA_SCOUT=1` and `FA_SCOUT_PLAN` to the plan compiled for that exact file. See [compiled Scout options and diagnostics](PREFETCHING.md#compiled-pgsp-hints).

Keep the save, game build, mods and allocator settings fixed. A profile identifies the game build and a plan identifies the replay file. Compare actual tick checksums and UPS with the working original profile before adopting a candidate.

### Cross-arena projection

Run `python3 -B tools/pgsp_project.py original.pgsp projected.pgsp` offline. Omit the output to inspect matches. The tool writes a new v2 file only when slots move. Use that file directly with `FA_PGSP_REPLAY`. There is no replay flag or extra allocation path.

The tool looks for two arenas with similar ordinal counts (within 64) and different coverage. It first aligns the ends of the streams and checks successive destination ranks in source order. When that fails, it can learn different shifts within 1,024-ordinal blocks using irregular pairs, reserving one pair in four for validation. Local predictions stay between observed endpoints, and crossing spans or ambiguous sources are rejected. Use `--global-only` to isolate the first method. Only the predicted unranked ordinals exchange their existing slots. All hot, warm and unrelated cold assignments are preserved, so the coverage tool will report unchanged classifications.

### Optional traversal trace

Set `FA_PGSP_TRACE=3` with a manual `FA_PGSP_RECORD=original.pgsp` and `FA_PGSP_HOPS=0`. Values 1 through 8 select the number of initial sampled ticks to capture. The allocator also writes `original.pgsp.trace` beside the ordinary profile. BFS does not generate traces. The log reserves up to 256 MiB, commits on demand, and discards the incomplete sample if it hits the cap. Check `trace events=` and `capped=` under `FA_STATS=1`. Each trace is paired with the exact training file using CRC-32. Use a fresh output name per recording.

PGT1 stores visits before duplicate suppression, grouped by sample, surface and entity list or manager. Each visit contains the entry index, allocation ordinal, traversal wave, final minimum wave and position within an entity list. Children carry their parent's position. Surface markers hold list counts. The log omits addresses, filtered arenas and Morton-ordered chunks. The events describe traversal order. Hardware cache misses are not sampled. The trace also feeds [compiled Scout hints](PREFETCHING.md#compiled-pgsp-hints).

### Multi-consumer layout solver

Run `python3 -B tools/pgsp_solve.py original.pgsp original.pgsp.trace solved.pgsp`. Use a trace with at least two samples. The last sample is reserved for validation. The solver builds a weighted directed graph of consecutive visits for each arena, hot/warm tier and minimum wave. It joins the strongest edges first, rejects cycles and breaks ties by original slot. Each window spans 65,536 slots to bound graph memory. Only shared objects and their neighboring streams in qualifying windows participate.

The score rewards forward adjacency, reverse adjacency and distances under 4 KiB and 16 KiB. An ordering must improve the weighted score on both training and validation without lowering the primary entity walk score on either. These are layout scores. Measure UPS separately. The command produces a new v2 file only if a group passes. Unvisited and cold slots stay fixed. Add `--project` for the combined layout. Both algorithms read the original training profile and modify disjoint sets of slots.

## See Also

- [README.md](README.md) — Core allocator architecture, build/test instructions, and base environment variables
- [PREFETCHING.md](PREFETCHING.md) — Universal binary discovery, `FA_SCOUT`, and `FA_CB_OPT`
- [BENCHMARKS.md](BENCHMARKS.md) — Round 5 universal benchmarks and `10k→36k` steady-state deep dive
- [CHANGELOG.md](CHANGELOG.md) — Optimization history and pruned experiments
