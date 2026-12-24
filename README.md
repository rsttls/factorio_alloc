# factorio_alloc

A standalone Linux `LD_PRELOAD` memory allocator designed to improve Factorio UPS on large saves, including Space Exploration, Space Age and overhaul mods. It reduces translation lookaside buffer (TLB) pressure, groups objects allocated at related call sites, and improves cache locality during simulation ticks.

This release candidate includes the core allocator with ELF-based arena grouping and two opt-in features: huge-page remapping of the executable (`FA_HUGE_TEXT`) and batched prefetching for control behaviors (`FA_CB_OPT`). The allocator has no external allocator dependencies.

This project was developed with the assistance of Google's Gemini Carbon and Gemini Neon. It is experimental software. Test it on a copy of your save and compare simulation checksums and UPS before adopting it.

## Building

Build on x86-64 Linux with GCC, GNU Make and glibc:

```bash
make            # libfactorio_alloc.so, optimized for the build machine
make portable   # libfactorio_alloc_portable.so, targeting x86-64-v3
```

The native binary uses `-march=native`. For another CPU, use the portable build or set `PORTABLE_ARCH` to a compatible architecture (for example `x86-64`). When distributing the library, build against a version of glibc compatible with the target system.

The source modules in `src/` are compiled through `factorio_alloc.c`. To build and run the test suite, use `make test`. See [tests/README.md](tests/README.md) for requirements and additional suites.

## Huge pages

The allocator works with ordinary Linux memory mappings and requests 2 MiB transparent huge pages (THP). Reserving 1 GiB HugeTLB pages is recommended on supported systems with enough RAM.

For example, to reserve eight 1 GiB pages until reboot:

```bash
echo 8 | sudo tee /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages
```

Check the number reserved and free:

```bash
cat /sys/kernel/mm/hugepages/hugepages-1048576kB/{nr,free}_hugepages
```

If fragmentation prevents allocating enough pages at runtime, reserve them at boot by adding `hugepagesz=1G hugepages=8` to the kernel command line. Choose a reservation that fits your save and leaves RAM for the operating system and other applications. `FA_POOL_GB=-1` forces the THP fallback.

When using 1 GiB HugeTLB pages, disable Factorio's non-blocking saving (`non-blocking-saving=false` in `config/config.ini`, `"non_blocking_saving": false` in the server settings). The game forks for such a save. Every 1 GiB page that it changes during the save then needs a second free page, and without one the kernel ends the saving process. Linux 6.17 to 7.3.4 can also lose the pages in the forked process, a bug that is fixed in 6.18.64, 7.3.5 and 7.4. The allocator ends a process that lost them, so it cannot write a broken save. In both cases the game reports that the saving process crashed, and a headless server stops.

## Usage

### Standalone Factorio

```bash
LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so ./bin/x64/factorio
```

The core allocator is enabled with this command. To also try both opt-in features on Factorio 2.x:

```bash
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_STATS=1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so ./bin/x64/factorio
```

### Steam launch options

```bash
LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so %command%
```

For Steam Linux Runtime, use a library path accessible inside the container and a compatible build. Put any additional `FA_*` options before `LD_PRELOAD`.

### Benchmarking

Run a fixed save for a fixed number of ticks with the same game version and mods. Repeat the run with and without each option to compare UPS and simulation checksums.

