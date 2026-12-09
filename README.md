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

**Short Run (`3 × 1000` ticks, checksum `1055561346`):**

| Allocator | Run 1 / 2 / 3 (ms) | Mean / Tick | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | `12.00 / 11.30 / 11.49` | 11.594 ms | 86.25 UPS | 9.87 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | `10.05 / 10.15 / 10.18` | 10.126 ms | 98.76 UPS | 8.53 ms | +14.5% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | `9.58 / 9.53 / 9.68` | **9.600 ms** | **104.17 UPS** | **7.94 ms** | **+20.8% UPS** | **+5.5% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | `9.23 / 9.27 / 9.23` | 9.243 ms | 108.19 UPS | 7.94 ms | +25.4% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **`8.77 / 8.73 / 8.77`** | **8.757 ms** | **114.19 UPS** | **7.59 ms** | **+32.4% UPS** | **+5.6% UPS** |

> **Note:** The Long Run (`2 × 10000` ticks) results below were measured prior to the 4-way set-associative `wrap_cache` + `2 MiB`-aligned THP metadata + `FA_LAZY` update and need to be rerun.

**Long Run (`2 × 10000` ticks, checksum `1638763765`):**

| Allocator | Run 1 / 2 (ms) | Mean / Tick | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | `12.14 / 11.37` | 11.751 ms | 85.10 UPS | 9.60 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | `10.25 / 9.96` | 10.106 ms | 98.95 UPS | 8.22 ms | +16.3% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | `9.63 / 9.72` | **9.672 ms** | **103.39 UPS** | **7.72 ms** | **+21.5% UPS** | **+4.5% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | `9.35 / 9.35` | 9.348 ms | 106.97 UPS | 7.88 ms | +25.7% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **`8.83 / 8.83`** | **8.829 ms** | **113.27 UPS** | **7.37 ms** | **+33.1% UPS** | **+5.9% UPS** |

*(Peak-live memory on `fse.zip` was `4,550 MiB` across `3,365` dedicated arenas with `0.0 MiB` leaked on exit and a `3 µs` spread between the two 10,000-tick runs.)*

#### Factorio 2.0.73 — Space Age 2M ESPM Megabase (`dmb_main_research_prod.zip`)

Run with `--benchmark-verbose all`, reporting steady-state ticks omitting the first 60 warmup ticks (matching `abucnasty/factorio-benchmarks`):

**Short Run (`3 × 1060` ticks, steady-state `60..1059`, checksum `2782012725`):**

| Allocator | Steady Mean (Spread) | Effective UPS | Entity Update | Space Platforms | Control Behavior | Elec/Heat/Fluid/Circuit | Transport Lines | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 24.749 ms (`2,027 µs`) | 40.41 UPS | 12,839 µs | 2,327 µs | 3,179 µs | 2,131 µs | 1,477 µs | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 22.595 ms (`68 µs`) | 44.26 UPS | 11,702 µs | 2,270 µs | 2,970 µs | 1,969 µs | 1,385 µs | +9.5% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **21.516 ms (`55 µs`)** | **46.48 UPS** | **11,031 µs** | **2,253 µs** | **2,842 µs** | **1,923 µs** | 1,404 µs | **+15.0% UPS** | **+5.0% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 20.709 ms (`32 µs`) | 48.29 UPS | 11,081 µs | 2,180 µs | 2,450 µs | 1,639 µs | **1,230 µs** | +19.5% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **19.747 ms (`18 µs`)** | **50.64 UPS** | **10,427 µs** | **2,149 µs** | **2,404 µs** | **1,604 µs** | 1,257 µs | **+25.3% UPS** | **+4.9% UPS** |

> **Note:** The Long Run (`2 × 10000` ticks) results below were measured prior to the 4-way set-associative `wrap_cache` + `2 MiB`-aligned THP metadata + `FA_LAZY` update and need to be rerun.

**Long Run (`2 × 10000` ticks, steady-state `60..9999`, checksum `1927952883`):**

| Allocator | Steady Mean (Spread) | Effective UPS | Entity Update | Space Platforms | Control Behavior | Elec/Heat/Fluid/Circuit | Transport Lines | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 30.048 ms (`1,121 µs`) | 33.28 UPS | 17,131 µs | 2,552 µs | 3,366 µs | 2,251 µs | 1,701 µs | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 26.599 ms (`40 µs`) | 37.59 UPS | 15,069 µs | 2,439 µs | 3,105 µs | 2,016 µs | 1,554 µs | +13.0% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **25.591 ms (`54 µs`)** | **39.08 UPS** | **14,342 µs** | **2,424 µs** | **3,042 µs** | **2,014 µs** | 1,576 µs | **+17.4% UPS** | **+3.9% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 24.660 ms (`83 µs`) | 40.55 UPS | 14,416 µs | 2,351 µs | 2,550 µs | 1,707 µs | **1,387 µs** | +21.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **23.550 ms (`116 µs`)** | **42.46 UPS** | **13,639 µs** | **2,324 µs** | **2,506 µs** | **1,646 µs** | 1,411 µs | **+27.6% UPS** | **+4.7% UPS** |

*(High-water usage on `dmb_main_research_prod.zip` over `2 × 10000` ticks was `7,339 MiB` vs `7,335 MiB` peak-live across `3,826` dedicated arenas—fitting 100% inside 8 of the 10 × 1 GiB HugeTLB pages with `0.0 MiB` leaked on exit. On `perf stat` hardware counters, `factorio_alloc` reduced DRAM cache fills by `-7.9%` vs. 1 GiB `mimalloc` on Factorio 2.0 and `-18.0%` on Factorio 1.1.)*

---

