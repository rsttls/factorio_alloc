# factorio_alloc

A standalone, zero-dependency Linux `LD_PRELOAD` memory allocator engineered specifically to maximize **Factorio UPS** on large megabases and overhaul mods (Space Exploration, Space Age, Krastorio 2, Pyanodons).

In large Factorio saves, steady-state simulation ticks spend very little time inside `malloc`/`free`—they are overwhelmingly **L3/DRAM latency bound** (often ~0.3–0.4 IPC during pointer-chasing across gigabytes of entities, fluid boxes, belts, and electric networks). `factorio_alloc` beats both stock `glibc` and 1 GiB HugeTLB `mimalloc` by eliminating TLB pressure, isolating hot entity types from passive map objects and load-time churn, and eliminating cache-set aliasing.

> **Disclaimer:** Everything in this repository has been "vibe coded" using **Google's Gemini Carbon and Gemini Neon**. Treat this as an experimental prototype and proof of concept rather than battle-tested production software. I put this together because AI has recently made huge advancements in math and reasoning—not just in headline releases from Anthropic and other AI companies, but also in what I've seen commercially available models pull off at my university. This might be the fastest allocator for Factorio yet, or there might still be plenty of room to push it even further—nobody really knows, but it turns out modern AI is pretty great at this kind of low-level systems optimization.

## Benchmark Results

All benchmarks below were run in matched sessions comparing five configurations:
- **Stock `glibc`**
- **`mimalloc` 3.7 — Large Pages (`2 MiB THP`)**
- **`factorio_alloc` — Large Pages (`2 MiB THP` fallback)**
- **`mimalloc` 3.7 — Huge Pages (`10 × 1 GiB`)**
- **`factorio_alloc` — Huge Pages (`10 × 1 GiB`)**

---

### Machine 1: AMD Ryzen 7 5800H (Laptop, Zen 3, 16 MiB L3, 38 GiB RAM, Fedora 45)

#### Factorio 1.1.110 — Space Exploration Megabase (`fse.zip`)

