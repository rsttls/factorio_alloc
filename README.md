# factorio_alloc

A standalone, zero-dependency Linux `LD_PRELOAD` memory allocator engineered specifically to maximize **Factorio UPS** on large megabases and overhaul mods (Space Exploration, Space Age, Krastorio 2, Pyanodons).

In large Factorio saves, steady-state simulation ticks spend very little time inside `malloc`/`free`—they are overwhelmingly **L3/DRAM latency bound** (often ~0.3–0.4 IPC during pointer-chasing across gigabytes of entities, fluid boxes, belts, and electric networks). `factorio_alloc` beats both stock `glibc` and 1 GiB HugeTLB `mimalloc` by eliminating TLB pressure, isolating hot entity types from passive map objects and load-time churn, and eliminating cache-set aliasing.

> **Disclaimer:** Everything in this repository has been "vibe coded" using **Google's Gemini Carbon and Gemini Neon**. Treat this as an experimental prototype and proof of concept rather than battle-tested production software. I put this together because AI has recently made huge advancements in math and reasoning—not just in headline releases from Anthropic and other AI companies, but also in what I've seen commercially available models pull off at my university. This might be the fastest allocator for Factorio yet, or there might still be plenty of room to push it even further—nobody really knows, but it turns out modern AI is pretty great at this kind of low-level systems optimization.

## Benchmark Results

All benchmarks below were run on an **AMD Ryzen 7 5800H** (Zen 3, 16 MiB shared L3, 10 × 1 GiB HugeTLB pages, Fedora Linux) in matched back-to-back sessions (`3` runs per configuration).

### 1. Factorio 1.1.110 — Space Exploration Megabase (`fse.zip`, `3 × 1000` ticks, checksum `1055561346`)

| Allocator | Run 1 / 2 / 3 (ms) | Mean / Tick | Mean UPS | Min Tick Avg | vs. `glibc` | vs. `mimalloc` (1 GiB) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | `12.03 / 11.29 / 11.30` | 11.543 ms | 86.63 UPS | 9.90 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | `10.07 / 10.03 / 10.35` | 10.151 ms | 98.51 UPS | 8.40 ms | +13.7% UPS | — |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | `9.31 / 9.37 / 9.32` | 9.334 ms | 107.14 UPS | 7.96 ms | +23.7% UPS | baseline |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **`8.98 / 8.73 / 8.73`** | **8.814 ms** | **113.46 UPS** | **7.60 ms** | **+31.0% UPS** | **+5.9% UPS** |

#### Hardware PMU Counters (`perf stat`, 1000-tick run on `fse.zip`)

| Metric | `mimalloc` 3.7 | `factorio_alloc` | Delta |
| :--- | :---: | :---: | :---: |
| **DRAM Fills (`ls_any_fills_from_sys.mem_io_local:u`)** | 956.0 M | **784.3 M** | **-171.8 M (-18.0%)** |
| **L2 Fills (`ls_any_fills_from_sys.lcl_l2:u`)** | 1,812.8 M | **2,059.3 M** | +13.6% *(hits shifted up from DRAM)* |
| **User Cycles (`cycles:u`)** | 244.86 B | **214.40 B** | **-12.4%** |

### 2. Factorio 2.0.73 — Space Age 2M ESPM Megabase (`dmb_main_research_prod.zip`)
Run with `--benchmark-verbose all` (`3 × 1060` ticks, steady-state ticks `60..1059` omitting the first 60 warmup ticks per `abucnasty/factorio-benchmarks`, checksum `2782012725`):

