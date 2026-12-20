# factorio_alloc

A standalone, zero-dependency Linux `LD_PRELOAD` memory allocator engineered to maximize **Factorio UPS** on large megabases and overhaul mods (Space Exploration, Space Age, Krastorio 2, Pyanodons) while remaining a safe, universal allocator for general programs (`gcc`, `z3`, `python3`, etc.) and older or newer Factorio versions (1.1, 2.0, 2.1.x).

In large Factorio saves, steady-state simulation ticks spend very little time inside `malloc`/`free`—they are overwhelmingly **L3/DRAM latency bound** (often ~0.3–0.4 IPC during pointer-chasing across gigabytes of entities, fluid boxes, belts, and electric networks). `factorio_alloc` reduces TLB pressure, isolates hot entity types from passive map objects and load-time churn, eliminates cache-set aliasing, and optionally supports two-pass profile-guided deterministic slot placement and opt-in prefetch acceleration.

> **Disclaimer:** Everything in this repository has been "vibe coded" using **Google's Gemini Carbon and Gemini Neon**. Treat this as an experimental prototype and proof of concept rather than battle-tested production software. I put this together because AI has recently made huge advancements in math and reasoning—not just in headline releases from Anthropic and other AI companies, but also in what I've seen commercially available models pull off at my university. This might be the fastest allocator for Factorio yet, or there might still be plenty of room to push it even further—nobody really knows, but it turns out modern AI is pretty great at this kind of low-level systems optimization.

See [BENCHMARKS.md](BENCHMARKS.md) for current benchmark results and [CHANGELOG.md](CHANGELOG.md) for optimization history and experiment notes.

## How It Works

1. **Unified 128 GiB Virtual Window + Lazy 1 GiB HugeTLB Fronting (Zero Dependencies):**
   Reserves a 1 GiB-aligned 128 GiB contiguous virtual address range (`MAX_POOL_GB=128`) backed by `2 MiB` THP, automatically reads `/sys/kernel/mm/hugepages/hugepages-1048576kB/free_hugepages`, and lazily overlays `1 GiB` HugeTLB slices (`MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE | MAP_FIXED`, `FA_LAZY=1`) at the front on demand. Factorio only claims the `1 GiB` huge pages it actually touches, spilling seamlessly into `2 MiB` THP for even larger saves. Hot allocator metadata (`meta_pool`, `page_metas`, `pc_table`, and `func_arena_table`) is also `2 MiB`-aligned and backed by `MADV_HUGEPAGE`.
2. **Portable C++ `operator new` Epilogue Unwrapper:**
   Linux Factorio binaries statically link `libstdc++`, funneling almost all C++ allocations through a single `operator new` address. `factorio_alloc` inspects the return-site machine-code epilogue (`test %rax,%rax; je/jne; [add $imm8,%rsp | pop]; ret`) once per unique call site—cached in a `16,384`-entry 4-way set-associative `hash64` table (`wrap_cache`) with wrapper-slot pinning to prevent ASLR/PIE collision thrashing—to unwrap statically linked `operator new` / `operator new[]` / `nothrow new` frames safely without hardcoded addresses, debug symbols, or frame pointers (works on both non-PIE 1.1 and PIE 2.0/2.1).
3. **ELF `.symtab` Enclosing-Function Grouping (`sym_fn`, `FA_SYM=1`) + Call-Site Promotion:**
   On unstripped binaries (including Factorio 1.1, 2.0, and 2.1), `factorio_alloc` reads `.symtab` directly via `mmap` (zero recursive `malloc`/`fopen`) and groups allocations by `(size_class, enclosing_function_start)` so all allocations from the same entity loader or container constructor share a dedicated, type-homogeneous arena (up to `8,192` arenas). On stripped binaries, it automatically falls back to 256-byte PC-shift bucketing (`FA_PC_SHIFT=8`). Cold singleton sites (`< 32` allocations) pack tightly into per-class nursery arenas. A 2 KiB `initial-exec` TLS lookaside cache prevents mid-tick lookups from polluting L2/L3. Optional cross-function semantic grouping (`FA_SYM_CAT=1`) and hot/cold address-space tiering (`FA_TIER=1..3`) are also available.