```bash
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_STATS=1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

### Other Linux programs

By default, non-Factorio programs use a 4 GiB pool with the THP fallback. They can allocate beyond the pool through the OS fallback. To force the Factorio initialization path on another executable:

```bash
FA_FORCE_INIT=1 FA_POOL_GB=-1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so your_program
```

## Core allocator

- **Unified virtual pool.** Reserves up to 128 GiB of virtual address space for Factorio, with lazy 1 GiB HugeTLB backing at the front and seamless overflow into 2 MiB THP. Allocations that exceed the pool can use a separate `mmap` fallback.
- **Call-site promotion and ELF function grouping.** Small numbers of allocations stay in per-class nursery arenas. Frequently allocating sites get dedicated arenas. With `FA_SYM=1` (default), the allocator reads the executable’s ELF `.symtab` and groups promoted sites of the same size class by their enclosing function. This allows related allocations from multiple call sites in a loader or constructor to share an arena. Unresolved callers use individual call sites when symbol grouping is available. If symbols are unavailable or `FA_SYM=0`, grouping uses caller-PC buckets of 256 bytes by default.
- **C++ wrapper unwinding.** The allocator recognizes supported epilogues of statically linked `operator new`, `operator new[]`, and nothrow forms in the executable to attribute allocations to their callers.
- **Slabs and spans.** The pool uses 64 KiB allocation quanta and 32-byte page metadata. Small and medium objects use slabs that can grow geometrically up to 2 MiB. Large objects use contiguous page spans. Per-arena min-heaps and next-fit allocation concentrate live objects in active slabs. Empty slabs can be recycled. Freed pages stay in the pool for reuse until the program calls `malloc_trim`, which returns free 2 MiB ranges to the kernel. 1 GiB HugeTLB pages are never returned.
- **Cache-conscious layout.** 64-byte alignment, odd-cache-line strides and base-offset coloring reduce cache-set conflicts. Worker threads can reuse recently freed objects through per-arena thread-local magazines.

## Huge-page executable remapping (`FA_HUGE_TEXT`)

Huge pages can also reduce instruction and read-only data TLB misses. At startup, the allocator uses the ELF program headers to find complete 2 MiB-aligned portions of the executable's segments. It copies their contents to aligned anonymous mappings, requests THP collapse and remaps them at their original virtual addresses with the appropriate protections.

- `FA_HUGE_TEXT=0` (default) disables remapping.
- `FA_HUGE_TEXT=1` remaps executable segments.
- `FA_HUGE_TEXT=2` also remaps read-only load segments and GNU RELRO ranges.

On Factorio 1.1, the executable and some read-only data can share a segment. Both modes can remap the data within that segment. This feature requires kernel support for `MADV_COLLAPSE`. If collapse or remapping fails, the original segment mapping is retained.

## Control behavior prefetching (`FA_CB_OPT`)

This optional accelerator replaces `ControlBehaviorManager::update` with a batched, three-stage AMAC (Asynchronous Memory Access Chaining) prefetch pipeline. It is designed for Factorio 2.x. The installer uses the executable's ELF `.symtab` to discover the manager and its finish function, and decodes the machine code to recover the relevant field offsets and virtual-table index. Installation requires a recognized layout and a patchable function prologue. The native function must also do nothing besides the behavior updates and the finish calls, so a game version that adds other work to it is not replaced. A stripped binary or an unsupported version leaves the native update function active. Factorio 1.1 has no matching manager update function.

### Pipeline and dispatch

- **Batching.** Each worker claims up to `FA_CB_BATCH` behaviors (64 by default) at a time with an atomic increment, reducing contention on the shared index. The original finish routine runs for each claim.
- **Stage 0 (`D1=16`).** Prefetches the behavior at that lookahead distance into the cache.
- **Stage 1 (`D2=10`).** Reads the behavior's vtable, looks up the pointer adjustment and direct jump target when a supported thunk is recognized, and prefetches its body. The worker reuses the last vtable lookup across adjacent behaviors and keeps a 128-entry thread-local vtable cache.
- **Stage 2 (`D3=4`).** Prefetches the connected red and green wire networks for behaviors whose wire layout was decoded. A disconnected wire uses the behavior address as the hint target.

Each worker uses a fixed dispatch ring and preserves the order of behaviors within a claimed batch. An unresolved thunk target falls back to virtual dispatch. Batches with at most `D1` items use the regular virtual-dispatch loop.

### Modes

| `FA_CB_OPT` | Behavior |
| :---: | :--- |
| `0` | Original Factorio worker (default). |
| `1` | Batched prefetching, using temporal `PREFETCHT0` hints for the behavior body. |
| `2` | Batched prefetching, using non-temporal `PREFETCHNTA` body reads and temporal pointer and network hints. |
| `3` | Batching alone, with regular virtual dispatch. |

### Mode 2 state write hints

For a recognized `GenericOnOffControlBehavior` layout, Stage 1 prefetches the behavior base, the decoded wire fields (one hint if they share a cache line), and offsets `+0x100`, `+0x180` and `+0x1c0`. Mode 2 can replace the final body read hint with `PREFETCHW` at the decoded state byte. This is enabled by default with `FA_CB_PREFETCHW=1`.

The installer requires CPU support for PRFCHW and a decoded state offset between `0x1c0` and `0x1ff`, at least 64 bytes after each wire field. If these conditions fail, the worker uses the read hint. Set `FA_CB_PREFETCHW=0` to disable the write hint. The installer selects the worker once, so the update loop does not repeatedly test the setting.

Prefetch effectiveness depends on the CPU and the distribution of behaviors in the save. The batch-only mode provides a baseline for measuring the effect of prefetching separately from batching.

## Environment variables

### Pool and lifecycle

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` | Number of 1 GiB HugeTLB pages to use (up to 128). `0` detects the free reservation automatically. `-1` forces the THP fallback. |
| `FA_LAZY` | `1` | Commit each 1 GiB slice on demand. `0` commits the reservation up front. |
| `FA_FORCE_INIT` | `0` | Treat a non-Factorio executable as a target process. |
| `FA_INHERIT` | `0` | Keep `LD_PRELOAD` in the environment of target processes when set to `1`. |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` in the environment of target processes when set to `1`. |
| `FA_STATS` | `0` | `1` prints pool usage, flags and the top 25 arenas on exit. `2` shows up to 128 arenas with a peak of at least four pool pages. |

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

### Optional features

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_HUGE_TEXT` | `0` | Executable remapping (`0` off, `1` executable, `2` executable and read-only segments). |
| `FA_CB_OPT` | `0` | Control behavior worker mode (`0`–`3`, see above). |
| `FA_CB_PREFETCHW` | `1` | Enable the guarded Mode 2 state write hint when supported. |
| `FA_CB_BATCH` | `64` | Maximum behaviors claimed at a time (clamped to `8`–`128`). |
| `FA_CB_D1` | `16` | Stage 0 lookahead distance in behaviors. |
| `FA_CB_D2` | `10` | Stage 1 lookahead distance in behaviors. |
| `FA_CB_D3` | `4` | Stage 2 lookahead distance in behaviors. |

