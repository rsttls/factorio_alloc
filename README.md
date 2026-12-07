# factorio_alloc

A standalone, zero-dependency Linux `LD_PRELOAD` memory allocator engineered specifically to maximize **Factorio UPS** on large megabases and overhaul mods (Space Exploration, Space Age, Krastorio 2, Pyanodons).

In large Factorio saves, steady-state simulation ticks spend very little time inside `malloc`/`free`—they are overwhelmingly **L3/DRAM latency bound** (often ~0.3–0.4 IPC during pointer-chasing across gigabytes of entities, fluid boxes, belts, and electric networks). `factorio_alloc` beats both stock `glibc` and 1 GiB HugeTLB `mimalloc` by eliminating TLB pressure, isolating hot entity types from passive map objects and load-time churn, and eliminating cache-set aliasing.

## Benchmark Results

Measured on **Factorio 1.1.110 (Space Exploration megabase `fse.zip`, 1000 ticks × 3 runs, checksum `1055561346`)** on an AMD Ryzen 7 5800H (Zen 3, 16 MiB shared L3, 8 × 1 GiB HugeTLB pages, Fedora Linux):

| Allocator | Mean / Tick | Mean UPS | Min Tick Avg | Max Tick Avg | vs. `mimalloc` (2 MiB THP) | vs. `mimalloc` (1 GiB) |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`mimalloc` 3.7 (2 MiB THP)** | 13.010 ms | 76.9 UPS | 9.326 ms | 53.54 ms | baseline | — |
| **`mimalloc` 3.7 (8 × 1 GiB HugeTLB, `PURGE_DELAY=-1`)** | 9.342 ms | 107.0 UPS | 8.086 ms | 39.43 ms | +39.2% UPS | baseline |
| **`factorio_alloc` (8 × 1 GiB unified)** | **8.708 ms** | **114.8 UPS** | **7.597 ms** | **37.74 ms** | **+49.3% UPS** | **+7.3% UPS** |

### Hardware PMU Counters (`perf stat`, 1000-tick run)

| Metric | `mimalloc` 3.7 | `factorio_alloc` | Delta |
| :--- | :---: | :---: | :---: |
| **DRAM Fills (`ls_any_fills_from_sys.mem_io_local:u`)** | 956.0 M | **784.3 M** | **-171.8 M (-18.0%)** |
| **L2 Fills (`ls_any_fills_from_sys.lcl_l2:u`)** | 1,812.8 M | **2,059.3 M** | +13.6% *(hits shifted up from DRAM)* |
| **User Cycles (`cycles:u`)** | 244.86 B | **214.40 B** | **-12.4%** |

*(Earlier stock `glibc` total elapsed benchmark time was 43.9s vs. 32.3s with `factorio_alloc`.)*

## How It Works

1. **Unified 1 GiB HugeTLB Pool (Standalone, Zero Dependencies):**
   Maps a single contiguous `MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE` pool (default `8 GiB`, with automatic descending fallback down to `1 GiB` and `2 MiB` THP / OS `mmap` fallback if HugeTLB pages are unavailable). All allocations—from `8 B` small objects up to multi-megabyte simulation arrays (`std::vector<FluidBox>`, `CompactDeque<ItemOnTransportLine>`, `FlowStatistics`)—live inside the same 4–6 L1 dTLB entries.
2. **Portable C++ `operator new` Epilogue Unwrapper:**
   Linux Factorio binaries statically link `libstdc++`, funneling almost all C++ allocations through a single `operator new` address. `factorio_alloc` inspects the return-site machine-code epilogue (`test %rax,%rax; je/jne; [add $imm8,%rsp | pop]; ret`) once per unique call site to unwrap statically linked `operator new` / `operator new[]` / `nothrow new` frames safely—without hardcoded addresses, debug symbols, or frame pointers.
3. **Call-Site Promotion + L1d TLS Lookaside Cache:**
   Cold singleton sites (`< 32` allocations) pack tightly into per-class nursery arenas, while high-volume entity constructors, Lua GC pools, and temporary load-time churn sites promote into dedicated type-homogeneous arenas (up to `4,096`). Passive map objects (`ResourceEntity`, `Tree`, `Rail`, `TransportBelt`) and dead load-time holes no longer pollute cache lines of active ticked entities. A 2 KiB `initial-exec` TLS lookaside cache prevents mid-tick allocations from evicting simulation data from L2/L3.
4. **Geometric Slabs + Exact Binary Min-Heap Compaction:**
   Dedicated arenas grow slabs geometrically from `64 KiB` up to `2 MiB` (`64 KiB` base quantum), always allocating from the exact lowest physical slab address and lowest free bitmap bit (`__builtin_ctzll`). Completely emptied transient slabs are recycled immediately back to the global pool.
5. **Zero-Cost Tail-Slack Cache Coloring & Power-of-2 Anti-Aliasing:**
   Power-of-2 classes (`512`, `1024`, `2048`, `4096`, `8192`, `16384`, `32768 B`) use odd multiples of 64 bytes, and both slabs and large multi-page spans stagger their starting address within natural unused page tail slack so array headers spread uniformly across all L1d and L2 cache sets.
6. **Wrapper-Process Safe:**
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
| `FA_POOL_GB` | `8` | Target size (in GiB, `1`–`12`) of the contiguous 1 GiB HugeTLB / THP pool. |
| `FA_STATS` | `0` | Set to `1` to print pool high-water usage and top 15 arenas to `stderr` on exit. |
| `FA_UNWRAP` | `1` | Unwrap statically linked C++ `operator new` frames (`0` disables unwrapping). |
| `FA_PROMOTE` | `32` | Allocations before a `(size_class, caller_pc)` site promotes from nursery to a dedicated arena (`0` disables). |
| `FA_GEOM_SLAB` | `2` | Geometric slab growth for dedicated arenas: `0` = fixed `64K`/`256K`, `1` = up to `1 MiB`, `2` = up to `2 MiB`. |
| `FA_FULL_RECYCLE` | `1` | Reclaim 100%-emptied dedicated slabs down to 0 (`1`) vs. keeping 1 cached slab (`0`). |
| `FA_COLOR` | `1` | Odd-64B stride coloring on power-of-2 size classes (`512 B` – `32 KiB`). |
| `FA_SLACK_COLOR` | `1` | Zero-cost 64-byte base offset staggering inside natural slab/span tail slack. |
| `FA_A48` | `0` | Up-align `33..48 B` allocations to `64 B` (`0` = dense `48 B` slots, `1` = `64 B`). |
| `FA_A600` | `1` | Up-align `577..608 B` allocations to `640 B` (`64 B`-aligned `Inserter` headers). |
| `FA_ALLOW_8B` | `1` | Pack `1..8 B` allocations into `8 B` slots (`0` uses `16 B`). |
| `FA_TIGHT` | `0` | Use uncolored tight slots for `2120 B` (`2128 B`) and `4640 B` (`4640 B`). |
| `FA_FORCE_INIT` | `0` | Set to `1` to force 1 GiB HugeTLB initialization even for non-Factorio process names. |

## Factorio 2.0 / 2.1 Space Age Notes

* The core engine—unified 1 GiB HugeTLB pool, portable `operator new` epilogue unwrapper, nursery-to-dedicated promotion, geometric slabs, and tail-slack coloring—is version-independent and works directly on Factorio 2.0/2.1 Space Age.
* On large multi-planet Space Age saves, run once with `FA_STATS=1` to check `high-water` memory usage; if it approaches `FA_POOL_GB`, reserve additional 1 GiB huge pages and raise `FA_POOL_GB` accordingly.