4. **Compact 32-Byte `PageMeta` + Geometric Slabs + Next-Fit + Recycle Hysteresis:**
   `PageMeta` is packed into exactly `32 bytes` (and `Arena` into `64 bytes`) for 2× higher metadata cache/TLB density. Dedicated arenas grow slabs geometrically from `64 KiB` up to `2 MiB` (`64 KiB` base quantum), allocating from the lowest physical slab address (exact binary min-heap) and lowest free bitmap bit (`__builtin_ctzll`) when switching slabs. Next-fit (`FA_NEXT_FIT=1`) then keeps filling the previous slab in slot order so objects created together stay adjacent in memory. Single-slab recycle hysteresis (`FA_RECYCLE_HYST=1`) retains the initial slab of tiny `0→1→0` scratch arenas so per-tick scratch allocators never thrash `pool_lock`.
5. **Lock-Free Worker-Thread Per-Arena TLS Magazine (`FA_WTLS=1`):**
   Worker threads (`!tls_is_main`) get a lock-free `64 × 16` per-arena TLS magazine (lazily carved from the metadata pool and cleanly flushed on thread exit via `pthread_key_create`) for allocations `<= 8,256 B`. This eliminates cross-core `Arena` spinlock bouncing during multi-threaded ticks while leaving the main thread's save-load spatial bitmap compaction 100% untouched.
6. **64B Cache-Line Alignment, Odd-64B Anti-Aliasing & L1d Slab Coloring:**
   All size classes `>= 240 B` are 64-byte aligned (`FA_ALIGN64=1`), and classes `>= 512 B` use odd multiples of 64 bytes (`FA_ODD64=1`: `576`, `704`, `832`, `960`, `1088`, ...) to prevent power-of-two cache-set aliasing. Even-64B and small (`<= 160 B`) `>= 512 KiB` slabs reserve `4 KiB` of coloring slack (`FA_COLOR_KB=4`, `FA_EVEN_COLOR=1`) to stagger slab bases across L1d sets without wasting slots on naturally odd-64B classes.
7. **Huge-Page Code & Read-Only Data Remapping (`FA_HUGE_TEXT=1/2`, Opt-In):**
   Uses `AT_PHDR` to universally remap executable `PT_LOAD` `.text` pages (`=1`) or `.text` + read-only `PF_R` / `PT_GNU_RELRO` segments (`=2`) onto anonymous `2 MiB` THP pages via `MADV_HUGEPAGE` + `MADV_COLLAPSE`. This cuts iTLB misses on both non-PIE (Factorio 1.1) and PIE (Factorio 2.0/2.1) binaries without requiring file-backed 2 MiB alignment.
8. **Two-Pass Profile-Guided Deterministic Slot Placement (`PGSP` v2, Opt-In):**
   - **Pass 1 (`FA_PGSP_RECORD`):** Records the exact steady-state update traversal order and hit frequency of active entities, `ControlBehavior`s, and `TransportLine`s using a **two-pass primary-then-children** collector (so secondary pointers such as owned inventories, `EnergySource`s, `FluidBoxes`, `CompactDeque` item buffers, splitters, and passive neighbor lines are co-packed without scrambling primary list order). Profiles include the binary's `NT_GNU_BUILD_ID` (or a synthesized `nobid-<entry>-<size>` fingerprint when absent) and are strictly validated on replay.
   - **Pass 2 (`FA_PGSP_REPLAY`):** **Pure `LD_PRELOAD` with zero binary patching.** Pre-sizes matching arenas and deterministically places each loaded object directly into its profiled hot-then-warm-then-cold slot during save load, turning linked-list traversal into nearly sequential DRAM streaming.
9. **BuildID-Gated Prefetch Accelerators (`FA_CB_OPT`, `FA_EOL_OPT`, Opt-In):**
   Optional, strictly opt-in (`0` by default) software-prefetch pipelines gated on both exact ELF `BuildID` and machine-code prologue verification for Factorio 2.1.28 (`8e96f86fca72e243949cba5b637b309aee0c84dd`):
   - `FA_CB_OPT=2`: Batched 3-stage AMAC prefetch pipeline for `ControlBehaviorManager::update` using `prefetchnta` on streaming behavior bodies and branchless `prefetcht0` on shared `CircuitNetwork` pointers.
   - `FA_EOL_OPT=1`: ABI-safe inner-loop prefetch bridge(s) for `EntityOrderList::update` (curated default `FA_EOL_MASK=1`: `Inserter` with 3-step entity + `EnergySource` + `ControlBehavior` + pickup/drop target prefetching; additional entity loops selectable via bitmask).
   - `FA_TL_OPT=1`: Experimental `TransportLineManager::update` prefetch bridge (off by default; kept configurable for testing).