| Allocator | Steady Mean (Spread) | Effective UPS | Entity Update | Space Platforms | Control Behavior | Elec/Heat/Fluid/Circuit | Transport Lines | vs. `glibc` | vs. `mimalloc` (1 GiB) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 24.298 ms (`1,484 µs`) | 41.15 UPS | 12,636 µs | 2,299 µs | 3,119 µs | 2,075 µs | 1,451 µs | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 22.449 ms (`301 µs`) | 44.55 UPS | 11,645 µs | 2,312 µs | 2,842 µs | 2,039 µs | 1,330 µs | +8.2% UPS | — |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 20.837 ms (`905 µs`) | 47.99 UPS | 11,145 µs | 2,197 µs | 2,447 µs | 1,681 µs | **1,233 µs** | +16.6% UPS | baseline |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **19.724 ms (`86 µs`)** | **50.70 UPS** | **10,431 µs** | **2,140 µs** | **2,397 µs** | **1,602 µs** | 1,279 µs | **+23.2% UPS** | **+5.6% UPS** |

*(High-water usage on `dmb_main_research_prod.zip` was `7,136 MiB` across `3,955` dedicated arenas, fitting 100% inside 7 of the 10 × 1 GiB HugeTLB pages with `0.0 MiB` leaked on exit and 10× tighter run-to-run spread than `mimalloc`.)*

### 3. Latest Optimization Pass (v4 → Current, Matched Back-to-Back Sessions)

Comparing `mimalloc` 3.7 (`10 × 1 GiB`), the previous v4 defaults, and the current defaults (`FA_ALIGN64=1`, `FA_ODD64=1`, `FA_PC_SHIFT=8`, `FA_COLOR_KB=4`, `FA_EVEN_COLOR=1`, `FA_RECYCLE_HYST=1`, `FA_WTLS=1`, 32-byte `PageMeta`) in matched sustained-load sessions:

#### Factorio 2.0.73 (`dmb_main_research_prod.zip`, `3 × 1060` ticks, steady-state `60..1059`, checksum `2782012725`)

| Metric / Subsystem | `mimalloc` (`10 × 1 GiB`) | `factorio_alloc` (prev) | `factorio_alloc` (current) | Current vs. `mimalloc` | Current vs. prev |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Steady Mean (`3 × 1060`)** | 21.686 ms (`46.11 UPS`) | 20.375 ms (`49.08 UPS`) | **20.325 ms (`49.20 UPS`)** | **-6.3% (+6.7% UPS)** | **-0.25%** |
| **Entity Update** | 11,667 µs | 10,882 µs | **10,820 µs** | **-7.3%** | **-0.57%** |
| **Control Behavior** | 2,456 µs | 2,358 µs | **2,362 µs** | **-3.8%** | +0.13% |
| **Electric Network** | 1,742 µs | 1,624 µs | **1,627 µs** | **-6.6%** | +0.17% |
| **Transport Lines Update** | 1,263 µs | 1,308 µs | **1,272 µs** | +0.7% | **-2.74%** |
| **Fluid Flow** | 893 µs | 757 µs | **780 µs** | **-12.7%** | +3.03% |
| **Logistic Manager** | 276 µs | 204 µs | **206 µs** | **-25.2%** | +0.78% |
| **Trains** | 175 µs | 145 µs | **147 µs** | **-15.9%** | +1.68% |
| **NavMesh Pathfinding** | 93.0 µs | 119.8 µs | **98.4 µs** | +5.7% | **-17.90%** |
| **`perf stat` (`-D 10000`, `1 × 1060`)** | 21.777 ms (`1,882.5M` DRAM) | 20.825 ms (`1,737.3M` DRAM) | **20.627 ms (`1,733.5M` DRAM)** | **-7.9% DRAM fills** | **-0.95% (`-2.94B` cyc, `-1.34B` insn, `-18.9M` L2)** |

#### Factorio 1.1.110 (`fse.zip`, `1000` ticks, checksum `1055561346`)