**Short Run (`10 × 1000` ticks, checksum `1055561346`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 10.995 ms | `10.789 – 11.486` | 90.95 UPS | 9.55 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 9.289 ms | `9.160 – 9.391` | 107.66 UPS | 8.07 ms | +18.4% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **8.978 ms** | `8.937 – 9.012` | **111.38 UPS** | **7.87 ms** | **+22.5% UPS** | **+3.5% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 8.978 ms | `8.898 – 9.042` | 111.39 UPS | 7.87 ms | +22.5% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **8.462 ms** | `8.398 – 8.519` | **118.17 UPS** | **7.43 ms** | **+29.9% UPS** | **+6.1% UPS** |

**Long Run (`4 × 20000` ticks, checksum `4214568792`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 10.641 ms | `10.496 – 10.777` | 93.98 UPS | 8.85 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 9.049 ms | `8.879 – 9.165` | 110.50 UPS | 7.55 ms | +17.6% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **8.707 ms** | `8.370 – 8.894` | **114.85 UPS** | **7.31 ms** | **+22.2% UPS** | **+3.9% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 8.771 ms | `8.722 – 8.822` | 114.01 UPS | 7.36 ms | +21.3% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **8.321 ms** | `8.256 – 8.350` | **120.18 UPS** | **7.00 ms** | **+27.9% UPS** | **+5.4% UPS** |

*(Peak-live memory on `fse.zip` was `4,550 MiB` across `3,365` dedicated arenas with `0.0 MiB` leaked on exit.)*

#### Factorio 2.0.73 — Space Age 2M ESPM Megabase (`dmb_main_research_prod.zip`)

**Short Run (`10 × 1000` ticks, checksum `1343956340`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 22.657 ms | `22.366 – 22.794` | 44.14 UPS | 19.78 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 20.653 ms | `20.513 – 20.911` | 48.42 UPS | 17.95 ms | +9.7% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **19.654 ms** | `19.610 – 19.700` | **50.88 UPS** | **17.17 ms** | **+15.3% UPS** | **+5.1% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 20.615 ms | `20.474 – 20.721` | 48.51 UPS | 17.98 ms | +9.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **19.648 ms** | `19.604 – 19.694` | **50.90 UPS** | **17.21 ms** | **+15.3% UPS** | **+4.9% UPS** |

**Long Run (`4 × 20000` ticks, checksum `3549093368`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 28.308 ms | `27.759 – 28.620` | 35.33 UPS | 20.61 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 24.351 ms | `23.911 – 24.588` | 41.07 UPS | 17.74 ms | +16.3% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **23.386 ms** | `23.367 – 23.405` | **42.76 UPS** | **17.22 ms** | **+21.0% UPS** | **+4.1% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 25.537 ms | `25.015 – 25.775` | 39.16 UPS | 18.68 ms | +10.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **23.809 ms** | `23.409 – 24.514` | **42.00 UPS** | **17.52 ms** | **+18.9% UPS** | **+7.3% UPS** |

*(High-water usage on `dmb_main_research_prod.zip` over `2 × 10000` ticks was `7,339 MiB` vs `7,335 MiB` peak-live across `3,826` dedicated arenas—fitting 100% inside 8 of the 10 × 1 GiB HugeTLB pages with `0.0 MiB` leaked on exit. On `perf stat` hardware counters, `factorio_alloc` reduced DRAM cache fills by `-7.9%` vs. 1 GiB `mimalloc` on Factorio 2.0 and `-18.0%` on Factorio 1.1.)*

#### Factorio 2.1.27 — Space Age Megabase (`Megabase 600 - after shipspeed.zip`)

**Short Run (`10 × 1000` ticks, checksum `3124648086`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 16.470 ms | `16.205 – 16.595` | 60.72 UPS | 13.81 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 14.889 ms | `14.659 – 15.086` | 67.16 UPS | 12.14 ms | +10.6% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **14.516 ms** | `14.477 – 14.551` | **68.89 UPS** | **12.05 ms** | **+13.5% UPS** | **+2.6% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 15.366 ms | `15.317 – 15.417` | 65.08 UPS | 12.50 ms | +7.2% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **14.512 ms** | `14.483 – 14.540` | **68.91 UPS** | **12.08 ms** | **+13.5% UPS** | **+5.9% UPS** |

**Long Run (`4 × 20000` ticks, checksum `2384382880`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 18.419 ms | `17.999 – 18.643` | 54.29 UPS | 13.23 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 16.448 ms | `16.224 – 16.595` | 60.80 UPS | 11.73 ms | +12.0% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **16.054 ms** | `16.046 – 16.065` | **62.29 UPS** | **11.60 ms** | **+14.7% UPS** | **+2.5% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 16.919 ms | `16.883 – 16.976` | 59.11 UPS | 12.02 ms | +8.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **16.064 ms** | `16.049 – 16.073` | **62.25 UPS** | **11.59 ms** | **+14.7% UPS** | **+5.3% UPS** |

---

### Machine 2: AMD Ryzen 5 5500 @ 4.27 GHz (Desktop Server, Zen 3, 16 MiB L3, 16 GiB RAM, Fedora 45)

On a faster-clocked desktop CPU with lower thermal throttling, ALU instructions finish sooner and L3/DRAM latency dominates even more—widening `factorio_alloc`'s lead over same-page `mimalloc` to **`+6.9–9.3%` UPS** on Factorio 2.0 and **`+5.8–7.4%` UPS** on Factorio 2.1 (even on automatic `2 MiB THP` fallback with zero 1 GiB huge pages configured):

#### Factorio 1.1.110 — Space Exploration Megabase (`fse.zip`)

**Short Run (`10 × 1000` ticks, checksum `1055561346`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 8.401 ms | `8.122 – 8.669` | 119.03 UPS | 7.46 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 7.475 ms | `7.316 – 7.562` | 133.78 UPS | 6.70 ms | +12.4% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **6.858 ms** | `6.817 – 6.909` | **145.81 UPS** | **6.12 ms** | **+22.5% UPS** | **+9.0% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 7.301 ms | `7.240 – 7.343` | 136.98 UPS | 6.55 ms | +15.1% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **6.891 ms** | `6.860 – 6.975` | **145.12 UPS** | **6.15 ms** | **+21.9% UPS** | **+5.9% UPS** |

**Long Run (`4 × 20000` ticks, checksum `4214568792`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 8.245 ms | `8.005 – 8.513` | 121.28 UPS | 7.00 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 7.250 ms | `7.169 – 7.291` | 137.94 UPS | 6.25 ms | +13.7% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **6.695 ms** | `6.663 – 6.710` | **149.36 UPS** | **5.79 ms** | **+23.1% UPS** | **+8.3% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 7.090 ms | `7.073 – 7.107` | 141.04 UPS | 6.09 ms | +16.3% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **6.640 ms** | `6.635 – 6.644` | **150.61 UPS** | **5.74 ms** | **+24.2% UPS** | **+6.8% UPS** |

#### Factorio 2.0.73 — Space Age 2M ESPM Megabase (`dmb_main_research_prod.zip`)

**Short Run (`10 × 1000` ticks, checksum `1343956340`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 19.936 ms | `19.659 – 21.293` | 50.16 UPS | 17.54 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 19.412 ms | `19.122 – 19.592` | 51.52 UPS | 16.87 ms | +2.7% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **17.817 ms** | `17.758 – 17.874` | **56.13 UPS** | **15.64 ms** | **+11.9% UPS** | **+9.0% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 18.830 ms | `18.533 – 19.078` | 53.11 UPS | 16.40 ms | +5.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **17.594 ms** | `17.539 – 17.628` | **56.84 UPS** | **15.43 ms** | **+13.3% UPS** | **+7.0% UPS** |

**Long Run (`4 × 20000` ticks, checksum `3549093368`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 24.191 ms | `23.367 – 25.441` | 41.34 UPS | 17.75 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 23.406 ms | `22.790 – 23.811` | 42.72 UPS | 16.90 ms | +3.4% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **21.413 ms** | `21.177 – 21.548` | **46.70 UPS** | **15.56 ms** | **+13.0% UPS** | **+9.3% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 22.610 ms | `22.270 – 22.813` | 44.23 UPS | 16.55 ms | +7.0% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **21.154 ms** | `21.116 – 21.251` | **47.27 UPS** | **15.40 ms** | **+14.4% UPS** | **+6.9% UPS** |

#### Factorio 2.1.27 — Space Age Megabase (`Megabase 600 - after shipspeed.zip`)

**Short Run (`10 × 1000` ticks, checksum `3124648086`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 14.454 ms | `14.081 – 15.312` | 69.18 UPS | 11.96 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 13.960 ms | `13.733 – 14.057` | 71.64 UPS | 11.64 ms | +3.5% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **12.999 ms** | `12.864 – 13.270` | **76.93 UPS** | **10.73 ms** | **+11.2% UPS** | **+7.4% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 13.609 ms | `13.501 – 13.695` | 73.48 UPS | 11.31 ms | +6.2% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **12.866 ms** | `12.815 – 12.916` | **77.73 UPS** | **10.63 ms** | **+12.3% UPS** | **+5.8% UPS** |

**Long Run (`4 × 20000` ticks, checksum `2384382880`):**

| Allocator | Mean / Tick | Run Range (ms) | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 16.384 ms | `15.815 – 17.397` | 61.04 UPS | 11.63 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 15.316 ms | `15.192 – 15.489` | 65.29 UPS | 11.02 ms | +7.0% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **14.364 ms** | `14.311 – 14.384` | **69.62 UPS** | **10.25 ms** | **+14.1% UPS** | **+6.6% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 15.073 ms | `15.032 – 15.100` | 66.34 UPS | 10.83 ms | +8.7% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **14.222 ms** | `14.189 – 14.247` | **70.32 UPS** | **10.16 ms** | **+15.2% UPS** | **+6.0% UPS** |

## How It Works

1. **Unified 24 GiB Virtual Window + Lazy 1 GiB HugeTLB Fronting (Zero Dependencies):**
   Reserves a 1 GiB-aligned 24 GiB contiguous virtual address range backed by `2 MiB` THP, automatically reads `/sys/kernel/mm/hugepages/hugepages-1048576kB/free_hugepages`, and lazily overlays `1 GiB` HugeTLB slices (`MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE | MAP_FIXED`, `FA_LAZY=1`) at the front on demand. Factorio only claims the `1 GiB` huge pages it actually touches (e.g., `5 GiB` on `fse.zip`, `8 GiB` on `dmb_main_research_prod.zip`), keeping working sets inside `1 GiB` TLB entries while spilling seamlessly into `2 MiB` THP for even larger saves. Hot allocator metadata (`meta_pool`, `page_metas`, and `pc_table`) is also `2 MiB`-aligned and backed by `MADV_HUGEPAGE`.
2. **Portable C++ `operator new` Epilogue Unwrapper:**
   Linux Factorio binaries statically link `libstdc++`, funneling almost all C++ allocations through a single `operator new` address. `factorio_alloc` inspects the return-site machine-code epilogue (`test %rax,%rax; je/jne; [add $imm8,%rsp | pop]; ret`) once per unique call site—cached in a `16,384`-entry 4-way set-associative `hash64` table (`wrap_cache`) with wrapper-slot pinning to prevent ASLR/PIE collision thrashing—to unwrap statically linked `operator new` / `operator new[]` / `nothrow new` frames safely without hardcoded addresses, debug symbols, or frame pointers (works on both non-PIE 1.1 and PIE 2.0/2.1).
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
| `FA_POOL_GB` | `0` *(auto)* | Target size (in GiB, `1`–`24`) of 1 GiB HugeTLB backing. `0` automatically claims free 1 GiB huge pages inside a 24 GiB virtual window with seamless 2 MiB THP overflow; `-1` forces 2 MiB THP fallback even if 1 GiB huge pages are available. |
| `FA_LAZY` | `1` | Materialize `1 GiB` HugeTLB slices lazily on demand (`1`) vs. locking `FA_POOL_GB` upfront (`0`). |
| `FA_STATS` | `0` | Set to `1` to print pool peak-live, high-water usage, `meta` usage, `wrap-misses`, and top 15 arenas (with ELF-relative PIE offsets) to `stderr` on exit. |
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