10. **Universal & Wrapper-Process Safe:**
    Automatically detects non-Factorio process names (`gcc`, `z3`, `python3`, `perf`, shells, etc.) and skips 1 GiB HugeTLB reservation, code remapping, and Factorio-specific detours. Even with `FA_FORCE_INIT=1` or Factorio 2.1.28 flags passed to another program or Factorio version (such as 1.1), BuildID/prologue checks guarantee safe, silent fallback to the universal allocator.

## Prerequisites: 1 GiB Huge Pages (Recommended)

`factorio_alloc` works out of the box with 2 MiB Transparent Huge Pages (THP), but **1 GiB static huge pages** provide the largest TLB boost.

* **Temporary (until reboot):**
  ```bash
  echo 8 | sudo tee /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages
  ```
  *(If `nr_hugepages` stays at `0` due to RAM fragmentation on a running system, configure them at boot instead.)*

* **Persistent (kernel boot parameter via GRUB / systemd-boot):**
  Add `hugepagesz=1G hugepages=8` to your kernel command line (increase `8` if your save exceeds ~7 GiB RAM).

> **Important for gameplay:** Disable Linux non-blocking autosaves (`non-blocking-saving=false` in `config/config.ini`) when using 1 GiB HugeTLB pages. Factorio's non-blocking save uses `fork()`, which can fail or stall if there aren't enough free 1 GiB huge pages to duplicate the `MAP_PRIVATE | MAP_HUGETLB` mapping.

## Building & Testing

Requires only `gcc` and `glibc` (no `libmimalloc` or third-party headers):

```bash
gcc -O3 -march=native -fno-plt -Wall -Wextra -shared -fPIC factorio_alloc.c -o libfactorio_alloc.so
```

To run the test suite (requires `g++`/`clang` for the full matrix; C cases and prologue checks run with `gcc` alone):

```bash
make -C tests test
```

## Usage

### Standalone Linux Factorio
```bash
LD_PRELOAD=/path/to/libfactorio_alloc.so ./bin/x64/factorio
```

### Benchmark Mode (with Huge-Page Code/Rodata Remapping)
```bash
FA_HUGE_TEXT=2 LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```
*(On Factorio 1.1, `FA_HUGE_TEXT=1` and `=2` both remap `.text` + `.rodata` together since they share a single `R E` segment.)*

### Two-Pass Profile-Guided Slot Placement (PGSP v2)

**Pass 1 — Record a profile (Factorio 2.1.28, ~1,000 ticks recommended):**
```bash
FA_PGSP_RECORD=/path/to/save.pgsp \
FA_PGSP_START=50 FA_PGSP_END=1050 FA_PGSP_STRIDE=10 FA_PGSP_CHILDREN=1 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1100 --benchmark-runs 1
```