The lookaheads are nonnegative and ordered `D1 >= D2 >= D3`. Values outside this order are clamped. Batches of length `D1` or less skip the pipeline.

## Compatibility and diagnostics

The core allocator is designed for Linux Factorio 1.1, 2.0 and 2.1, including stripped executables. `FA_HUGE_TEXT` depends on the ELF segment layout and kernel capabilities. `FA_CB_OPT` uses runtime symbol and layout discovery and does not rely on fixed Factorio function addresses.

Set `FA_STATS=1` to check the allocator's high-water memory usage, peak live pages, arena statistics and effective optional feature settings. The report includes:

- `sym=1(20000 funcs)` for the requested function grouping mode and number of loaded function symbols.
- `htext=2(24M)` for the requested remapping mode and amount successfully remapped.
- `cb=2(b=64,16/10/4,on=1)` for the configured CB mode, effective batch and distances, and whether the detour was installed.
- `cbw=1(state=0x1d8)` when the optional state write hint is active, with the decoded byte offset.
- `[FA DISCOVER]` with the decoded CB layout or `cbm:off` when discovery was unsuccessful.

A large save can exceed the available HugeTLB reservation and continue in the THP portion of the pool. Check `high-water` and `peak-live` when choosing the number of 1 GiB huge pages to reserve.

## License

[MIT](LICENSE)
