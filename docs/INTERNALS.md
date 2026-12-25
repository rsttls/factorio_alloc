# Technical internals

[Back to README](../README.md)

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

This optional accelerator replaces `ControlBehaviorManager::update` with a batched, three-stage AMAC (Asynchronous Memory Access Chaining) prefetch pipeline. It is designed for Factorio 2.x. The installer uses the executable's ELF `.symtab` to discover the manager and its finish function, and decodes the machine code to recover the relevant field offsets and virtual-table index. Installation requires a recognized layout and a patchable function prologue. Before the installation a small interpreter runs the native function on made-up behavior lists. It has to update every behavior once and in order and to finish each claimed batch, with the same arguments as the replacement and without any other work. A game version that changes any of this is not replaced. A stripped binary or an unsupported version leaves the native update function active, and the allocator prints `[FA] warn: FA_CB_OPT has no effect` to stderr at startup. Factorio 1.1 has no matching manager update function.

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
