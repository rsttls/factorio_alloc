# Troubleshooting

[Back to README](../README.md)

## Compatibility and diagnostics

Use this branch only with Factorio 2.1.28 on x86-64 Linux. For other versions, use [main](https://github.com/rsttls/factorio_alloc/tree/main). Check the executable version yourself. The allocator recognizes the process by name.

Start with `FA_STATS=1` in your [launch command](../README.md#quick-start). If a hook stays off, check that the executable has an ELF `.symtab` and that the CPU supports the required instructions. A stripped binary can still use the core allocator. `FA_SYM=0` disables allocation grouping by function while leaving hook discovery enabled.

At exit, look for the following fields on standard error.

- `all=1` confirms the `FA_ALL_OPT` preset was requested. Check each feature separately for overrides and installation failures.
- `rel=1` confirms the `FA_RELAXED` self-deterministic preset was requested.
- With `FA_ALL_OPT=1`, look for `cbsk=3(on=1)` and `chart=1(on=1)`. CB skipping needs an active `FA_CB_OPT` hook. Chart batching requires BMI2 and a supported Linux 2.1.28 build.
- On a supported Linux 2.1.28 build, `FA_ALL_OPT=1` should report `acb=2(on=1) acn=1(on=1)`. Use `FA_STATS=2` to check for collector activity in `[FA AC_BLEND]` and `[FA AC_NURBS]`.
- Adding `FA_RELAXED=1` changes the expected skip mode to `cbsk=1(on=1)` and enables `eols=7(on=1,p=64)`.
- `enlz=3(on=1)` reports lazy energy activation. The expanded preset also requests `craft_flow=1`, `craft_items=1`, `craft_step=1`, `rq=1`, `orbit=1`, `repack=2`, `tl_s=1` and `p21=3`. Check the corresponding `on` flags where present.
- `sym=1(20000 funcs)` for the requested function grouping mode and number of loaded function symbols.
- `htext=2(24M)` for the requested remapping mode and amount successfully remapped.
- `cb=2(b=64,16/10/4,on=1)` for the configured CB mode, effective batch and distances, and whether the detour was installed.
- `cbw=1(state=0x1d8)` when the optional state write hint is active, with the decoded byte offset.
- `[FA DISCOVER]` with the decoded CB layout or `cbm:off` when discovery was unsuccessful.
- `en`, `ensp`, `enw` and `enlz` for the shared energy hooks, sparse replay, parallel windows and lazy groups. Each `on` flag reports whether installation succeeded. Without AVX2, expect `on=0` for all four even with `FA_ALL_OPT=1`. On AVX2 CPUs you can see `en=0(on=1)` if sparse replay, parallel windows or lazy groups still need the shared hooks.
- `eol_opt=2(n=9,m=0x0)` when all entity loops were installed in mode 2, eight of them with `FA_EOL_PRED=0`. A smaller count can result from a mask or an unrecognized loop.
- `eolp=1(on=2)`, `ac_spawn=1(on=1)` and `ins_stacks=1(on=1)` for the predicted lab and thruster loops, the collector search and the inserter stack search.
- `eolw=4(on=1)` when `FA_EOL_WIN` is active.
- `radar`, `rscan` and `rq` for chart lookups, sector search and the radar queue. Without BMI2, expect `on=0` for all three even with `FA_ALL_OPT=1`.

With `FA_STATS=2`, check `dispatches` for actual parallel work and `replay_g` for sparse replay. Small networks may have neither. With `FA_EN_WINDOW=3`, `shadow` compares the parallel results to a serial rerun of the same calculation. With `FA_EN_SPARSE=2`, `mismatch` counts discrepancies in the changed-block log. If either reports differences, set `FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=0 FA_EN_LAZY=0` and check the same input with native Factorio.

A large save can exceed the available HugeTLB reservation and continue in the THP portion of the pool. Check `high-water` and `peak-live` when choosing the number of 1 GiB huge pages to reserve.

## Steam Linux Runtime

- **Container path visibility:** Place `libfactorio_alloc.so` in a path accessible inside the Steam Linux Runtime container (for example, under `$HOME`). Paths outside the container's mounted directories will fail to preload.
- **glibc compatibility:** If the runtime reports a missing `GLIBC_*` symbol version, build against a glibc version compatible with the runtime. `make portable` changes the CPU target only. See [building and testing](BUILDING.md).

## Saving failures

If Factorio reports that the saving process crashed or a headless server stops during autosave while using 1 GiB HugeTLB pages, disable `non-blocking-saving`. See [huge-page configuration](HUGE_PAGES.md) for instructions and details.

## Reporting issues

Include the Factorio version, CPU, Linux distribution and kernel version, build options, enabled flags, relevant logs and a reproducible example if possible. Test whether the issue also occurs without falloc.
