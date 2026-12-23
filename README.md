# factorio_alloc

A standalone, zero-dependency Linux `LD_PRELOAD` memory allocator engineered to maximize **Factorio UPS** on large megabases and overhaul mods (Space Exploration, Space Age, Krastorio 2, Pyanodons) while remaining a safe, universal allocator for general programs (`gcc`, `z3`, `python3`, etc.) and older or newer Factorio versions (1.1, 2.0, 2.1.x).

In large Factorio saves, steady-state simulation ticks spend very little time inside `malloc`/`free`—they are overwhelmingly **L3/DRAM latency bound** (often ~0.3–0.4 IPC during pointer-chasing across gigabytes of entities, fluid boxes, belts, and electric networks). `factorio_alloc` reduces TLB pressure, isolates hot entity types from passive map objects and load-time churn, eliminates cache-set aliasing, and pairs cleanly with optional profile-guided slot placement and prefetching accelerators.

> **Disclaimer:** Everything in this repository has been "vibe coded" using **Google's Gemini Carbon and Gemini Neon**. Treat this as an experimental prototype and proof of concept rather than battle-tested production software. I put this together because AI has recently made huge advancements in math and reasoning—not just in headline releases from Anthropic and other AI companies, but also in what I've seen commercially available models pull off at my university. This might be the fastest allocator for Factorio yet, or there might still be plenty of room to push it even further—nobody really knows, but it turns out modern AI is pretty great at this kind of low-level systems optimization.

## Documentation
- **[PGSP.md](PGSP.md)** — Profile-Guided Deterministic Slot Placement (`FA_PGSP_RECORD` / `FA_PGSP_REPLAY`, universal across 1.1 / 2.0 / 2.1+)
- **[PREFETCHING.md](PREFETCHING.md)** — Universal auto-discovered prefetch accelerators (`FA_SCOUT` helper thread & `FA_CB_OPT` AMAC pipeline)
- **[BENCHMARKS.md](BENCHMARKS.md)** — Round 6 extended ablation, Round 5 universal benchmarks (2.1.28, 1.1.110 SE, 2.0.77, topology), contributor 9950X3D/i7-12700KF results, and extended `10k→36k` steady-state deep dive
- **[Tests](tests/README.md)** alongside [CB results](BENCHMARKS.md#patch-3-interleaved-comparison) and [TL timings](BENCHMARKS.md#transport-line-prefetching)
- **[CHANGELOG.md](CHANGELOG.md)** — Chronological optimization history and pruned experiments

## How It Works (Core Allocator)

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
8. **Universal & Wrapper-Process Safe:**
   Automatically detects non-Factorio process names (`gcc`, `z3`, `python3`, `perf`, shells, etc.) and skips 1 GiB HugeTLB reservation, code remapping, and Factorio-specific hooks.

### Optional Accelerators
For maximum UPS on top of the core allocator, see:
- **[PGSP.md](PGSP.md)** — Record a profile with `FA_PGSP_RECORD`, then use `FA_PGSP_REPLAY` in a fresh process. Recording hooks map loads and simulation updates. Replay alone requires no binary patching. See [Choosing the map](PGSP.md#choosing-the-map) for interactive sessions.
- **[PREFETCHING.md](PREFETCHING.md)** — Auto-discovered `FA_SCOUT` helper thread with online A/B auto-tuning (`FA_SCOUT_AUTO=1`, default on), `FA_CB_OPT` batched AMAC pipeline with direct `_ZThn` thunk bypass, and opt-in `FA_TL_OPT`, `FA_SCOUT_MGR`, and dual-scout `FA_SCOUT_THREADS=2`.

The experimental offline workflow derives candidate layouts and compiled Scout hints from one manual PGSP recording. Use the same save, game build, mods and allocator settings when recording and replaying. The workflow has synthetic test coverage. UPS and Factorio checksum comparisons are pending. [Offline PGSP workflow](PGSP.md#experimental-offline-workflow)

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

The allocator build requires `gcc` and `glibc`. The offline PGSP tools use the Python 3 standard library. The source modules under `src/` build through `factorio_alloc.c`.

```bash
make            # native build (-march=native)
make portable   # builds libfactorio_alloc_portable.so (-march=x86-64-v3, override with PORTABLE_ARCH=...)
# or directly:
gcc -O3 -march=native -fno-plt -Wall -Wextra -Werror -shared -fPIC factorio_alloc.c -o libfactorio_alloc.so
```

To run the test suite (requires `g++`/`clang` for the full matrix; C cases — including `universal` — and prologue checks run with `gcc` alone):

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

For **PGSP v2 recording/replay**, see [PGSP.md](PGSP.md). For **zero-profile Tick-1 prefetching (`FA_SCOUT=1`) and `FA_CB_OPT=2`**, see [PREFETCHING.md](PREFETCHING.md).

### Steam Launch Options
```bash
LD_PRELOAD=/path/to/libfactorio_alloc.so %command%
```
*(For Factorio 2.0/2.1 under Steam Linux Runtime, place `libfactorio_alloc.so` (or `libfactorio_alloc_portable.so` from `make portable`) in a path accessible inside the container such as `$HOME`, and compile with `make portable` against an equal-or-older `glibc` if redistributing.)*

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
| `FA_STATS` | `0` | `1` prints pool peak-live, high-water, `meta`, `wrap-misses`, active flags/BuildID, `[FA DISCOVER]`, and top 25 arenas on exit; `2` prints top 128 arenas and calibrated scout lists. |
| `FA_HUGE_TEXT` | `0` | Remap executable/read-only segments onto anonymous `2 MiB` THP pages (`0`=off, `1`=`.text`, `2`=`.text` + `.rodata` + `.data.rel.ro`). Universal via `AT_PHDR`. |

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
| `FA_SURF_SHARD` | `0` | Opt-in per-surface post-load churn sharding inside `hook_eol_scout_*` for non-PGSP callers when `next_arena < 6144`. |

For `FA_PGSP_*` options see [PGSP.md](PGSP.md). For `FA_SCOUT_*`, `FA_PIN_THREADS`/`FA_MAIN_CPU`, and `FA_CB_*` options see [PREFETCHING.md](PREFETCHING.md).

## Compatibility & Notes

* **Factorio 1.1, 2.0, and 2.1+:** Both the core allocator and the optional accelerators (`FA_PGSP_RECORD`, `FA_SCOUT`, `FA_CB_OPT`) use `.symtab` symbol resolution and machine-code auto-decoding with zero BuildID gates and zero hardcoded addresses or struct offsets. Verified on Factorio `1.1.110 SE`, `2.0.77`, and `2.1.28`.
* **Safe fallback guarantee:** All optional hooks default to `0` (off), validate safe non-RIP-relative / non-branching prologues before patching, and silently stay inactive (`on=0`) on stripped binaries, non-Factorio programs, or missing symbols (e.g., `FA_CB_OPT` on Factorio 1.1).
* **Checking memory footprint:** On large Space Age or Space Exploration saves, run once with `FA_STATS=1` to inspect `high-water` and `peak-live` memory usage and confirm how many `1 GiB` huge pages the save uses.