### Machine 2: AMD Ryzen 5 5500 @ 4.27 GHz (Desktop Server, Zen 3, 16 MiB L3, 16 GiB RAM, Fedora 45)

On a faster-clocked desktop CPU with lower thermal throttling, ALU instructions finish sooner and L3/DRAM latency dominates even more—widening `factorio_alloc`'s lead over `mimalloc` to **`+7.0–8.0%` UPS** on Factorio 2.0 (even on automatic `2 MiB THP` fallback with zero 1 GiB huge pages configured):

#### Factorio 1.1.110 — Space Exploration Megabase (`fse.zip`)

**Short Run (`3 × 1000` ticks, checksum `1055561346`):**

| Allocator | Run 1 / 2 / 3 (ms) | Mean / Tick | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | `9.02 / 8.46 / 8.81` | 8.763 ms | 114.11 UPS | 7.76 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | `7.44 / 7.38 / 7.40` | 7.403 ms | 135.08 UPS | 6.64 ms | +18.4% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | `7.08 / 7.04 / 7.01` | **7.040 ms** | **142.05 UPS** | **6.28 ms** | **+24.5% UPS** | **+5.2% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | `7.25 / 7.34 / 7.34` | 7.309 ms | 136.81 UPS | 6.52 ms | +19.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **`6.89 / 6.85 / 6.92`** | **6.889 ms** | **145.15 UPS** | **6.13 ms** | **+27.2% UPS** | **+6.1% UPS** |

> **Note:** The Long Run (`2 × 10000` ticks) results below were measured prior to the 4-way set-associative `wrap_cache` + `2 MiB`-aligned THP metadata + `FA_LAZY` update and need to be rerun.

**Long Run (`2 × 10000` ticks, checksum `1638763765`):**

| Allocator | Run 1 / 2 (ms) | Mean / Tick | Mean UPS | Min Tick Avg | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | `8.96 / 8.45` | 8.704 ms | 114.89 UPS | 7.51 ms | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | `7.23 / 7.30` | 7.268 ms | 137.58 UPS | 6.38 ms | +19.7% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | `6.94 / 6.95` | **6.944 ms** | **144.00 UPS** | **6.08 ms** | **+25.3% UPS** | **+4.7% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | `7.25 / 7.27` | 7.261 ms | 137.72 UPS | 6.38 ms | +19.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **`6.80 / 6.95`** | **6.874 ms** | **145.47 UPS** | **6.08 ms** | **+26.6% UPS** | **+5.6% UPS** |

#### Factorio 2.0.73 — Space Age 2M ESPM Megabase (`dmb_main_research_prod.zip`)

**Short Run (`3 × 1060` ticks, steady-state `60..1059`, checksum `2782012725`):**

| Allocator | Steady Mean (Spread) | Effective UPS | Entity Update | Space Platforms | Control Behavior | Elec/Heat/Fluid/Circuit | Transport Lines | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 20.362 ms (`1,622 µs`) | 49.11 UPS | 11,189 µs | 2,060 µs | 2,216 µs | 1,486 µs | 1,059 µs | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 18.839 ms (`235 µs`) | 53.08 UPS | 10,340 µs | 2,119 µs | **1,926 µs** | 1,556 µs | **906 µs** | +8.1% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **17.521 ms (`2 µs`)** | **57.07 UPS** | **9,578 µs** | **1,979 µs** | 2,011 µs | **1,291 µs** | 961 µs | **+16.2% UPS** | **+7.5% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 18.867 ms (`156 µs`) | 53.00 UPS | 10,302 µs | 2,130 µs | **1,894 µs** | 1,657 µs | **889 µs** | +7.9% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **17.386 ms (`28 µs`)** | **57.52 UPS** | **9,479 µs** | **1,969 µs** | 2,015 µs | **1,286 µs** | 955 µs | **+17.1% UPS** | **+8.5% UPS** |

> **Note:** The Long Run (`2 × 10000` ticks) results below were measured prior to the 4-way set-associative `wrap_cache` + `2 MiB`-aligned THP metadata + `FA_LAZY` update and need to be rerun.

**Long Run (`2 × 10000` ticks, steady-state `60..9999`, checksum `1927952883`):**

| Allocator | Steady Mean (Spread) | Effective UPS | Entity Update | Space Platforms | Control Behavior | Elec/Heat/Fluid/Circuit | Transport Lines | vs. `glibc` | vs. same-page `mimalloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Stock `glibc`** | 24.863 ms (`722 µs`) | 40.22 UPS | 14,841 µs | 2,276 µs | 2,275 µs | 1,780 µs | 1,138 µs | baseline | — |
| **`mimalloc` 3.7 — Large Pages (2 MiB THP)** | 22.324 ms (`39 µs`) | 44.80 UPS | 13,419 µs | 2,249 µs | **2,000 µs** | 1,582 µs | **997 µs** | +11.4% UPS | baseline (THP) |
| **`factorio_alloc` — Large Pages (2 MiB THP)** | **20.737 ms (`36 µs`)** | **48.22 UPS** | **12,355 µs** | **2,119 µs** | 2,110 µs | **1,306 µs** | 1,062 µs | **+19.9% UPS** | **+7.7% UPS** |
| **`mimalloc` 3.7 — Huge Pages (10 × 1 GiB)** | 22.259 ms (`172 µs`) | 44.93 UPS | 13,431 µs | 2,257 µs | 2,030 µs | 1,449 µs | 1,009 µs | +11.7% UPS | baseline (1 GiB) |
| **`factorio_alloc` — Huge Pages (10 × 1 GiB)** | **20.802 ms (`86 µs`)** | **48.07 UPS** | **12,441 µs** | **2,126 µs** | 2,124 µs | **1,307 µs** | 1,053 µs | **+19.5% UPS** | **+7.0% UPS** |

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
