# factorio_alloc tests

Every test is a normal program that runs with the allocator in `LD_PRELOAD`.
The runner never lets a test claim 1 GiB huge pages unless the test is about
huge pages (`FA_POOL_GB=-1` is exported for everything else).

```bash
cd tests
make test -j8        # build everything and run all tests but the long randomized runs
make quick -j8       # the same with the quick suite
./run.sh full        # quick suite plus long randomized runs, UBSan and clang builds
./run.sh matrix      # quick tests across 26 combinations of FA_* flags
./run.sh smoke       # python, git, gcc, sqlite and sort, output must match glibc
./run.sh huge        # real 1 GiB huge page, uses at most one page at a time
./run.sh all         # everything above
./run.sh all_features # all without random_* and the other long randomized runs, as make test
make sanitize -j8    # address, undefined behavior and thread sanitizer, needs Clang
```

As many tests as the CPU has threads run side by side. `-j8` of `make` or `JOBS=8` of `run.sh` sets another number, `JOBS=1` runs them one after the other. Tests about huge pages, mapping limits or timing run alone, after all others.

Logs of every run are in `build/logs`. Building all targets needs GCC, G++, Clang, static libstdc++ and the GCC UBSan runtime. SQLite is optional for the smoke suite.
`pool_exhaustion` keeps over 40000 OS mappings alive, where `vm.max_map_count`
is still the old default of 65530 raise it with
`sudo sysctl -w vm.max_map_count=262144`.

`cases/` holds the test programs, `lib/` the shared headers and the test build
of the allocator.

## Builds

