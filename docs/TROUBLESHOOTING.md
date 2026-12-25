# Troubleshooting

[Back to README](../README.md)

## Compatibility and diagnostics

The core allocator is designed for Linux Factorio 1.1, 2.0 and 2.1, including stripped executables. `FA_HUGE_TEXT` depends on the ELF segment layout and kernel capabilities. `FA_CB_OPT` uses runtime symbol and layout discovery and does not rely on fixed Factorio function addresses.

Set `FA_STATS=1` to check the allocator's high-water memory usage, peak live pages, arena statistics and effective optional feature settings. The report includes:

- `sym=1(20000 funcs)` for the requested function grouping mode and number of loaded function symbols.
- `htext=2(24M)` for the requested remapping mode and amount successfully remapped.
- `cb=2(b=64,16/10/4,on=1)` for the configured CB mode, effective batch and distances, and whether the detour was installed.
- `cbw=1(state=0x1d8)` when the optional state write hint is active, with the decoded byte offset.
- `[FA DISCOVER]` with the decoded CB layout or `cbm:off` when discovery was unsuccessful.

A large save can exceed the available HugeTLB reservation and continue in the THP portion of the pool. Check `high-water` and `peak-live` when choosing the number of 1 GiB huge pages to reserve.

## Steam Linux Runtime

- **Container path visibility:** Place `libfactorio_alloc.so` in a path accessible inside the Steam Linux Runtime container (for example, under `$HOME`). Paths outside the container's mounted directories will fail to preload.
- **glibc compatibility:** If the runtime reports a missing `GLIBC_*` symbol version, build against a compatible glibc version or use `make portable` (see [building and testing](BUILDING.md)).

## Saving failures

If Factorio reports that the saving process crashed or a headless server stops during autosave while using 1 GiB HugeTLB pages, disable `non-blocking-saving`. See [huge-page configuration](HUGE_PAGES.md) for instructions and details.

## Reporting issues

Include the Factorio version, CPU, Linux distribution and kernel version, build options, enabled flags, relevant logs and a reproducible example if possible. Test whether the issue also occurs without falloc.