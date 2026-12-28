# Troubleshooting

[Back to README](../README.md)

## Compatibility and diagnostics

Use this branch only with Factorio 2.1.28 on x86-64 Linux. For other versions, use [main](https://github.com/rsttls/factorio_alloc/tree/main). Check the executable version yourself. The allocator recognizes the process by name.

Start with `FA_STATS=1` in your [launch command](../README.md#quick-start). If a hook stays off, check that the executable has an ELF `.symtab` and that the CPU supports the required instructions. A stripped binary can still use the core allocator. `FA_SYM=0` disables allocation grouping by function while leaving hook discovery enabled.

At exit, look for the following fields on standard error.

- `all=1` confirms the preset was requested. Check each feature separately for overrides and installation failures.
- `sym=1(20000 funcs)` for the requested function grouping mode and number of loaded function symbols.
- `htext=2(24M)` for the requested remapping mode and amount successfully remapped.
- `cb=2(b=64,16/10/4,on=1)` for the configured CB mode, effective batch and distances, and whether the detour was installed.
- `cbw=1(state=0x1d8)` when the optional state write hint is active, with the decoded byte offset.
- `[FA DISCOVER]` with the decoded CB layout or `cbm:off` when discovery was unsuccessful.
- `en`, `ensp` and `enw` for the shared energy hooks, sparse replay and parallel windows. Each `on` flag reports whether installation succeeded. Without AVX2, expect `on=0` for all three even with the default preset. On AVX2 CPUs you can see `en=0(on=1)` if sparse replay or parallel windows still need the shared hooks.
- `eol=2(n=8)` when all eight entity loops were installed in mode 2. A smaller count can result from a mask or an unrecognized loop.
- `radar` and `rscan` for chart lookups and sector search. Without BMI2, expect `on=0` for both even with the default preset.

With `FA_STATS=2`, check `dispatches` for actual parallel work and `replay_g` for sparse replay. Small networks may have neither. With `FA_EN_WINDOW=3`, `shadow` compares the parallel results to a serial rerun of the same calculation. With `FA_EN_SPARSE=2`, `mismatch` counts discrepancies in the changed-block log. If either reports differences, set `FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=0` and check the same input with native Factorio.

A large save can exceed the available HugeTLB reservation and continue in the THP portion of the pool. Check `high-water` and `peak-live` when choosing the number of 1 GiB huge pages to reserve.

## Steam Linux Runtime

- **Container path visibility:** Place `libfactorio_alloc.so` in a path accessible inside the Steam Linux Runtime container (for example, under `$HOME`). Paths outside the container's mounted directories will fail to preload.
- **glibc compatibility:** If the runtime reports a missing `GLIBC_*` symbol version, build against a glibc version compatible with the runtime. `make portable` changes the CPU target only. See [building and testing](BUILDING.md).

## Saving failures

If Factorio reports that the saving process crashed or a headless server stops during autosave while using 1 GiB HugeTLB pages, disable `non-blocking-saving`. See [huge-page configuration](HUGE_PAGES.md) for instructions and details.

## Reporting issues

Include the Factorio version, CPU, Linux distribution and kernel version, build options, enabled flags, relevant logs and a reproducible example if possible. Test whether the issue also occurs without falloc.
