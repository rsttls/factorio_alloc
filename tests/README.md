# factorio_alloc tests

Every test is a normal program that runs with the allocator in `LD_PRELOAD`.
The runner never lets a test claim 1 GiB huge pages unless the test is about
huge pages (`FA_POOL_GB=-1` is exported for everything else).

```bash
cd tests
make test            # build everything and run the quick suite, about a minute
./run.sh full        # quick suite plus long randomized runs, UBSan and clang builds
./run.sh matrix      # quick tests across 26 combinations of FA_* flags
./run.sh smoke       # python, git, gcc, sqlite and sort, output must match glibc
./run.sh huge        # real 1 GiB huge page, uses at most one page at a time
./run.sh all         # everything above
```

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
| `api` | every exported function, all sizes up to 4 KiB, every size class boundary, calloc zeroing of reused memory, a realloc matrix, an alignment matrix up to 1 GiB, errno, overflow, a million small objects |
| `random_single` | randomized single thread run against a shadow model, see below |
| `random_threads` | randomized run on many threads, blocks move between threads, threads are recreated every round |
| `invalid_free` | double free, interior pointers, realloc after free and similar misuse must abort, known gaps are listed but do not fail |
| `fork` | `fork()` while six threads allocate, like a non-blocking save, children must not hang and their heap must be consistent |
| `thread_churn` | 20000 short lived threads, metadata and RSS must not grow, frees from TLS destructors, detached threads |
| `callsite_promotion` | 10000 distinct call sites, more than `MAX_ARENAS`, hot sites must get their own arenas |
| `next_fit` | slot order in a dedicated arena with `FA_NEXT_FIT` on and off, wrap around inside the current slab, moving to the lowest slab with room, an emptied slab restarting at slot 0 |
| `stack_realign` | every entry point called through a thin wrapper like gnulib `xrealloc`, with a poisoned stack at all eight alignments. Catches entry points whose prologue realigns the stack, which breaks the caller lookup |
| `pool_exhaustion` | 64 MiB pool, allocations spill into the OS fallback, its table grows past 16384 entries |
| `hugepage` | real 1 GiB page and spill into THP, simulated mapping failures and quarantine |
| `check_prologue.sh` | no allocation entry point that finds its caller through the frame pointer may realign its stack. Static, so it catches the problem on any CPU |
| `cxx_dyn`, `cxx_static` | C++ new and delete, aligned new, containers, `bad_alloc`. The static build links libstdc++ like Factorio, so the operator new unwrapper is exercised and must separate construction sites |
| `universal` | Factorio symbol/code decoders (EOL, CBM, GOOCB, TLM, ENM, FFM), list/ptr-array calibrator, thunk decode, trampoline install, TL live iterator mutation, empty groups, calibration after a short list and exact visit and resync totals with statistics on and off |
| `features` | huge text 2 MiB remap, PGSP E2E profile check, ENM/FFM record and scout walks, TL detour, dual-scout CPU picker and ring buffer |
| `sym_tier_layout` | `fa_sym.c` 18 categories, tier 0..3 classification, name formatter, BuildID note parser, `fa_unwrap.c` Patterns A/B/C and rejection guards, `func_arena_table`, `FA_TIER`/`FA_PGSP_COLD_TIER` page split, `remap_range_2m`, `FA_INHERIT`/`FA_INHERIT_STATS`/`FA_STATS=2` |
| `decoder_patch` | `x86_decode_insn` truncation/>15B/VEX/EVEX/SIB/RIP-rel edge cases, prologue and internal-target patching guards, all Factorio binary decoders (positive and negative), `fa_safe_mem`, `fa_resolve_live_slot_info`, `fa_rb_tree_next`, and calibrator error cases |
| `detours_cb_tl` | `cb_decode_thunk_delta` variants, `cb_lookup_vt` forced hash-collision multi-thread stress and NULL guard, installed CB worker selection across modes 1..3, both wire layouts, disconnected wires, ring wraparound, mode 2 state hints on and off at batches 64 and 128, CPU and layout fallbacks, tail lengths, TL modes 1–4, tapered concurrent claims, aligned and unaligned node coverage, out-of-pool traversal, iterator changes at each rolling distance including D2 = D1, ranked child offsets, retry limits, corrupt child pointers and exit counters |
| `pgsp` | PGSP file loader validation (magic, version, truncation, BuildID), `pgsp_setup_replay_sized` malformed entry rejections, multi-arena record/replay with WTLS bypass, cold tier and slab recycling, 3-hop BFS with hub cap and inner-offset bounds, ENM/FFM record, `sord` retirement, `pgsp_claim_tick` concurrency |
| `scout` | `scout_walk_eol` across modes 1..3 with auto-calibration, sentinel jumps and cycle detection, `scout_pace_time` and `scout_mgr_update_ema`, surface table eviction, `FA_SCOUT_THREADS=1/2` wake/dispatch/shutdown lifecycles, epoch exit, and live `fork()` while scout threads are active |
| `thread_pin` | `FA_PIN_THREADS=1/2`, `FA_MAIN_CPU`, and `FA_SCOUT_CPU` selection, `Scenario::updateStep` auto-trampoline E2E pinning and tick thread migration under test and release builds, `pthread_create` worker placement, `FA_SCOUT` dual-thread integration, and live `fork()` safety |

`random_single` and `random_threads` keep every live block in a shadow model
ordered by address. Each new block is checked against its neighbours, so two
live blocks that overlap are reported the moment the second one is returned.
Every block is filled with a seeded pattern over its whole usable size and
verified before it is freed or reallocated. A failing run prints its seed, for example
`random_single 123 1000000`, and the same seed reproduces it.

## GitHub Actions

`.github/workflows/tests.yml` runs every suite on each push and pull request,
one parallel job per suite. The huge job reserves one 1 GiB page first and skips
its tests when the runner cannot.

### PGSP pipeline

The quick suite runs `python3 -B tests/pgsp_pipeline.py` from the repository root via the test runner. A synthetic `Map::loadData` exercises the real discovery and trampoline path. The test exhausts a menu window, loads a second map and compares the profile and trace byte for byte across `FA_CB_OPT=0/1/2/3`. It also exits before a load to check that an existing profile survives. It checks the solver, compiles a hint plan and replays it in fresh processes. It checks slot-to-line translation across slabs, cancellation, recycling, bounds, profile mismatches and invalid plans with recomputed checksums. Set `FA_TEST_LIB_PATH` to an absolute path to select a different test library when running it independently.

Run `python3 -B -m unittest discover -s tools` for offline profile validation, projection, solver and plan tests.