| Measurement | `mimalloc` (`10 × 1 GiB`) | `factorio_alloc` (prev) | `factorio_alloc` (current) | Current vs. prev |
| :--- | :---: | :---: | :---: | :---: |
| **Matched `3 × 1000` (mean / spread)** | 9.762 ms (`56 µs`) | 9.115 ms (`~220 µs`) | **9.001 ms (`36 µs`)** | **-1.25% (`-114 µs/tick`)** |
| **`perf stat` (`-D 3500`, `1 × 1000`)** | — | 9.341 ms (`234.4B` insn, `1,844M` L2, `1.78M` dTLB) | **9.153 ms (`231.6B` insn, `1,806M` L2, `1.54M` dTLB)** | **-2.0% (`-2.72B` insn, `-37.8M` L2, `-13.6%` dTLB)** |

### 4. 10,000-Tick Endurance Benchmarks (`mimalloc` 10 GiB vs. `factorio_alloc` 10 GiB)

| Save / Game | `mimalloc` (`10 × 1 GiB`) | `factorio_alloc` (`10 × 1 GiB`) | Total Time Saved | UPS Gain | Peak-Live / High-Water | Checksum |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Factorio 1.1.110 (`fse.zip`, 10k ticks)** | 94.52 s (`9.452 ms`, `105.80 UPS`) | **89.64 s (`8.964 ms`, `111.56 UPS`)** | **-4.88 s** | **+5.44% UPS** | `4,252.4 / 4,252.8 MiB` (`0.0 MiB` leak) | `1638763765` |
| **Factorio 2.0.73 (`dmb_main_research_prod.zip`, 10k ticks, steady `60..9999`)** | 250.79 s (`25.085 ms`, `39.86 UPS`) | **238.40 s (`23.845 ms`, `41.94 UPS`)** | **-12.40 s** | **+5.20% UPS** | `6,812.4 / 6,938.4 MiB` (`0.0 MiB` leak) | `1927952883` |

*2,000-tick window progression on Factorio 2.0.73 (ms/tick):*
- `mimalloc` (`10 × 1 GiB`): `21.942 → 25.163 → 25.051 → 26.454 → 26.771 ms`
- `factorio_alloc` (`10 × 1 GiB`): **`20.800 → 23.571 → 24.056 → 25.209 → 25.546 ms`** *(consistent `-1.0` to `-1.6 ms/tick` lead across all five 2,000-tick windows with zero drift)*

## How It Works

1. **Unified 24 GiB Virtual Window + Auto 1 GiB HugeTLB Fronting (Zero Dependencies):**
   Reserves a 1 GiB-aligned 24 GiB contiguous virtual address range backed by 2 MiB THP, automatically reads `/sys/kernel/mm/hugepages/hugepages-1048576kB/free_hugepages`, and overlays all available 1 GiB HugeTLB pages (`MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE | MAP_FIXED`) at the front. Lowest-address page allocation keeps working sets up to your reserved 1 GiB huge page count 100% inside 1 GiB TLB entries while spilling seamlessly into 2 MiB THP for even larger saves.
2. **Portable C++ `operator new` Epilogue Unwrapper:**
   Linux Factorio binaries statically link `libstdc++`, funneling almost all C++ allocations through a single `operator new` address. `factorio_alloc` inspects the return-site machine-code epilogue (`test %rax,%rax; je/jne; [add $imm8,%rsp | pop]; ret`) once per unique call site (cached via a single-word atomic table) to unwrap statically linked `operator new` / `operator new[]` / `nothrow new` frames safely—without hardcoded addresses, debug symbols, or frame pointers (works on both non-PIE 1.1 and PIE 2.0/2.1).
3. **Call-Site Promotion + 256B PC Locality Bucketing + L1d TLS Cache:**
   Cold singleton sites (`< 32` allocations) pack tightly into per-class nursery arenas, while high-volume entity constructors, Lua GC pools, and temporary load-time churn sites promote into dedicated type-homogeneous arenas (up to `8,192`). Shifting caller PCs by 8 bits (`FA_PC_SHIFT=8`) co-locates paired allocations within the same constructor (such as Left & Right `TransportLine` lanes of a `TransportBelt` or `UndergroundBelt`) while keeping distinct entity loaders isolated. A 2 KiB `initial-exec` TLS lookaside cache prevents mid-tick lookups from polluting L2/L3.
