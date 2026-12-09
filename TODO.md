# TODO — bugs, issues, and improvements for `factorio_alloc.c`

Found during code review on 2026-12-09. Nothing in `factorio_alloc.c` or
`README.md` has been modified yet; everything below is open.

Severity:
- **Critical / Confirmed bugs** = reproduced or clear correctness/safety bugs.
- **High** = can hurt a normal Factorio session.
- **Medium** = hurts in edge cases or non-Factorio processes.
- **Low** = cleanup, standards compliance, or maintenance debt.

---

## Confirmed bugs

### 1. `fork()` deadlock (missing `pthread_atfork` handlers)
**Where:** [`on_load`](factorio_alloc.c#L882), [`spin_lock`](factorio_alloc.c#L208)

There are no `pthread_atfork` handlers. `glibc` only protects its *own* malloc
locks across `fork()`. Factorio's non-blocking autosave calls `fork()` while
worker threads are running and allocating. If any worker holds `pc_lock`, an
arena lock, `pool_lock`, `meta_lock`, or `os_lock` at the moment of `fork()`,
the child inherits that lock in the held state with no thread to release it,
and spins forever on its first allocation.

**Observed:** 9/2000 and 53/2000 forked children deadlocked in a 6-thread
reproducer (vs. 0/2000 on `glibc` and 0/4000 with handlers installed).

**Fix:** Register `pthread_atfork(prepare, parent, child)` in `on_load()`.
Acquire locks in the existing hierarchy order in `prepare` (`pc_lock` →
`arenas[0..next_arena-1].lock` → `pool_lock` → `meta_lock` → `os_lock`) and
release them in reverse order in both `parent` and `child`.

### 2. Unbounded metadata leak when slab head pages are reused as large spans
**Where:** [`PageMeta` union](factorio_alloc.c#L66-L69), [`pool_free_pages`](factorio_alloc.c#L493), [`large_span_alloc`](factorio_alloc.c#L1133), [`query_usable_size`](factorio_alloc.c#L1412)

`PageMeta.bm` (slab bitmap pointer) shares a `union` with `usable_bytes` (used
by `KIND_LARGE_HEAD`). When a recycled slab head page is later allocated as a
large span, `pm->usable_bytes = span_bytes - bias` overwrites `pm->bm`, and
`pool_free_pages(..., clear_bm=1)` clears it to `NULL` on free. Because the
allocator picks the lowest physical page address first, slab pages and large
spans routinely churn over the same page indices. Each cycle permanently leaks
the previous slab bitmap in `meta_pool` (128 MiB bump allocator), and once
`meta_pool` fills up, every new bitmap becomes a permanent `mmap()`.

**Observed:** `meta:` grew by 1.2 MiB per 20,000 churn cycles with no upper
bound (vs. 0.0 MiB after separating them).

**Fix:** Remove the union and `usable_bytes` completely; keep `uint64_t *bm`
untouched when a page is freed or used as a large span, and compute a large
span's usable size on the fly as `((size_t)pm->free_count << PAGE_SHIFT) - pm->base_bias`.
`sizeof(PageMeta)` stays 32 bytes.

### 3. `is_target_process()` deny-list silently disables the allocator under wrappers
**Where:** [`is_target_process`](factorio_alloc.c#L586), [`unsetenv("LD_PRELOAD")`](factorio_alloc.c#L872), [`README.md`](README.md#L145)

`is_target_process()` skips only a hardcoded deny-list (`perf`, `sh`, `bash`,
`zsh`, `env`, `lsb_release`, `getopt`, `grep`). Any other launcher between the
shell and the game — `taskset`, `nice`, `numactl`, `chrt`, `strace`, Steam's
launch wrapper / `pressure-vessel`, Python scripts — is treated as the target
process. That wrapper claims huge pages and calls `unsetenv("LD_PRELOAD")`, so
the actual `factorio` binary silently runs on stock `glibc` malloc without any
warning.

**Observed:** `LD_PRELOAD=./libfactorio_alloc.so taskset -c 0 sh -c 'echo [$LD_PRELOAD]'`
printed `[]`.

**Fix:** Switch to an allow-list: return `1` only when
`FA_FORCE_INIT=1` or `strncmp(prog, "factorio", 8) == 0`. Also raise the
non-target fallback pool from 256 MiB ([line 742](factorio_alloc.c#L742)) to
4 GiB (virtual, `MAP_NORESERVE`) so wrappers don't hit `os_fallback_alloc`
under load, and update `README.md`.

### 4. Call sites at probe distance 16..63 never promote and take `pc_lock` forever
**Where:** [`lookup_or_promote_arena`](factorio_alloc.c#L967-L1004)

The lock-free probe checks only 16 slots (`pr < 16`) and increments
`pc_table[idx].hits` there. The locked fallback checks up to 64 slots
(`pr < 64`), finds `k == key`, and checks `if (pc_table[idx].hits >= thresh)`
([line 996](factorio_alloc.c#L996)) without incrementing `hits`. Any call site
inserted at probe offset 16..63 stays at `hits == 1` forever: it never promotes
to a dedicated arena and acquires the global `pc_lock` on every single
allocation.

**Fix:** Atomically increment `pc_table[idx].hits` in the locked `k == key`
branch as well before testing `>= thresh`.

### 5. Integer overflow in `pvalloc()`
**Where:** [`pvalloc`](factorio_alloc.c#L1533)

`(size + 4095ULL) & ~4095ULL` wraps around to `0` for `size > SIZE_MAX - 4095`,
and `rsz ? rsz : 4096ULL` turns it into a 4096-byte allocation.

**Observed:** `pvalloc(SIZE_MAX - 100)` returned a valid 64 KiB block instead
of `NULL`.

**Fix:** Check `if (size > SIZE_MAX - 4095ULL) { errno = ENOMEM; return NULL; }`
before rounding.

---

## High

### 6. Spinlocks spin while the kernel zeroes 1 GiB
**Where:** [`ensure_pool_1g_slices`](factorio_alloc.c#L399), called from [`pool_alloc_pages`](factorio_alloc.c#L423); [`spin_lock`](factorio_alloc.c#L208)

With `FA_LAZY=1`, the first allocation that crosses into a new GiB calls
`mmap(MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE)`. The kernel zeroes the whole
1 GiB page inside that call (~50–100 ms). The call runs while holding
`pool_lock`, and usually an arena lock too, because `arena_alloc` calls
`pool_alloc_pages` with `a->lock` held.

The locks spin and never sleep. Every other thread that needs a page, or wants
that arena, spins with `pause` for the whole time and wastes a core. The same
happens whenever the scheduler preempts a lock holder, which is likely with
16 worker threads plus render, sound, and network threads on 8–16 cores.

**Impact:** A stutter of several frames each time the save grows past a GiB
boundary during play, with all cores at 100%. Spinning on preempted lock
holders also adds tail latency.

**Fix:**
- Reserve the slice under `pool_lock` (advance `pool_huge_off` and mark the
  range as materializing), drop the lock, `mmap` it, then publish. Or fault the
  next GiB slice ahead of time from a background thread.
- Make the spinlocks spin briefly, then sleep on a `futex`, at least for
  `pool_lock`, `meta_lock`, and `pc_lock`.

### 7. "Main thread" detection is a guess that only holds in benchmark mode
**Where:** `tls_is_main = 1` in [`ensure_init`](factorio_alloc.c#L660) / [`on_load`](factorio_alloc.c#L883); used in [`arena_alloc`](factorio_alloc.c#L1150) and [`dispatch_free`](factorio_alloc.c#L1372)

The per-thread free cache (`FA_WTLS`) is disabled only for the thread that ran
the constructor. The README says this keeps "main-thread save-load spatial
bitmap ordering 100% intact". In `--benchmark` mode the game update runs on
that thread; in normal interactive play Factorio may run its update loop on a
different thread, silently giving it the cached-free behaviour meant only for
workers.

**Impact:** Benchmark numbers may not match normal gameplay.

**Fix:** Measure per-thread allocation counts during real play to verify which
thread owns the simulation loop, or remove the main-thread special case and
decide per arena or per size class instead.

---

## Medium

### 8. Alignments from 128 to 4096 bytes cost a full 64 KiB page each
**Where:** [`dispatch_aligned_alloc`](factorio_alloc.c#L1295) → [`large_span_alloc`](factorio_alloc.c#L1105)

Only alignments ≤ 64 are served from slabs. Anything larger goes to
`large_span_alloc`, which always takes at least one 64 KiB page. Measured:
1000 × `posix_memalign(128, 64)` consumed 62.8 MiB (1024× blowup). `valloc` and
`aligned_alloc(4096, small)` have the same problem.

Slot sizes ≥ 512 B are odd multiples of 64 (`FA_ODD64`), so no normal size
class is ever a multiple of 128; the fix cannot reuse the normal classes.

**Impact:** Any `alignas(128)` type, `std::aligned_alloc` with page alignment,
or third-party library code wastes memory.

**Fix:** Add up to 9 lazily created "aligned arenas" with power-of-two slot
sizes from 128 B to 32 KiB. Reach them only from `dispatch_aligned_alloc`, and
suppress slab coloring (`base_bias = 0`; add a `no_color` flag to `Arena`).
Slab bases are 64 KiB aligned, so every slot is aligned to its own size. Free,
usable size, and `WTLS` work unchanged through `pm->arena_id`.

### 9. Hard cliff once the 24 GiB pool is full
**Where:** [`MAX_POOL_GB`](factorio_alloc.c#L47), [`MAX_OS_FALLBACKS`](factorio_alloc.c#L57), [`arena_alloc` fallback](factorio_alloc.c#L1181), [`os_fallback_alloc`](factorio_alloc.c#L1038)

When `pool_alloc_pages` fails, even a 16-byte `malloc` becomes
`os_fallback_alloc(req_size, 16)`. That bumps alignment to 4096, so every call
is its own `mmap` of at least 8 KiB. The tracking table holds 16,384 entries;
when it fills, `malloc` returns `NULL` without setting `errno`.

**Impact:** Very large saves (Pyanodons or multi-planet Space Age on 32+ GiB
RAM) go from fast → one syscall per `malloc` → crash.

**Fix:** Reserve additional virtual windows on demand, or reserve a much larger
virtual window (`MAP_NORESERVE` costs nothing until touched) with dynamically
grown `page_metas`. Never send small requests to `mmap`.

### 10. Per-thread free cache (`WTLS`): memory stranded, metadata never freed
**Where:** [`wtls_flush_thread`](factorio_alloc.c#L613), `wtls_get_or_init`

- **Frees after flush are stranded.** `free()` calls running after
  `wtls_flush_thread` (later TLS destructors, glibc thread teardown) allocate a
  fresh `WtlsCache`. It is only flushed if glibc runs another destructor
  iteration (at most 4); otherwise those pointers remain marked allocated
  forever.
- **No flush if the key isn't ready.** If `pthread_key_create` failed, or a
  thread's cache was created before `wtls_key_ready` became 1, it is never
  flushed on thread exit.
- **The 8.7 KiB `WtlsCache` itself is never freed.** Carved from `meta_pool`,
  so every thread ever spawned leaks one.
- **Hidden memory.** Up to 64 × 16 × 8256 B ≈ 8.4 MiB per worker thread can sit
  in the cache, marked allocated in slab bitmaps, blocking slab recycling and
  skewing `FA_STATS`.

**Fix:** Recycle `WtlsCache` structs via a small global free list, set a
"thread exiting" sentinel in `tls_wtls_ptr` after flush so subsequent frees go
directly to `arena_free_direct`, and include cached bytes in stats.

### 11. Freed pool memory is never returned to the OS
**Where:** [`pool_free_pages`](factorio_alloc.c#L493) (no `madvise`)

Pages freed from slabs or large spans return to the free-page bitmap but are
never `MADV_DONTNEED`/`MADV_FREE`d. RSS equals the lifetime high-water mark
forever, keeping load-time churn and map-gen spikes resident.

**Impact:** Intended for Factorio and unavoidable for 1 GiB HugeTLB pages, but
it also applies to the 2 MiB THP tail and any non-Factorio process.

**Fix:** For pages beyond the HugeTLB front, `MADV_FREE` contiguous free runs
≥ 2 MiB that stay unused past a delay or above an RSS threshold.

---

## Low

### 12. Exported `operator new` returns `NULL` instead of throwing
**Where:** [`_Znwm`/`_Znam`](factorio_alloc.c#L1540), [`_ZnwmSt11align_val_t`](factorio_alloc.c#L1554)

Throwing `operator new` must invoke `new_handler` and throw `std::bad_alloc`.
Returning `NULL` causes immediate UB in callers. Factorio statically links
`libstdc++` and never calls these exports, but dynamically linked C++ programs
do.

**Fix:** Call a weakly linked `_ZSt17__throw_bad_allocv` on `NULL` (falling
back to `abort()`), or drop the throwing exports entirely — `libstdc++`'s own
`operator new` calls our `malloc`, and `decode_wrapper_delta` already unwraps
it.

### 13. Epilogue reader reads out of bounds and `wrap_cache` can go stale
**Where:** [`decode_wrapper_delta`](factorio_alloc.c#L256), [`lookup_wrapper_delta`](factorio_alloc.c#L316)

- Reads `ins[-6]` and up to ~40 bytes past `pc` with no check that those bytes
  are mapped. A call right at a mapping start or end could fault (rare).
- `wrap_cache` entries are never invalidated; `dlclose` + remapping another
  library at the same address can use a stale delta (affects placement only,
  not correctness).

**Fix:** Skip the `ins[-6]` read when `pc` is within 6 bytes of a page
boundary, or restrict unwrapping to the main executable's `PT_LOAD` text range
(already parsed for `exe_load_bias`).

### 14. `detect_free_1gb_hugepages()` returns a magic `8` on error
**Where:** [`detect_free_1gb_hugepages`](factorio_alloc.c#L600), [`ensure_pool_1g_slices`](factorio_alloc.c#L399)

When `/sys/kernel/mm/hugepages/hugepages-1048576kB/free_hugepages` cannot be
opened (no 1 GiB support, container without `/sys`), it returns `8` instead of
`0`. The first lazy slice then attempts a doomed `MAP_HUGETLB` `mmap` followed
by a `MAP_FIXED` THP restore. Worse, if that restore `mmap` ever fails,
`ensure_pool_1g_slices` ignores the error and leaves a 1 GiB unmapped hole in
the pool (guaranteed segfault later).

**Fix:** Return `0` when `open()` fails. If the restore `mmap` fails, abort or
permanently mark that GiB's pages allocated.

### 15. `os_fallback_*` lookups scan all 16,384 entries on a miss
**Where:** `os_fallback_free`, `os_fallback_usable` ([lines 1068–1103](factorio_alloc.c#L1068-L1103))

Deletion clears `user_ptr` to `NULL` without tombstones, so probes cannot stop
at empty slots. Every miss scans the entire 16,384-entry table while holding
`os_lock`.

**Fix:** Use tombstones (`user_ptr = (void *)1`) and stop probing on a truly
empty slot.

### 16. Smaller, bounded metadata leaks
**Where:** [`meta_alloc`](factorio_alloc.c#L233), [`arena_heap_push`](factorio_alloc.c#L509), slab bitmap growth in `arena_alloc`

- `avail_heap` arrays are abandoned in `meta_pool` when doubled.
- Slab bitmaps are abandoned when a page needs a larger bitmap than before.
- The `mmap` fallback inside `meta_alloc` (once the 128 MiB pool fills) is
  never unmapped.

**Fix:** Add size-segregated free lists for metadata blocks (64 B, 128 B, …).

### 17. Multi-page free-run search scans one bit at a time
**Where:** [`pool_alloc_pages`](factorio_alloc.c#L448-L487)

For `npages > 1`, candidate runs are verified by calling `page_bm_is_free()`
once per page under `pool_lock`, always restarting from page 0.

**Fix:** Measure runs word-at-a-time using `ctz(~word)` and skip full `~0ULL`
words; clear/set ranges word-at-a-time as well.

### 18. Standards and `errno` nits
- [`posix_memalign`](factorio_alloc.c#L1505) returns `ENOMEM` for
  `align > 1 GiB` (should be `EINVAL`) and may clobber `errno` (forbidden by
  POSIX).
- [`memalign`](factorio_alloc.c#L1521) rejects non-power-of-two alignments
  (glibc rounds them up).
- `os_fallback_alloc` returns `NULL` without setting `errno = ENOMEM` when the
  table is full.
- `malloc(1..8)` returns 8-byte-aligned pointers (`FA_ALLOW_8B=1`); legal in
  C17, but glibc guarantees 16-byte alignment and some code assumes it.

### 19. No double-free or invalid-free detection
**Where:** `arena_free_direct`, [`dispatch_free`](factorio_alloc.c#L1362)

Double-freeing sets an already-set bitmap bit and increments `free_count`
again. `free_count` can exceed `num_slots`, breaking slab recycling or
recycling a live slab while still in use.

**Fix:** In `arena_free_direct`, test the bit before setting it (one extra AND)
and `abort()` if already set. Report frees of `KIND_FREE` / tail pages instead
of silently returning.

### 20. Dead code and stats races
- `thresh <= 1U` in [`lookup_or_promote_arena`](factorio_alloc.c#L1016) is
  unreachable because `thresh` is clamped to `>= 2`.
- [`on_exit_stats`](factorio_alloc.c#L891) reads arena and pool counters
  without locks while other threads may still be running.

### 21. Maintenance and testing
- **No test suite.** Add a `make test` target covering: `fork()` under load,
  slab/large-span churn metadata leak, alignment matrix, `pvalloc` overflow,
  and multi-threaded stress with cross-thread frees.
- **~20 `FA_*` env vars** that interact (`FA_A600` × `FA_ODD64` × `FA_COLOR` ×
  `FA_ALIGN64`…). Freeze the winning defaults and trim the knobs.
- **Version-specific size-class table** ("Fish (208 B)"). Document how to
  regenerate it from `FA_STATS` output rather than hand-tuning.
- **Outdated README benchmarks.** Several "Long Run" tables are marked as
  needing reruns.

---

## Optional micro-optimizations

None of these change object placement, so Factorio layouts stay identical:

1. **Pre-filter `wrap_cache` by return-site opcode bytes.** A site can only be
   a wrapper if the bytes at `pc` start with `48 85 c0`, `48 83 c4`, `58..5f`,
   or `41 58..5f`. Checking those 3 bytes first lets almost all non-wrapper
   sites skip both `hash64` and the 128 KiB `wrap_cache` table (reducing L2/L3
   pressure during DRAM-bound ticks).
2. **Gate `stat_wrap_misses` behind `if (cfg_stats)`.** Currently an atomic
   increment on a globally shared cache line even when stats are disabled.
3. **Word-at-a-time bitmap scanning/clearing** in `pool_alloc_pages` (item 17).
4. **Skip `calloc` `memset` on untouched pages.** In `large_span_alloc`, pages
   at or above `pool_high_water` are fresh zero-filled THP/HugeTLB pages.
5. **Pass the already-resolved `PageMeta *` / `head` from `dispatch_free`**
   into `arena_free_direct` instead of recomputing `off`, `pidx`, `head`, and
   `pm` a second time.
