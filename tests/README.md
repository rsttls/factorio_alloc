# factorio_alloc tests

The `universal` branch supports multiple x86-64 Linux layouts. The default [game launch preset](../README.md#quick-start) is `FA_ALL_OPT=1`. Start the tests without inherited `LD_PRELOAD` or `FA_*` settings so the runner can select each configuration. Set `FA_TEST_FACTORIO` only for the optional executable checks below.
The runner never lets a test claim 1 GiB huge pages unless the test is about
huge pages (`FA_POOL_GB=-1` is exported for everything else).

```bash
cd tests
make test            # build everything and run the quick suite, about a minute
make opts            # control behavior, energy, entity and radar tests with GCC, UBSan and Clang
./run.sh full        # quick suite plus long randomized runs, UBSan and clang builds
./run.sh matrix      # seven allocator tests across 23 combinations of FA_* flags
./run.sh smoke       # python, git, gcc, sqlite and sort, output must match glibc
./run.sh huge        # real 1 GiB huge page, uses at most one page at a time
./run.sh all         # everything above
```

The full suite includes 20 single-thread seeds (100–119) with one million operations each and eight multithreaded seeds (200–207) with 40 rounds each. It also exercises 2,000 forks and 100,000 short-lived threads.

The runner writes logs to `tests/build/logs` relative to the repository root. Building all targets needs GCC, G++, Clang, static libstdc++ and the GCC UBSan runtime. SQLite is optional for the smoke suite.
`pool_exhaustion` keeps over 40000 OS mappings alive, where `vm.max_map_count`
is still the old default of 65530 raise it with
`sudo sysctl -w vm.max_map_count=262144`.

`cases/` holds the test programs, `lib/` the shared headers and the test build
of the allocator.

## Factorio correctness checks

The standard suites work without a game installation or downloads. To test all
eight [Linux headless releases](../README.md#compatibility) from the repository root, run

```bash
make test-factorio
```

This opt-in target needs GCC, Clang, the GCC UBSan runtime, Bash, curl, GNU
tar, xz, coreutils, AVX2, BMI2 and permission to bind a local UDP port.
It downloads one archive at a time from Factorio's official site, checks its
[pinned SHA-256 digest](headless.sha256) before extraction and runs both
the offline optimization checks and the appropriate in-game scenario below.
It reports a failure if any release fails to download, verify or pass.

Downloads and extracted games stay in private temporary directories under
`TMPDIR` (default `/tmp`), which must allow execution. Each release is removed
after testing, including on failure. Only the test outputs under `tests/build/`
remain. The scenarios use the native library and run correctness checks only.

### Portable CPU checks

When `qemu-x86_64` or `qemu-x86_64-static` is available, `make test-factorio`
also runs each release's `--version` with the baseline portable library.
GitHub Actions installs `qemu-user` and requires these checks. Locally, only
the CPU checks are skipped if QEMU is missing. Set `QEMU_X86_64` to select
a specific emulator.

QEMU's guest loader and system libraries must also work on the emulated CPUs.
The headless CI job uses Ubuntu 24.04 because Ubuntu 26.04 GitHub runners use
`amd64v3` packages. If glibc reports `CPU does not support x86-64-v3`, run the
CPU checks in an x86-64 baseline Linux userspace.

The test checks all three energy hooks and both radar hooks on every startup.
The Haswell cases also request sparse replay, parallel windows, radar lookups
and sector searches separately when the required CPU feature is missing.

| Emulated CPU | Energy hooks | Radar hooks |
|---|---|---|
| Haswell | On | On |
| Haswell without AVX2 | Off | On |
| Haswell without BMI2 | On | Off |
| Nehalem (no AVX or BMI2) | Off | Off |

To run just these checks on an installed release, use a QEMU build that
supports AVX2 and BMI2 emulation and run from the repository root.

```bash
make -B portable
./tests/check_cpu.sh /absolute/path/to/bin/x64/factorio
```

### Single installed release

To check the control behavior, entity and electric network decoders against a local
[verified Linux headless executable](../README.md#compatibility) with symbols, run the following from the repository root.

```bash
FA_TEST_FACTORIO=/absolute/path/to/bin/x64/factorio make -C tests opts
```

These tests load a private copy of the ELF segments without executing the game.
They check the expected offsets and reject truncated or modified layouts.
The runner skips the SIMD and radar cases when AVX2 or BMI2 is unavailable.

For an in-game check on a machine with both AVX2 and BMI2, use the same binary
and its accompanying game data. The optional second argument selects another
library build. Both runners use isolated settings, mods and output under
`tests/build/`. They compare samples with an unmodified run of the same version.
They do not load user saves or check the entire simulation checksum.

### Releases without `--test-scenario`

Use this runner on 1.1.110, 2.0.7, 2.0.32, 2.0.60, 2.0.77, 2.1.7 and 2.1.18.

```bash
make
tests/legacy.sh /absolute/path/to/bin/x64/factorio
```

The runner starts a private server on
IPv4 loopback with public and LAN visibility disabled. It sends `/quit` once
the scenario completes. A temporary test mod supplies two additional radar
radii to exercise both search exits and native fallback. The runner compares
220 samples from 640 consumers, research and radar progress, and eight sector
events. On the 2.x builds it also compares 72 wired arithmetic combinators
that feed their outputs back into their inputs. It checks the preset with a lower worker threshold, diagnostic modes,
standalone radar lookup and search modes, four-thread energy work and each entity mask bit.

### Factorio 2.1.28

```bash
make
tests/factorio.sh /absolute/path/to/bin/x64/factorio
```

The script runs a 2,200-tick `--test-scenario` with isolated configuration,
mods and output under `tests/build/`. It compares native Factorio with
the default preset, a verification configuration and a Lab-only override.
All three preloaded runs use `FA_POOL_GB=-1` and `FA_STATS=2`. The preset and verification runs lower the effective `FA_EN_WINDOW_MIN` from 4,096 to 256 so the small test network dispatches real workers. The test compares 220 samples of consumer energy, research progress and radar progress, plus sector scan ticks and coordinates.

## Builds

| Library | Purpose |
| :--- | :--- |
| `libfa_release.so` | release build, `-O3 -march=native -fno-plt` without test hooks |
| `libfa_test.so` | same flags, built from `lib/fa_testing.c` with the hooks below |
| `libfa_ubsan.so` | `fa_testing.c` with UndefinedBehaviorSanitizer |
| `libfa_clang.so` | `fa_testing.c` built with clang, which ignores `__attribute__((optimize))` |
| `libfa_v3.so`, `libfa_v4.so` | release build for AVX2 and AVX-512, only disassembled, so they build on any CPU |

`fa_testing.c` includes `factorio_alloc.c` directly (plus modular hook files `lib/fa_test_*.c`), so it can read all of its
static state, and adds `fa_test_check_heap()`, a full consistency check of the
allocator state (page bitmap against page kinds, slab bitmaps against
`free_count`, arena heaps, live page counters, OS fallback table, free lists),
plus a few introspection functions declared in `lib/fa_test_api.h`. Tests call
it at quiet points. Against the release build these checks are skipped and only
the behavioural checks run.

It defines `FA_TESTING`, which enables two test only variables in the allocator:

| Variable | Effect |
| :--- | :--- |
| `FA_TEST_POOL_MB` | caps the pool size, used to test pool exhaustion |
| `FA_TEST_FAIL_HUGE` | `1` simulates a failed 1 GiB mapping, `2` also a failed THP restore |

## Tests

| Test | What it covers |
| :--- | :--- |
| `api` | every exported function, all sizes up to 4 KiB, every size class boundary, calloc zeroing of reused memory, a realloc matrix, memory released by a shrinking realloc, an alignment matrix up to 1 GiB, errno, overflow, a million small objects |
| `random_single` | randomized single thread run against a shadow model, see below. No block may be left in the end |
| `random_threads` | randomized run on many threads, blocks move between threads, threads are recreated every round, also with a 64 MiB pool that runs out |
| `invalid_free` | double free, interior pointers, realloc after free and similar misuse must abort, also on a worker thread, known gaps are listed and may only be ignored, not hang or crash |
| `fork` | `fork()` while six threads allocate, like a non-blocking save, children must not hang and their heap must be consistent, the signal mask stays the same |
| `fork_handlers` | `fork()` next to a library whose own fork handlers allocate or take a lock held by allocating threads, `fork()` while `getline` and `fflush` run, `fork()` in a signal handler that interrupts `malloc`, a signal handler that allocates during `fork()`, a signal that stops all threads during `fork()`, a child that lost the memory of its streams must end, a first `malloc` that comes from `setenv` |
| `overlay` | a program that replaces `dlsym` and `open` like overlays do, `pthread_atfork` and nothrow `new` must still reach the functions behind the allocator, memory allocated while the allocator starts must work |
| `thread_churn` | 20000 short lived threads, metadata and RSS must not grow, also when 64 threads run together, frees from TLS destructors, detached threads, a worker gets its last freed block back |
| `callsite_promotion` | 10000 distinct call sites, more than `MAX_ARENAS`, hot sites must get their own arenas, aligned requests must still pack into slabs afterwards |
| `sym_grouping` | real allocation calls within one ELF function share arenas by size class when enabled, also between threads. Disabled and stripped executables are checked for PC-bucket fallback. Every symbol is found by its address, the executable does not stay open |
| `next_fit` | slot order in a dedicated arena with `FA_NEXT_FIT` on and off, wrap around inside the current slab, moving to the lowest slab with room, an emptied slab restarting at slot 0 |
| `size_classes` | slot sizes with `FA_TIGHT`, `FA_A600`, `FA_ODD64`, `FA_COLOR`, `FA_ALIGN64`, `FA_A48` and `FA_ALLOW_8B` |
| `stack_realign` | every entry point called through a thin wrapper like gnulib `xrealloc`, with a poisoned stack at all eight alignments. Catches entry points whose prologue realigns the stack, which breaks the caller lookup |
| `pool_exhaustion` | 64 MiB pool, allocations spill into the OS fallback, its table grows past 16384 entries and is rebuilt without a leak when many entries were freed, small blocks still use the pool when only single pages are free, a shrinking realloc must not fail without memory |
| `reserve` | only the used part of the pool is writable, so core dumps stay small and `fork()` works with strict overcommit, `malloc` recovers after the kernel refused memory for a while |
| `trim` | `malloc_trim` lowers the RSS, live blocks keep their contents, `calloc` stays zeroed, threads allocate meanwhile |
| `unmap_failure` | freed memory goes back to the kernel and `errno` is kept when `munmap` fails, which happens at `vm.max_map_count` |
| `map_failure` | the kernel refuses every new mapping, slabs that get a free slot meanwhile stay usable, a failed `malloc` loses no memory of the pool, a fallback table that cannot grow is filled up |
| `hugepage` | real 1 GiB page and spill into THP, a forked child sees the whole page or ends at once, simulated mapping failures and quarantine |
| `huge_refused` | the kernel has no 1 GiB page left, the pool must not lose a part of its address range for a moment. When it does lose a slice, blocks that the kernel places there work like any other. A page that cannot be used because of a cgroup limit is replaced, a child that finds its page empty ends at once. A block that reaches into the next page leaves the data in the first one alone. `FA_POOL_GB=-1` never asks for a page |
| `huge_text` | `FA_HUGE_TEXT` at startup of an executable with 5 MiB of code, constants and RELRO data, segments keep their contents and permissions, also when the kernel refuses the remap |
| `check_prologue.sh` | no allocation entry point that finds its caller through the frame pointer may realign its stack. Static, so it catches the problem on any CPU |
| `cxx_dyn`, `cxx_static` | C++ new and delete, aligned new, containers, `bad_alloc`. The static build links libstdc++ like Factorio, so the operator new unwrapper is exercised and must separate construction sites, also through nothrow `new` |
| `universal` | Factorio 2.0.77 and 2.1.28 GOOCB code snippets, function prologues of 1.1 and 2.x, x86 instruction decoding, and actual function replacement |
| `features` | 2 MiB remapping preserves bytes, thunk rejection guards and vtable cache stress, slabs grow up to 2 MiB and go back when they are empty, 35000 slabs with room in one arena and all of them recycled, no metadata stays behind when slabs move to other pages, small alignments use slabs |
| `layout` | executable segment bounds, caller unwrapper patterns A/B/C and rejection guards, huge text remap edges, `FA_INHERIT` and `FA_INHERIT_STATS`, the game is recognised by its name, other programs keep their environment, a smaller pool or none when the address space is limited |
| `decoder_patch` | x86 decoding truncation, VEX/EVEX/SIB/RIP-relative and instruction length edge cases, more than 200 instruction lengths compared with the assembler, prologue patching guards and CB/GOOCB decoder checks. Working update functions are accepted in three layouts and refused when they make another call, pass other arguments, skip a behavior or touch other memory |
| `cb_startup` | actual executable symbol discovery and CB replacement during release-library initialization, modes 0–3, disabled symbol grouping and non-target fallback. The original update function works too and has to visit the same behaviors |
| `detours_cb` | `cb_decode_thunk_delta` variants, `cb_lookup_vt` forced hash-collision multi-thread stress and NULL guard, installed CB worker selection across modes 1..3, both wire layouts, disconnected wires, ring wraparound, mode 2 state hints on and off at batches 64 and 128, CPU and layout fallbacks, tail lengths |
| `cb_layout` | worker slot assignment, final batch completion, optional ELF checks of both manager signatures and refusal of altered workers |
| `eol_opt` | entity loop signatures, changed instructions, truncation, Lab deactivation and energy updates, optional checks of older prefetch hints and all eight 2.1.28 loops |
| `en_mapping` | randomized contiguous source arrays, partial power, full buffers, scalar tails, sparse distribution and ordered two- to four-thread demand |
| `en_sparse` | dense and sparse energy results, partial-power rounding, vector tails, changed parameters and replay verification |
| `en_window` | network traversal, subnetwork boundaries, worker dispatch and replay in modes 1, 3, 4 and 5, fork and thread cleanup |
| `radar_opt`, `radar_scan` | chart lookup stub, Morton keys, ordered and column scans, map boundaries and native fallback |

`random_single` and `random_threads` keep every live block in a shadow model
ordered by address. Each new block is checked against its neighbours, so two
live blocks that overlap are reported the moment the second one is returned.
Every block is filled with a seeded pattern over its whole usable size and
verified before it is freed or reallocated. A failing run prints its seed, for example
`random_single 123 1000000`, and the same seed reproduces it.

## GitHub Actions

[`tests.yml`](../.github/workflows/tests.yml) runs quick, smoke, full, matrix, huge and headless as separate jobs on each push and pull request. Quick and full include the offline optimization tests. The huge job skips its tests if the runner cannot reserve a 1 GiB page.

The headless job explicitly runs `make test-factorio`. It downloads the games directly from Factorio into the runner's temporary directory. This job has no cache or artifact upload steps, even on failure. The other jobs run on separate machines and never receive the game files.