4. **Compact 32-Byte `PageMeta` + Geometric Slabs + Recycle Hysteresis:**
   `PageMeta` is packed into exactly `32 bytes` (2× higher metadata cache/TLB density). Dedicated arenas grow slabs geometrically from `64 KiB` up to `2 MiB` (`64 KiB` base quantum), always allocating from the lowest physical slab address (exact binary min-heap) and lowest free bitmap bit (`__builtin_ctzll`). Large transient slabs are recycled immediately when emptied, while single-slab recycle hysteresis (`FA_RECYCLE_HYST=1`) retains the initial slab of tiny `0→1→0` scratch arenas so per-tick pathfinding/signal allocators (`collectorNavMeshPathfinding`) never thrash global `pool_lock` or bitmap refills.
5. **Lock-Free Worker-Thread Per-Arena TLS Magazine (`FA_WTLS=1`):**
   Worker threads (`!tls_is_main`) get a lock-free `64 × 16` per-arena TLS magazine (using an 8-byte `initial-exec` TLS pointer, lazily carved from the metadata pool and cleanly flushed on thread exit via `pthread_key_create`) for allocations `<= 8,256 B`. This eliminates cross-core `Arena` spinlock bouncing during 16-thread Factorio 2.0 ticks (`FlatMap`, `ControlBehavior`, `SpacePlatforms`) while leaving the main thread's save-load spatial bitmap compaction 100% untouched.