| Library | Purpose |
| :--- | :--- |
| `libfa_release.so` | release build, `-O3 -march=native -fno-plt` without test hooks |
| `libfa_test.so` | same flags, built from `lib/fa_testing.c` with the hooks below |
| `libfa_ubsan.so` | `fa_testing.c` with UndefinedBehaviorSanitizer |
| `libfa_clang.so` | `fa_testing.c` built with clang, which ignores `__attribute__((optimize))` |
| `libfa_asan.so`, `libfa_tsan.so` | `fa_testing.c` with the address or thread sanitizer. Its functions are renamed by `lib/san_rename.h`, because the sanitizers bring their own `malloc` |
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
| `callsite_promotion` | 10,000 call sites with two size classes each fill all 16,384 arenas. Early keys keep dedicated arenas, late keys use the nursery and aligned requests still use slabs. Refusals count once per denied key and stay at zero with promotion disabled. |
| `sym_grouping` | real allocation calls within one ELF function share arenas by size class when enabled, also between threads. Disabled and stripped executables are checked for PC-bucket fallback. Every symbol is found by its address, the executable does not stay open |
| `next_fit` | slot order in a dedicated arena with `FA_NEXT_FIT` on and off, wrap around inside the current slab, moving to the lowest slab with room, an emptied slab restarting at slot 0 |
| `size_classes` | slot sizes with `FA_TIGHT`, `FA_A600`, `FA_ODD64`, `FA_COLOR`, `FA_ALIGN64`, `FA_A48` and `FA_ALLOW_8B` |
| `stack_realign` | every entry point called through a thin wrapper like gnulib `xrealloc`, with a poisoned stack at all eight alignments. Catches entry points whose prologue realigns the stack, which breaks the caller lookup |
| `pool_exhaustion` | 64 MiB pool, allocations spill into the OS fallback, its table grows past 16384 entries and is rebuilt without a leak when many entries were freed, small blocks still use the pool when only single pages are free, a shrinking realloc must not fail without memory |
| `reserve` | only the used part of the pool is writable, so core dumps stay small and `fork()` works with strict overcommit, `malloc` recovers after the kernel refused memory for a while |
| `trim` | `malloc_trim` lowers the RSS, live blocks keep their contents, `calloc` stays zeroed, threads allocate meanwhile |
| `unmap_failure` | freed memory goes back to the kernel and `errno` is kept when `munmap` fails, which happens at `vm.max_map_count` |
| `hugepage` | real 1 GiB page and spill into THP, a forked child sees the whole page or ends at once, simulated mapping failures and quarantine |
| `huge_refused` | the kernel has no 1 GiB page left, the pool must not lose a part of its address range for a moment. When it does lose a slice, blocks that the kernel places there work like any other. A page that cannot be used because of a cgroup limit is replaced, a child that finds its page empty ends at once. A block that reaches into the next page leaves the data in the first one alone. `FA_POOL_GB=-1` never asks for a page |
| `huge_text` | `FA_HUGE_TEXT` at startup of an executable with 5 MiB of code, constants and RELRO data, segments keep their contents and permissions, also when the kernel refuses the remap |
| `check_prologue.sh` | no allocation entry point that finds its caller through the frame pointer may realign its stack. Static, so it catches the problem on any CPU |
| `check_fma.sh` | no library build may fuse a multiplication and an addition, the game rounds after both |
| `cxx_dyn`, `cxx_static` | C++ new and delete, aligned new, containers, `bad_alloc`. The static build links libstdc++ like Factorio, so the operator new unwrapper is exercised and must separate construction sites, also through nothrow `new` |
| `universal` | Factorio 2.0.77 and 2.1.28 CB and GOOCB code snippets, x86 instruction decoding, and actual function replacement |
| `features` | 2 MiB remapping preserves bytes, thunk rejection guards and vtable cache stress, slabs grow up to 2 MiB and go back when they are empty, 20000 slabs with room in one arena and all of them recycled, small alignments use slabs |
| `layout` | executable segment bounds, caller unwrapper patterns A/B/C and rejection guards, huge text remap edges, `FA_INHERIT` and `FA_INHERIT_STATS`, retained small and medium slab counts and exit report, game name recognition, other programs keep their environment, a smaller pool or none when the address space is limited |
| `eol_pred` | one sort schedule step per lab pass through warm-up, fallback and prediction, native visit order while updates unlink and relink nodes, list sizes around every buffer limit, more lists than slots, at least 95% of visits predicted with little churn |
| `eol_unwind` | a stack walk from an entity update passes the replaced loop and the function around it, for all three kinds of loops, registers and bounds of the written code |
| `sp_chunks` | the block-wise asteroid chunk loop against a plain model of the native loop: positions, flags, removal order, chunks handed to the native code with their registers, a full removal list, missing and inactive map chunks |
| `ac_spawn` | the collector search for new asteroid chunks against a plain model of the native one: collectors, arrival ticks and order, two platforms, after collectors moved or were removed |
| `hub_counts` | requester totals match the slot walk with and without trash, including retained zero keys, missing prototypes and 32-bit totals that wrap to zero |
| `ins_stacks` | the stack loop of an inserter with and without `isk_skip`: same stacks taken up in the same order, with empty stacks, runs, items with data and an item in hand |
| `decoder_patch` | x86 decoding truncation, VEX/EVEX/SIB/RIP-relative and instruction length edge cases, more than 200 instruction lengths compared with the assembler, prologue patching guards and CB/GOOCB decoder checks, an update function with any other call, jump or memory access is refused |
| `cb_startup` | actual executable symbol discovery and CB replacement during release-library initialization, modes 0–3, disabled symbol grouping and non-target fallback. The original update function works too and has to visit the same behaviors |
| `detours_cb` | `cb_decode_thunk_delta` variants, `cb_lookup_vt` forced hash-collision multi-thread stress and NULL guard, installed CB worker selection across modes 1..3, both wire layouts, disconnected wires, ring wraparound, mode 2 state hints on and off at batches 64 and 128, CPU and layout fallbacks, tail lengths |
| `en_lazy` | Beacon demand, power loss, multi-network exclusion, conservation and flushing. The beacon scan checks native clamp order in vector and scalar lanes. |
| `en_sparse` | AVX2 dense and sparse demand, interleaved groups and replay diagnostics. Partial power checks use fixed vanilla results for both vector and scalar lanes so a shared fused multiply-add bug cannot pass by agreement. |
| `radar_scan` | BMI2 differential checks of scan modes and the persistent radar queue against an independent ring walk. Includes changing pending bits, chart resets and identity, holes, ties, eviction, synthetic hook execution, partial install rejection and shadow mismatch fallback. |

`random_single` and `random_threads` keep every live block in a shadow model
ordered by address. Each new block is checked against its neighbours, so two
live blocks that overlap are reported the moment the second one is returned.
Every block is filled with a seeded pattern over its whole usable size and
verified before it is freed or reallocated. A failing run prints its seed, for example
`random_single 123 1000000`, and the same seed reproduces it.

## Linux build compatibility

The offline `decoder_patch` case checks mixed ELF notes, truncated records, unknown IDs and rejection of fingerprints from either of the other builds.

With local Factorio 2.1.28 build 88205 installations on an x86-64-v3 CPU, run the launcher checks below. Pass one or more installation directories in any order. The graphical standalone release reports `full`. The script runs only `--version` and checks preset and experimental hook activation, explicit overrides and discovery with `FA_SYM=0`. It checks hub counts and bitmap preparation independently, including the `FA_CB_SKIP=3` requirement for bitmap preparation. It does not download the game or run a save.