**Pass 2a — Replay as pure `LD_PRELOAD` (zero binary patching):**
```bash
FA_PGSP_REPLAY=/path/to/save.pgsp \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

**Pass 2b — Replay with full opt-in acceleration (Factorio 2.1.28):**
```bash
FA_PGSP_REPLAY=/path/to/save.pgsp \
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_EOL_OPT=1 \
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```
*(PGSP profiles are verified against the executable's `BuildID` and silently ignored if mismatched.)*

### Steam Launch Options
```bash
LD_PRELOAD=/path/to/libfactorio_alloc.so %command%
```
*(For Factorio 2.0/2.1 under Steam Linux Runtime, place `libfactorio_alloc.so` in a path accessible inside the container such as `$HOME`, and compile against an equal-or-older `glibc` if needed.)*

### General Non-Factorio Programs (`gcc`, `z3`, `python3`, etc.)
By default, `factorio_alloc` leaves non-Factorio process names on safe `2 MiB` THP mode without touching 1 GiB HugeTLB pages. To explicitly force pool initialization on another program:
```bash
FA_FORCE_INIT=1 FA_POOL_GB=-1 LD_PRELOAD=/path/to/libfactorio_alloc.so your_program ...
```

## Environment Variables

### Core Allocator & Pool
| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` *(auto)* | Target size (in GiB, `1`–`128`) of 1 GiB HugeTLB backing. `0` automatically claims free 1 GiB huge pages inside a 128 GiB virtual window with seamless 2 MiB THP overflow; `-1` forces 2 MiB THP fallback even if 1 GiB huge pages are available. |
| `FA_LAZY` | `1` | Materialize `1 GiB` HugeTLB slices lazily on demand (`1`) vs. locking `FA_POOL_GB` upfront (`0`). |
| `FA_FORCE_INIT` | `0` | Force pool initialization even for non-Factorio process names. |
| `FA_INHERIT` | `0` | Keep `LD_PRELOAD` set for child processes (`0` unsets it after init for target processes). |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` set for child processes (`0` unsets it after init for target processes). |
| `FA_STATS` | `0` | `1` prints pool peak-live, high-water, `meta`, `wrap-misses`, active flags/BuildID, and top 25 arenas on exit; `2` prints top 128 arenas. |

### Grouping, Slabs & Cache Alignment
| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_UNWRAP` | `1` | Unwrap statically linked C++ `operator new` frames (`0` disables unwrapping). |
| `FA_SYM` | `1` | Group allocations by ELF `.symtab` enclosing function (`sym_fn`). Falls back to `FA_PC_SHIFT` on stripped binaries. |
| `FA_SYM_CAT` | `0` | Opt-in cross-function semantic Factorio categorization (`0` keeps per-function grouping). |
| `FA_TIER` | `0` | Experimental hot/cold address-space tiering (`0`=off, `1`=load-time temporaries, `2`=+passive/cold entities, `3`=+`ForceData`). |
| `FA_PROMOTE` | `32` | Allocations before a `(size_class, caller)` site promotes from nursery to a dedicated arena (`0` disables). |
| `FA_PC_SHIFT` | `8` | Right-shift caller PC by `N` bits (`8` = 256 B bucket) when `FA_SYM=0` or on stripped binaries. |
| `FA_GEOM_SLAB` | `2` | Geometric slab growth for dedicated arenas: `0` = fixed `64K`/`256K`, `1` = up to `1 MiB`, `2` = up to `2 MiB`. |
| `FA_FULL_RECYCLE` | `1` | Reclaim 100%-emptied dedicated slabs down to 0 (`1`) vs. keeping 1 cached slab (`0`). |
| `FA_RECYCLE_HYST` | `1` | Retain the single initial slab of tiny scratch arenas (`peak_pages <= min_slab_pages`) so `0→1→0` scratch sites never thrash `pool_lock`. |
| `FA_WTLS` | `1` | Lock-free `64 × 16` per-arena TLS magazine on worker threads only (`!tls_is_main`, up to `8256 B`). |
| `FA_NEXT_FIT` | `1` | Keep allocating from the slab of the previous allocation in slot order (`0` restarts from lowest slab/slot). |
| `FA_ALIGN64` | `1` | 64-byte cache-line align all size classes `>= 240 B` (`2` aligns `>= 192 B`, `0` disables). |
| `FA_ODD64` | `1` | Odd-64B stride anti-aliasing for all classes `>= 512 B` (`2` extends to `>= 256 B`, `0` power-of-2 only). |
| `FA_COLOR` | `1` | Odd-64B stride coloring on power-of-2 size classes (`512 B` – `32 KiB`). |
| `FA_SLACK_COLOR` | `1` | Zero-cost 64-byte base offset staggering inside natural slab/span tail slack. |
| `FA_COLOR_KB` | `4` | Reserved L1d coloring slack in KiB (`0`–`60`) on `>= 512 KiB` slabs. |
| `FA_EVEN_COLOR` | `1` | Apply `FA_COLOR_KB` only to even-64B and `<= 160 B` classes so odd-64B classes stay tightly packed. |
| `FA_A48` | `0` | Up-align `33..48 B` allocations to `64 B` (`0` = dense `48 B` slots, `1` = `64 B`). |
| `FA_A600` | `1` | Up-align `577..608 B` allocations (`640 B` when `FA_ODD64=0`, `704 B` when `FA_ODD64=1`). |
| `FA_ALLOW_8B` | `0` | Pack `1..8 B` allocations into `8 B` slots (`0` uses `16 B`). |
| `FA_TIGHT` | `0` | Use uncolored tight slots for `2120 B` (`2128 B`) and `4640 B` (`4640 B`). |