6. **64B Cache-Line Alignment, Odd-64B Anti-Aliasing & L1d Slab Coloring:**
   All size classes `>= 240 B` are 64-byte aligned (`FA_ALIGN64=1`, eliminating split cache-line headers on Factorio 2.0's `296 B` `TransportLine` and `240 B` `Accumulator`), and classes `>= 512 B` use odd multiples of 64 bytes (`FA_ODD64=1`: `576`, `704`, `832`, `960`, `1088`, ...; e.g., `Inserter` and `InserterControlBehavior` use `11 × 64 = 704 B` instead of even `10 × 64 = 640 B`, doubling effective L1d/L2 set utilization). Even-64B and small (`<= 160 B`) `>= 512 KiB` slabs reserve `4 KiB` of coloring slack (`FA_COLOR_KB=4`, `FA_EVEN_COLOR=1`) to stagger slab bases across all 64 L1d sets without wasting slots on naturally odd-64B classes.
7. **Wrapper-Process Safe:**
   Automatically skips 1 GiB HugeTLB reservation and `LD_PRELOAD` scrubbing when loaded into wrapper tools (`perf`, `sh`, `bash`, `zsh`, `env`, `lsb_release`, `getopt`, `grep`), so `LD_PRELOAD=./libfactorio_alloc.so perf stat ./bin/x64/factorio ...` works directly without child process crashes.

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

## Building

Requires only `gcc` and `glibc` (no `libmimalloc` or third-party headers):

```bash
gcc -O3 -march=native -fno-plt -Wall -Wextra -shared -fPIC factorio_alloc.c -o libfactorio_alloc.so
```

## Usage

### Standalone Linux Factorio
```bash
LD_PRELOAD=/path/to/libfactorio_alloc.so ./bin/x64/factorio
```

### Benchmark Mode
```bash
LD_PRELOAD=/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1000 --benchmark-runs 3
```

### Steam Launch Options
```bash
LD_PRELOAD=/path/to/libfactorio_alloc.so %command%
```
*(For Factorio 2.0/2.1 under Steam Linux Runtime, place `libfactorio_alloc.so` in a path accessible inside the container such as `$HOME`, and compile against an equal-or-older `glibc` if needed.)*

## Environment Variables

All optimal settings are enabled by default. You can override them at runtime for tuning or profiling:

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` *(auto)* | Target size (in GiB, `1`–`24`) of 1 GiB HugeTLB backing. `0` automatically claims all free 1 GiB huge pages inside a 24 GiB virtual window with seamless 2 MiB THP overflow. |
| `FA_STATS` | `0` | Set to `1` to print pool peak-live, high-water usage, and top 15 arenas (with ELF-relative PIE offsets) to `stderr` on exit. |
| `FA_UNWRAP` | `1` | Unwrap statically linked C++ `operator new` frames (`0` disables unwrapping). |
| `FA_PROMOTE` | `32` | Allocations before a `(size_class, caller_pc)` site promotes from nursery to a dedicated arena (`0` disables). |
| `FA_PC_SHIFT` | `8` | Right-shift caller PC by `N` bits (`8` = 256 B bucket) to co-locate paired constructor allocations (e.g., Left/Right `TransportLine` lanes). |
| `FA_GEOM_SLAB` | `2` | Geometric slab growth for dedicated arenas: `0` = fixed `64K`/`256K`, `1` = up to `1 MiB`, `2` = up to `2 MiB`. |
| `FA_FULL_RECYCLE` | `1` | Reclaim 100%-emptied dedicated slabs down to 0 (`1`) vs. keeping 1 cached slab (`0`). |
| `FA_RECYCLE_HYST` | `1` | Retain the single initial slab of tiny scratch arenas (`peak_pages <= min_slab_pages`) so `0→1→0` scratch sites never thrash `pool_lock`. |
| `FA_WTLS` | `1` | Lock-free `64 × 16` per-arena TLS magazine on worker threads only (`!tls_is_main`, up to `8256 B`). |
| `FA_ALIGN64` | `1` | 64-byte cache-line align all size classes `>= 240 B` (`2` aligns `>= 192 B`, `0` disables). |
| `FA_ODD64` | `1` | Odd-64B stride anti-aliasing for all classes `>= 512 B` (`2` extends to `>= 256 B`, `0` power-of-2 only). |
| `FA_COLOR` | `1` | Odd-64B stride coloring on power-of-2 size classes (`512 B` – `32 KiB`). |
| `FA_SLACK_COLOR` | `1` | Zero-cost 64-byte base offset staggering inside natural slab/span tail slack. |
| `FA_COLOR_KB` | `4` | Reserved L1d coloring slack in KiB (`0`–`60`) on `>= 512 KiB` slabs. |
| `FA_EVEN_COLOR` | `1` | Apply `FA_COLOR_KB` only to even-64B and `<= 160 B` classes so odd-64B classes stay tightly packed. |
| `FA_A48` | `0` | Up-align `33..48 B` allocations to `64 B` (`0` = dense `48 B` slots, `1` = `64 B`). |
| `FA_A600` | `1` | Up-align `577..608 B` allocations (`640 B` when `FA_ODD64=0`, `704 B` when `FA_ODD64=1`). |
| `FA_ALLOW_8B` | `1` | Pack `1..8 B` allocations into `8 B` slots (`0` uses `16 B`). |
| `FA_TIGHT` | `0` | Use uncolored tight slots for `2120 B` (`2128 B`) and `4640 B` (`4640 B`). |
| `FA_FORCE_INIT` | `0` | Set to `1` to force 1 GiB HugeTLB initialization even for non-Factorio process names. |

## Factorio 2.0 / 2.1 Space Age Notes

* The core engine—unified 1 GiB HugeTLB pool, portable `operator new` epilogue unwrapper, nursery-to-dedicated promotion, geometric slabs, and tail-slack coloring—is version-independent and works directly on Factorio 2.0/2.1 Space Age.
* On large multi-planet Space Age saves, run once with `FA_STATS=1` to check `high-water` memory usage; if it approaches `FA_POOL_GB`, reserve additional 1 GiB huge pages and raise `FA_POOL_GB` accordingly.
