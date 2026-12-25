# Configuration reference

[Back to README](../README.md)

## Environment variables

### Pool and lifecycle

| Variable | Default | Description |
| :--- | :---: | :--- |
| `FA_POOL_GB` | `0` | Number of 1 GiB HugeTLB pages to use (up to 128). `0` detects the free reservation automatically. `-1` forces the THP fallback. |
| `FA_LAZY` | `1` | Commit each 1 GiB slice on demand. `0` commits the reservation up front. |
| `FA_FORCE_INIT` | `0` | Treat a non-Factorio executable as a target process. |
| `FA_INHERIT` | `0` | Keep `LD_PRELOAD` in the environment for child processes spawned by target processes when set to `1`. |
| `FA_INHERIT_STATS` | `0` | Keep `FA_STATS` in the environment for child processes spawned by target processes when set to `1`. |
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
| `FA_CB_OPT` | `0` | Control behavior worker mode (`0`–`3`, see [technical internals](INTERNALS.md#control-behavior-prefetching-fa_cb_opt)). |
| `FA_CB_PREFETCHW` | `1` | Enable the guarded `FA_CB_OPT=2` state write hint when supported. |
| `FA_CB_BATCH` | `64` | Maximum behaviors claimed at a time (clamped to `8`–`128`). |
| `FA_CB_D1` | `16` | Stage 0 lookahead distance in behaviors. |
| `FA_CB_D2` | `10` | Stage 1 lookahead distance in behaviors. |
| `FA_CB_D3` | `4` | Stage 2 lookahead distance in behaviors. |

The lookaheads are nonnegative and ordered `D1 >= D2 >= D3`. Values outside this order are clamped. Batches of length `D1` or less skip the pipeline.

### Other Linux programs

By default, non-Factorio programs use a 4 GiB pool with the THP fallback. They can allocate beyond the pool through the OS fallback. To force the Factorio initialization path on another executable:

```bash
FA_FORCE_INIT=1 FA_POOL_GB=-1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so your_program
```