```bash
make all portable
./tests/linux_builds.sh /path/to/standalone /path/to/headless /path/to/steam/Factorio
FA_TEST_LIB=./libfactorio_alloc_portable.so ./tests/linux_builds.sh /path/to/standalone
```

`preset_flags.sh` starts the game with every flag of `FA_ALL_OPT=1` on its own and `FA_SYM=0`, and fails if one stays off. It also fails if a flag of the preset is not in its table, not documented with its value, or has no test. It takes the same arguments.

## Chart batching

The quick suite checks 24,000 requests and 20,000 queues against independent indexing and bit masks. It exercises negative coordinates, wrapped heads, missing cells, duplicate requests, priority misses, storage limits and equal timestamps. The full suite repeats the test under Clang and UBSan. The case skips CPUs without BMI2.

With a local Linux 2.1.28 installation and a built library, run the optional base-only scenario with the command below. An optional second argument selects a different library.

```bash
./tests/chart_batch.sh /path/to/factorio
```

The scenario includes a player, powered radars, force sharing, chart clearing and recharting. It compares chart events and visibility snapshots with unmodified Factorio in shadow, submission-only, drain-only, prefetch-only, combined and preset runs. In mode 5 it requires active lookahead, every request submitted by Factorio and zero direct queue changes. It checks that both hooks execute, including with `FA_SYM=0`, and compares the number of predicted pops with live runs. It verifies that `FA_ALL_OPT=1` activates chart batching and CB skip mode 3, adding `FA_RELAXED=1` selects mode 1, and both features stay off with explicit zero overrides or no preset.

## Hooks and patches

`hook_report` checks the counter behind the `[FA HOOKS]` lines of `FA_STATS=2`, including hooks which are refused, rolled back or not found. With a local Linux 2.1.28 installation, the optional check below starts the real game with `--version`:

```bash
./tests/hook_failures.sh /path/to/factorio [/path/to/another ...]
```

It fails if a hook of `FA_ALL_OPT=1` is missing. Then it refuses every site in turn and fails if the game crashes or a feature stays on with a missing hook. That takes about 30 seconds per installation, `FA_TEST_STEP=10` tries every tenth site. `FA_TEST_PRESET` selects other options.

A hook replaces the first bytes of a function. If the function jumps back into them, for example in a loop, it would land in the middle of the hook. `mark_hook` tests this with made-up functions. The check below takes all sites from the real game and compares them with the target of every direct branch in the program and of the jump tables in the hooked functions. It needs `objdump` and takes 15 seconds per installation. Use it after every new hook and every game update, `FLAGS="FA_EOL_SORT=10"` adds options.

```bash
make -C tests build/libfa_test.so
./tests/hook_targets.py /path/to/factorio [/path/to/another ...]
```

The compiler of the game may know which registers a function leaves alone and let its callers keep values in them, although the calling convention does not allow it. Our code in C would overwrite them. The next check follows the code after every direct call of a hooked function until each register is written. It needs 2 GB in `TMPDIR` and 30 seconds per installation. `-v` also lists the registers which are in use at the hooks inside of functions, which their stubs have to keep.

```bash
./tests/hook_registers.py /path/to/factorio [/path/to/another ...]
```

## Electric networks

`en_parallel` runs the whole electric update (`FA_EN_SPARSE`, `FA_EN_WINDOW`, `FA_EN_LAZY`) with random networks, brownouts and edits against a scalar reference. Four threads call each update, as in the game. With a local Linux 2.1.28 installation, the optional check below compares the energy of every beacon and machine with unmodified Factorio in every tick, through brownouts, blackouts and power switches:

```bash
./tests/electric.sh /path/to/factorio [libfactorio_alloc.so]
```

## Space platforms

With a local Linux 2.1.28 installation that includes Space Age, the optional check below changes the inventories of a hub in every way a script can (stacks, spoiling, ammunition, cargo bays that are built and destroyed) while asteroids die next to collectors which are built, rotated, replaced and removed. What the hub reports and where the chunks drift has to match unmodified Factorio in every tick, and the compare modes of `FA_HUB_COUNTS` and `FA_AC_SPAWN` must find no difference:

```bash
./tests/platform.sh /path/to/factorio [libfactorio_alloc.so]
```

## Script errors

A script which fails in an event raised by the update of an entity ends the scenario with its message. That error is a C++ exception and passes the loops which `FA_EOL_OPT` replaces. `eol_unwind` walks the stack through a replaced loop. With a local Linux 2.1.28 installation, the optional check below lets a script fail while a rocket, a radar and a lab are updated, and fails if the game crashes instead:

