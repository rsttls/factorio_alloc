# Configuration reference

[Back to README](../README.md)

## Recommended settings

See [compatibility](../README.md#compatibility) for the tested x86-64 Linux builds. The core allocator matches `main`. The default [launch command](../README.md#quick-start) enables the full preset for Factorio. Use `FA_ALL_OPT=0` for the core allocator alone.

The tables show Factorio defaults. Individual variables override the preset. For example, `FA_RADAR_SCAN=0` keeps chart lookup optimization but leaves sector selection to Factorio. Use `FA_STATS=1` to [check which hooks installed](TROUBLESHOOTING.md#compatibility-and-diagnostics).

## Environment variables

### Pool and lifecycle

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` | Number of 1 GiB HugeTLB pages to use (up to 128). `0` detects the free reservation automatically. `-1` forces the THP fallback. |
| `FA_LAZY` | `1` | Commit each 1 GiB slice on demand. `0` commits the reservation up front. |
| `FA_FORCE_INIT` | `0` | Force target initialization in another program. The game preset stays off unless explicitly enabled. |
| `FA_INHERIT` | `0` | Keep `LD_PRELOAD` in the environment for child processes spawned by target processes when set to `1`. |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` in the environment for child processes spawned by target processes when set to `1`. |
| `FA_STATS` | `0` | `1` prints pool usage, flags and up to 25 arenas on exit. `2` adds [feature diagnostics](TROUBLESHOOTING.md#compatibility-and-diagnostics) and shows up to 128 arenas with a peak of at least four pool pages. |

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
| `FA_ALL_OPT` | `1` | Set to `0` to disable executable remapping, control behavior, energy, entity and radar optimizations unless individually requested. `FA_OPT_ALL` is an alias. A nonempty `FA_ALL_OPT` takes precedence. |
| `FA_HUGE_TEXT` | `2` | Executable remapping (`0` off, `1` executable, `2` executable and read-only segments). |
| `FA_CB_OPT` | `2` on AMD, `1` elsewhere | Control behavior worker mode (`0`–`3`, see [technical internals](INTERNALS.md#control-behavior-prefetching-fa_cb_opt)). |
| `FA_CB_PREFETCHW` | `1` | Enable the guarded `FA_CB_OPT=2` state write hint when supported. |
| `FA_CB_BATCH` | `64` | Maximum behaviors claimed at a time (clamped to `8`–`128`). |
| `FA_CB_D1` | `16` | Stage 0 lookahead distance in behaviors. |
| `FA_CB_D2` | `10` | Stage 1 lookahead distance in behaviors. |
| `FA_CB_D3` | `4` | Stage 2 lookahead distance in behaviors. |
| `FA_EN_OPT` | `1` | AVX2 demand and distribution loops (`0` off, `1` zero-skip + condstore, `2` +prefetch, `3` branchless + condstore). |
| `FA_EN_SPARSE` | `1` | Sparse full-power energy updates (`0` off, `1` replay + prefetch, `2` diagnostic verify, `3` replay no-prefetch). |
| `FA_EN_SPARSE_THRESH` | `25` | Max percentage of changed 4-wide blocks for sparse replay (clamped to `1`–`100`). |
| `FA_EN_WINDOW` | `1` | Parallel `getDemand` calculation (`0` off, `1` two threads, `2` diagnostics only, `3` two threads with serial verification, `4` three threads, `5` four threads). |
| `FA_EN_WINDOW_MIN` | `4096` | Minimum source count in a window (clamped to `256`–`65536`). Counts one contiguous range on source mappings or two or more eligible groups on 2.1.28. |
| `FA_EOL_OPT` | `2` | Synchronous main-thread `EntityOrderList::update` AMAC prefetcher (`0` off, `1` first six mask bits, `2` all available lists, `3` deeper lookahead). |
| `FA_EOL_MASK` | `0` | Decimal bitmask for `FA_EOL_OPT`. Zero uses the mode's default lists. Bits 0 through 7 select inserters, assembling machines, furnaces, labs, asteroids, projectiles, asteroid collectors and radars, respectively. |
| `FA_RADAR_OPT` | `1` | BMI2 `PDEP` for pending-chunk lookups (`0` off, `1` assembly, `2` shadow verify, `3` C detour). |
| `FA_RADAR_SCAN` | `4` | BMI2 radar sector search (`0` off, `1` ordered axes, `2` shadow verify, `3` ordered + prefetch, `4` columns-first, `5` columns-first + prefetch). |

The control behavior lookaheads are nonnegative and ordered `D1 >= D2 >= D3`. Values outside this order are clamped. Batches of length `D1` or less skip the pipeline.

The three energy options share AVX2 demand hooks. If the CPU or OS lacks AVX2 support, all three stay inactive even when explicitly requested. On supported CPUs, sparse replay and parallel windows can each install these hooks even with `FA_EN_OPT=0`. To disable all energy changes while keeping the other `FA_ALL_OPT=1` settings, set `FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=0`.

On source mappings (1.1.110, tested 2.0 builds, 2.1.7 and 2.1.18), `FA_EN_SPARSE_THRESH` applies to batches of up to 256 contiguous sources. `FA_EN_WINDOW=2` counts ranges meeting the size threshold without dispatching workers. The [technical notes](INTERNALS.md#electric-networks) describe how these paths differ from 2.1.28.

### Process detection

The allocator checks whether the executable name starts with `factorio`. It identifies compatible implementations from the executable at startup. The version number alone cannot enable a hook. The game hooks need matching ELF symbols and machine code even with `FA_SYM=0`.

### Other Linux programs

By default, non-Factorio programs use a 4 GiB pool with the THP fallback. They can allocate beyond the pool through the OS fallback. For allocator testing, the following command forces target initialization with the THP fallback.

```bash
FA_FORCE_INIT=1 FA_POOL_GB=-1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so your_program
```
