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
- **`ControlBehaviorManager::update`** — Factorio `2.0`/`2.1+` (also drives the tick counter; decodes `begin`, `end`, `GenericOnOffControlBehavior` delta, and `red`/`green` `CircuitNetwork` offsets).
- **`TransportLineManager::update`** — supports both `2.0`/`2.1+` and `1.1` (`TransportLineUpdateState::update`, which also serves as the tick counter on `1.1` where `ControlBehaviorManager` does not exist).

Every profile embeds the executable's `NT_GNU_BUILD_ID` (or a synthesized `nobid-<entry>-<size>` fingerprint when absent, as on Factorio 1.1). `FA_PGSP_REPLAY` strictly rejects mismatched profiles so a profile from one Factorio binary is never applied to another.

### 2. Two-Pass Primary-Then-Children Recording
Inside each sampled tick (`FA_PGSP_START..FA_PGSP_END` every `FA_PGSP_STRIDE` ticks), PGSP records in two separate passes so child pointers never scramble primary traversal order:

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

**Factorio 2.0 / 2.1+ (~1,000 ticks recommended):**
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
| `FA_PGSP_START` | `50` | First game tick to snapshot arena ordinals and begin PGSP sampling. |
| `FA_PGSP_END` | `1050` | Last game tick for PGSP sampling. |
| `FA_PGSP_STRIDE` | `10` | Tick interval between PGSP samples. |
| `FA_PGSP_CHILDREN` | `1` | Enable Pass-2 child-pointer chasing (auto-calibrated 1/2-hop + multi-sample `CircuitNetwork` when `FA_PGSP_HOPS=0`). |
| `FA_PGSP_HOPS` | `0` | Generic struct-offset-free N-pass BFS live-slot pointer scanner (`0`=auto-calibrated Pass 2, `1`–`6`=BFS hop depth). |
| `FA_PGSP_HUB_CAP` | `32` | Per-sample fan-in threshold above which shared hubs are skipped during BFS expansion (`wave >= 2`). |
| `FA_PGSP_INNER_MAX` | `0` | Maximum inner-object byte offset accepted by the BFS slot resolver (`0`=exact slot starts only). |
| `FA_PGSP_SCAN_MAX` | `4096` | Maximum slot size (bytes) scanned by BFS during `FA_PGSP_RECORD` (`64`–`65528`). |
| `FA_PGSP_EXT` | `0` | Opt-in Wave-0 recording for `ElectricNetworkManager::update` (incl. `2.1+` `ESG::members`) and `FluidFlowManager::update`. Recommended on saves that fit in `1 GiB` HugeTLB pages (e.g., `+0.55%–+0.68%` on Factorio `1.1.110 SE`); left `0` by default because saves spilling past `6 GiB` HugeTLB (`2.1.28` megabases) lost `-0.88%` to `-1.31%` when extra electric/fluid arenas displaced hotter EOL/CBM slabs. |
| `FA_PGSP_COLD_TIER` | `0` | Place unranked/cold PGSP slabs in a separate region behind hot pages (`0`=off, `1`=on; note: caused `-0.27%` regression on 2.1.28 when spilling past 1 GiB HugeTLB). |

---

## See Also
- [README.md](README.md) — Core allocator architecture, build/test instructions, and base environment variables
- [PREFETCHING.md](PREFETCHING.md) — Universal binary discovery, `FA_SCOUT`, and `FA_CB_OPT`
- [BENCHMARKS.md](BENCHMARKS.md) — Round 5 universal benchmarks and `10k→36k` steady-state deep dive
- [CHANGELOG.md](CHANGELOG.md) — Optimization history and pruned experiments