### Huge-Page Code Remapping & PGSP v2 (Opt-In)
| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_HUGE_TEXT` | `0` | Remap executable/read-only segments onto anonymous `2 MiB` THP pages (`0`=off, `1`=`.text`, `2`=`.text` + `.rodata` + `.data.rel.ro`). Universal via `AT_PHDR`. |
| `FA_PGSP_RECORD` | *(unset)* | Output path for Pass-1 PGSP v2 recording (BuildID-gated to Factorio 2.1.28 hooks). |
| `FA_PGSP_REPLAY` | *(unset)* | Input path for Pass-2 PGSP v2 replay (pure `LD_PRELOAD`, zero binary patching, strictly BuildID-verified). |
| `FA_PGSP_START` | `50` | First game tick to snapshot arena ordinals and begin PGSP sampling. |
| `FA_PGSP_END` | `1050` | Last game tick for PGSP sampling. |
| `FA_PGSP_STRIDE` | `10` | Tick interval between PGSP samples. |
| `FA_PGSP_CHILDREN` | `1` | Enable Pass-2 child-pointer chasing for owned inventories, `EnergySource`s, `FluidBoxes`, `CompactDeque` item buffers, splitters, and passive neighbor lines. |
| `FA_PGSP_COLD_TIER` | `0` | Place unranked/cold PGSP slabs in a separate cold region behind hot pages (`0`=off, `1`=on). |

### Prefetch Accelerators — Factorio 2.1.28 BuildID-Gated (Opt-In)
| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_CB_OPT` | `0` | `ControlBehaviorManager::update` batched AMAC prefetch detour (`0`=off, `1`=`prefetcht0`, `2`=`prefetchnta` + `prefetcht0`, `3`=batch only). |
| `FA_CB_BATCH` | `64` | Work batch size per worker thread (`8`–`128`) for `FA_CB_OPT`. |
| `FA_CB_D1`..`FA_CB_D4` | `16`/`10`/`4`/`0` | Pipeline lookahead distances for Stages 0–3 in `FA_CB_OPT`. |
| `FA_EOL_OPT` | `0` | `EntityOrderList::update` prefetch bridge(s) (`0`=off, `1`=`prefetcht0`, `2`=`prefetchnta` on `Inserter`). |
| `FA_EOL_MASK` | `0` *(→ `0x01`)* | Bitmask selecting `EntityOrderList` bridges when `FA_EOL_OPT>0`: bit `0` (`1`)=`Inserter`, `1` (`2`)=`AssemblingMachine`, `2` (`4`)=`Furnace`, `3` (`8`)=`Lab`, `4` (`16`)=`Asteroid`, `5` (`32`)=`Projectile`. `0` uses the curated default (`0x01`, `Inserter` only). |
| `FA_TL_OPT` | `0` | Experimental `TransportLineManager::update` prefetch bridge (`0`=off, `1`=on). |

## Compatibility & Notes

* **Factorio 1.1, 2.0, and 2.1:** The core engine—128 GiB virtual pool with lazy 1 GiB HugeTLB fronting, portable `operator new` epilogue unwrapper, `.symtab` enclosing-function grouping (`sym_fn`), geometric slabs, tail-slack coloring, and `FA_HUGE_TEXT`—is version-independent and works across all three releases.
* **Fallback guarantee:** Factorio 2.1.28-specific hooks (`FA_PGSP_RECORD`, `FA_CB_OPT`, `FA_EOL_OPT`, `FA_TL_OPT`) are strictly opt-in, BuildID-checked, and prologue-verified. On any other binary or Factorio version they remain completely inactive with zero risk of patching foreign code.
* **Checking memory footprint:** On large Space Age or Space Exploration saves, run once with `FA_STATS=1` to inspect `high-water` and `peak-live` memory usage and confirm how many `1 GiB` huge pages the save uses.