```bash
./tests/script_error.sh /path/to/factorio [libfactorio_alloc.so]
```

## Settings on quiet circuits

`FA_CB_SKIP` does not visit devices whose signals stay the same, so it has to notice every edit. `mark_hook` checks the hooks which report edits and the rule which selects the functions. With a local Linux 2.1.28 installation and a built library, the optional scenario compares the edits themselves with unmodified Factorio, tick by tick:

```bash
./tests/cb_settings.sh /path/to/factorio
```

It edits one device at a time on constant signals: combinator parameters, input wires, lamp colors, display panels, read options of machines, conditions, copied settings, a blueprint over an existing device, deconstruction, rotation and removed neighbors. Upgrades and replaced machines are included. It runs the preset, the preset without bitmap preparation, `FA_CB_SKIP=3` without the rest of the preset, `FA_CB_SKIP=1`, and the shadow mode. It fails if nothing was skipped, or if an edit which should be visible has no effect in Factorio. An optional second argument selects a different library.

## Pollution prefetch

The quick suite checks the history with negative coordinates, inaccessible previous addresses, tick wrap, shrinking lists, empty rotations, capacity limits and surface eviction. The full suite repeats the checks with Clang and UBSan.

To compare base-game pollution with unmodified Linux 2.1.28, run the following with a local installation. The optional second argument selects the library.

```bash
./tests/pollution_prefetch.sh /path/to/factorio
```

The scenario pollutes a grid, adds a second source, then clears and reseeds it. It compares per-chunk pollution through tick 224, requires actual lookahead activity and exercises both `FA_SYM=0` and the preset with chart batching requested. A final run disables pollution in the map settings and requires zero pollution, visits and hints.

## Inserter belt lookups

The quick suite checks `tl_seek` against absolute item positions for packed, gapped, squashed and wrapped lines, including equal positions and signed range boundaries. It also checks malformed inputs and a deliberately stale gap marker. The full suite repeats the test under Clang and UBSan.

For the optional offline regression, build with `make` and supply a local Linux 2.1.28 installation. An optional second argument selects a different built library.

```bash
./tests/tl_seek.sh /path/to/factorio
```

The scenario compares chest deliveries by tick, chest, item and count with unmodified Factorio. It requires activity at both regular and both burner search sites, the selected-item position lookup and all four search paths. It checks shadow mode with `FA_SYM=0`, live diagnostics and live operation alongside `FA_ALL_OPT=1`. The temporary scenario, mod and logs are removed on exit.

## Collector arm blending and splines

The quick suite checks `ac_blend` on 50,000 seeded inputs, including values adjacent to segment boundaries. It also checks invalid inputs and deliberately incorrect shadow predictions.

The `ac_nurbs` test compares position and tangent against an independent full basis recurrence on 600 seeded curves. It covers internal knots and their neighboring floats, tiny weights, coincident points, invalid inputs and a one-bit discrepancy in each output component.

For an offline gameplay comparison, build the library with `make` and pass a Linux 2.1.28 installation with Space Age. The optional second argument selects a different built library.

```bash
./tests/ac_blend.sh /path/to/factorio
```

The scenario supplies three kinds of asteroid chunks in waves to a single collector. It compares every inventory change by tick, item and count with unmodified Factorio. It requires both zero and partial extension coverage, and runs the shadow check alongside `FA_AC_RELAXED=3` to catch conflicts between the hooks. It checks spline shadow mode with `FA_SYM=0` and live splines alone. It verifies that `FA_ALL_OPT=1` activates `FA_AC_BLEND=2` and `FA_AC_NURBS=1` with and without `FA_RELAXED=1`, then disables each feature independently. The temporary mod, scenario and logs are removed on exit.

## Optional radar check

After building the allocator with `make` from the repository root, run the following command from that directory on a BMI2 CPU with a local Linux 2.1.28 installation.

```bash
./tests/radar_queue.sh /path/to/factorio
```

Pass the directory containing `bin/x64/factorio` and `data`. An optional second argument selects a different built library. The script runs an isolated offline scenario with three radars, overlapping coverage, an uncharted chunk and a chart reset. It compares every sector event by tick, radar ID and chunk against unmodified Factorio in both shadow and live modes. It checks that the queue was exercised and removes the temporary scenario and logs on exit. No game files are downloaded or distributed.

## GitHub Actions

`.github/workflows/tests.yml` runs every suite on each push and pull request,
one parallel job per suite. The huge job reserves one 1 GiB page first and skips
its tests when the runner cannot.
