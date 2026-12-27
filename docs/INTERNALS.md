# Technical internals

[Back to README](../README.md)

The `universal` branch supports multiple x86-64 Linux layouts. It shares the core allocator and executable remapping with `main` and extends control behavior prefetching to earlier 2.0 builds. The default [`FA_ALL_OPT=1` preset](CONFIGURATION.md#optional-features) also enables the electric network, entity update and radar optimizations described below.

## Core allocator

- **Unified virtual pool.** Reserves up to 128 GiB of virtual address space for Factorio, with lazy 1 GiB HugeTLB backing at the front and seamless overflow into 2 MiB THP. Allocations that exceed the pool can use a separate `mmap` fallback.
- **Call-site promotion and ELF function grouping.** Small numbers of allocations stay in per-class nursery arenas. Frequently allocating sites get dedicated arenas. With `FA_SYM=1` (default), the allocator reads the executable’s ELF `.symtab` and groups promoted sites of the same size class by their enclosing function. This allows related allocations from multiple call sites in a loader or constructor to share an arena. Unresolved callers use individual call sites when symbol grouping is available. If symbols are unavailable or `FA_SYM=0`, grouping uses caller-PC buckets of 256 bytes by default.
- **C++ wrapper unwinding.** The allocator recognizes supported epilogues of statically linked `operator new`, `operator new[]`, and nothrow forms in the executable to attribute allocations to their callers.
- **Slabs and spans.** The pool uses 64 KiB allocation quanta and 32-byte page metadata. Small and medium objects use slabs that can grow geometrically up to 2 MiB. Large objects use contiguous page spans. Per-arena min-heaps and next-fit allocation concentrate live objects in active slabs. Empty slabs can be recycled. Freed pages stay in the pool for reuse until the program calls `malloc_trim`, which returns free 2 MiB ranges to the kernel. 1 GiB HugeTLB pages are never returned.
- **Cache-conscious layout.** 64-byte alignment, odd-cache-line strides and base-offset coloring reduce cache-set conflicts. Worker threads can reuse recently freed objects through per-arena thread-local magazines.

## Huge-page executable remapping (`FA_HUGE_TEXT`)

Huge pages can also reduce instruction and read-only data TLB misses. At startup, the allocator uses the ELF program headers to find complete 2 MiB-aligned portions of the executable's segments. It copies their contents to aligned anonymous mappings, requests THP collapse and remaps them at their original virtual addresses with the appropriate protections.

- `FA_HUGE_TEXT=0` disables remapping.
- `FA_HUGE_TEXT=1` remaps executable segments.
- `FA_HUGE_TEXT=2` (default) also remaps read-only load segments and GNU RELRO ranges.

Executable remapping requires kernel support for `MADV_COLLAPSE`. If collapse or remapping fails, the original segment mapping is retained.

## Control behavior prefetching (`FA_CB_OPT`)

This optional accelerator replaces `ControlBehaviorManager::update` with a batched, three-stage AMAC (Asynchronous Memory Access Chaining) prefetch pipeline. The installer uses the executable's ELF `.symtab` to discover the manager and its finish function, and decodes the machine code to recover the relevant field offsets and virtual-table index. Installation requires a recognized layout and a patchable function prologue. Before the installation a small interpreter runs the native function on made-up behavior lists. It has to update every behavior once and in order and to finish each claimed batch, with the same arguments as the replacement and without any other work. A stripped binary or an unrecognized layout leaves the native update function active, and the allocator prints `[FA] warn: FA_CB_OPT has no effect` to stderr at startup.

On 2.0.7, the worker takes no index argument. It atomically reserves a separate output slot before claiming any batches. On 2.0.32 the caller supplies the index. The interpreter checks output selection, the 56-byte stride and the final batch on both layouts. These workers finish and return as soon as a batch reaches the end of the list.

### Pipeline and dispatch

- **Batching.** Each worker claims up to `FA_CB_BATCH` behaviors (64 by default) at a time with an atomic increment, reducing contention on the shared index. The original finish routine runs for each claim.
- **Stage 0 (`D1=16`).** Prefetches the behavior at that lookahead distance into the cache.
- **Stage 1 (`D2=10`).** Reads the behavior's vtable, looks up the pointer adjustment and direct jump target when a supported thunk is recognized, and prefetches its body. The worker reuses the last vtable lookup across adjacent behaviors and keeps a 128-entry thread-local vtable cache.
- **Stage 2 (`D3=4`).** Prefetches the connected red and green wire networks for behaviors whose wire layout was decoded. A disconnected wire uses the behavior address as the hint target.

Each worker uses a fixed dispatch ring and preserves the order of behaviors within a claimed batch. An unresolved thunk target falls back to virtual dispatch. Batches with at most `D1` items use the regular virtual-dispatch loop.

### Modes

| `FA_CB_OPT` | Behavior |
| :---: | :--- |
| `0` | Original Factorio worker. |
| `1` | Default outside AMD. Batched prefetching using temporal `PREFETCHT0` hints for the behavior body. |
| `2` | Default on AMD. Batched prefetching using non-temporal `PREFETCHNTA` body reads and temporal pointer and network hints. |
| `3` | Batching alone, with regular virtual dispatch. |

### Mode 2 state write hints

For a recognized `GenericOnOffControlBehavior` layout, Stage 1 prefetches the behavior base, the decoded wire fields (one hint if they share a cache line), and offsets `+0x100`, `+0x180` and `+0x1c0`. Mode 2 can replace the final body read hint with `PREFETCHW` at the decoded state byte. This is enabled by default with `FA_CB_PREFETCHW=1`.

The installer requires CPU support for PRFCHW and a decoded state offset between `0x1c0` and `0x1ff`, at least 64 bytes after each wire field. If these conditions fail, the worker uses the read hint. Set `FA_CB_PREFETCHW=0` to disable the write hint. The installer selects the worker once, so the update loop does not repeatedly test the setting.

Prefetch effectiveness depends on the CPU and the distribution of behaviors in the save. The batch-only mode provides a baseline for measuring the effect of prefetching separately from batching.

## Electric networks

All three energy settings require AVX2. Startup checks the ELF symbols and the instructions at the demand and distribution loops. It leaves unsupported loops native.

### Source groups on 2.1.28

The preset requests three related optimizations for `ElectricSourceGroup::getDemand` and `useDemand`.

- `FA_EN_OPT=1` processes four values at a time, skips zero-demand blocks and avoids redundant stores. Partial-power calculations keep multiplication and addition separate to preserve Factorio's rounding.
- `FA_EN_SPARSE=1` records changed blocks during demand calculation. At full power, eligible groups can update just those blocks. If more than 25% of the blocks change, the default threshold sends the group through the dense path.
- `FA_EN_WINDOW=1` divides demand calculations between the calling thread and one helper. A window needs at least two eligible groups with non-overlapping buffers and at least 4,096 sources in total by default. Work is assigned largest group first. Results are consumed in game traversal order.

Sparse replay and parallel windows also need the network manager hook. Parallel windows require a recognized network layout. See [diagnostics](TROUBLESHOOTING.md#compatibility-and-diagnostics) to distinguish installation from actual use.

### Source mappings on 1.1.110, the tested 2.0 builds, 2.1.7 and 2.1.18

`ElectricSubNetwork::getDemand` accumulates a running sum across source mappings. Distribution is inside `ElectricNetwork::useDemand` on 1.1 and `ElectricSubNetwork::useDemand` on the 2.x builds with source mappings. The installer matches the complete set of limited and unlimited loops before changing any of them. Each match checks the compiled instructions, source stride, shared-list loads and branch destinations. The game retains control of shared sources, quality scaling, priority and statistics.

- The AVX2 loops process four 64-byte sources together and preserve the order of every nonzero contribution. Multiplication and addition round separately.
- On 2.1.7 and 2.1.18, full power has a separate path. Unlimited sources copy capacity directly. Limited sources add the limit to stored energy, then clamp to capacity. The game handles sources with individual quality in separate loops.
- At full power, sparse distribution checks buffers again just before use. Another network can have visited them since demand calculation. A bounded mask records which four-source blocks still need work.
- A parallel window splits one contiguous range between workers. Workers return one result per source in scratch storage. The owner waits for all results, then writes buffers and adds demand to the incoming sum in native order. Small ranges, ranges above 131,072 sources and concurrent callers use the serial path.

## Entity updates

With `FA_EOL_OPT=2`, the installer checks up to eight entity update loops. Each recognized loop prefetches upcoming list nodes and entity data while updates stay on the main thread. The 2.1.28 Lab bridge also checks energy and handles deactivation. On the seven earlier builds the installer changes only prefetch hints after a sentinel check. Some builds inline all the lists in one function. On 2.1.7 the installer follows direct calls to the individual list functions. The original loop updates the iterator and calls the entity. The 1.1 build has no asteroids or asteroid collectors. Unrecognized loops keep their native implementation. A positive `FA_EOL_MASK` selects individual lists using the [documented bit positions](CONFIGURATION.md#optional-features).

## Radar

Both radar hooks require BMI2. On 2.1.28, `FA_RADAR_OPT=1` uses the `PDEP` instruction to interleave coordinate bits for `Chart::beingProcessed` lookups. `FA_RADAR_SCAN=4` searches chart columns and uses the original ring order to select the first eligible sector. If it encounters an unqueued hole, it retries in ring order.

On 2.0.7, 2.0.32 and 2.1.7 the pending-bit check runs inside `Radar::scanSector`. The other tested builds before 2.1.28 inline it in `Radar::update`. The library recognizes a separate Morton key function or an inline lookup. The sector search accounts for signed column and row origins and 32-bit or 64-bit scan ticks. A column pass tracks the earliest missing sector by native ring rank. Both native exits handle chart requests, chunk creation and events. Unsupported radii and searches crossing the map boundary continue in the original loop.

The [Factorio correctness scenario](../tests/README.md#factorio-correctness-checks) compares selected energy values, research progress and radar events against native Factorio. The 2.x server tests also compare signals from 72 feedback circuits.
