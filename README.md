> [!WARNING]
> **A failed experiment. Do not use this branch.** The features ported from 2.1.28 did not deliver the expected performance gains on Factorio 2.0 and 1.1. Development will continue on version-specific branches.

# factorio_alloc (falloc)

> **One x86-64 Linux library for [eight tested Factorio releases](#compatibility).** The `universal` branch detects supported code layouts at startup.
>
> **Factorio uses the full optimization preset by default.** The core allocator is the same as on `main`. This branch adds electric network, entity update and radar optimizations and extends control behavior support to older 2.0 builds. Set `FA_ALL_OPT=0` for the core allocator alone.

A custom memory allocator and performance optimization library for Factorio, designed to improve UPS (updates per second) without modifying the game itself on disk or requiring any changes to your saves or mods.

The project focuses on improving CPU cache locality, reducing memory translation overhead, and optimizing memory access patterns during simulation. It is particularly aimed at large factories, megabases, and complex modpacks such as Space Exploration and Space Age.

This project was developed with extensive AI assistance, including Gemini, Claude and ChatGPT.

This repository contains the Linux implementation. The [Windows port](https://github.com/rsttls/factorio_alloc_windows) is maintained separately.

## Features

- Custom memory allocator optimized for Factorio's allocation patterns.
- Allocation grouping based on call sites and executable symbols.
- Huge-page support to reduce TLB pressure.
- Optional huge-page remapping of executable code and read-only data.
- Optional batched prefetching for control network behaviors.
- Optional electric network, entity update and radar optimizations.
- Configurable optimization parameters.
- No external allocator dependencies.

**Performance gains depend on your CPU, save, game version, and configuration.**

## Performance

On Factorio **2.1.28**, across four saves, the full set of optimizations improved UPS over an optimized `main` configuration by **7.73% on Intel** and **9.98% on AMD** (geometric means).

These historical results apply to the tested 2.1.28 snapshot only. They come from [Experiment 23](https://github.com/rsttls/factorio_alloc/blob/4512ed20252239ec5fc6e8b5156cb14baecc18a7/EXPERIMENTS.md?plain=1#L612) on experimental snapshot `b29e9e677787`. Each configuration ran twice for 2,000 ticks per save. Simulation checksums matched across all 40 runs for their respective saves.

Both configurations used `FA_HUGE_TEXT=2` and `FA_CB_OPT=1` on Intel or `FA_CB_OPT=2` on AMD. The full configuration added the electric network, entity update and radar settings now selected by `FA_ALL_OPT=1`.

### Intel Core i7-12700KF

| Save | Stock (glibc) UPS | `main` UPS | Full UPS | Full vs `main` | Full vs stock |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `clux-5M-prom-106` | 75.19 | 96.82 | 99.39 | +2.65% | +32.19% |
| `dmb_abucnasty_2026_08_28` | 111.99 | 136.42 | 146.30 | +7.24% | +30.64% |
| `mrx8024-8M-ammo` | 126.26 | 160.41 | 184.63 | +15.09% | +46.23% |
| `mrx8024-8M-prom` | 47.23 | 61.80 | 65.69 | +6.29% | +39.06% |
| **Geometric mean gain** | — | — | — | **+7.73%** | **+36.89%** |

### AMD Ryzen 5 5500

| Save | `main` UPS | Full UPS | Full vs `main` |
| :--- | ---: | ---: | ---: |
| `clux-5M-prom-106` | 62.27 | 64.16 | +3.04% |
| `dmb_abucnasty_2026_08_28` | 90.14 | 98.43 | +9.20% |
| `mrx8024-8M-ammo` | 102.55 | 125.04 | +21.93% |
| `mrx8024-8M-prom` | 40.42 | 43.11 | +6.64% |
| **Geometric mean gain** | — | — | **+9.98%** |

Experiment 23 included stock Factorio only on Intel. The [earlier allocator benchmarks](docs/BENCHMARKS.md) compare falloc with glibc and mimalloc on both CPUs.

## Compatibility

Build once with GCC, GNU Make and glibc. Use the same library for each game on a compatible CPU. The table shows which optimizations activated with `FA_ALL_OPT=1` on the tested Linux headless executables.

| Factorio | Electric demand, sparse updates and workers | Entity lists | Radar lookup and search | Control behavior |
|---|---|---:|---|---|
| 1.1.110 | Yes | 6 | Yes | Native |
| 2.0.7, 2.0.32, 2.0.60, 2.0.77 | Yes | 8 | Yes | Optimized |
| 2.1.7, 2.1.18 | Yes | 8 | Yes | Optimized |
| 2.1.28 | Yes | 8 | Yes | Optimized |

On **1.1.110**, the warning `FA_CB_OPT has no effect` is expected. This build lacks the `ControlBehaviorManager::update` worker that the preset tries to optimize. Control behavior stays native, as it does on `main`. Set `FA_CB_OPT=0` to silence the warning while keeping the other optimizations enabled. The two asteroid lists are also absent in 1.1.

Energy requires AVX2 and radar requires BMI2. The table lists individual releases tested with Linux headless binaries. Other builds, including intermediate patches, may use different layouts. Unrecognized hooks stay off independently. Use [`FA_STATS=1`](docs/TROUBLESHOOTING.md#compatibility-and-diagnostics) to check which ones installed.

Run [`make test-factorio`](tests/README.md#factorio-correctness-checks) to download and check all eight headless releases. This is opt-in. The regular `make test` suite runs offline.

## Stability

falloc is split into a core memory allocator and optional optimizations, which have different risk profiles:

- **Core allocator** (`FA_ALL_OPT=0`) uses `LD_PRELOAD` without modifying game code. In addition to its own test suite (`make test`), it has been stress-tested on large non-Factorio workloads (including compiling the Linux kernel and Z3 proof suites) and verified for bit-identical Factorio simulation checksums across versions 1.1, 2.0, and 2.1.
- **Game optimizations** are enabled by default for recognized Factorio processes. `FA_HUGE_TEXT` remaps executable and read-only segments at startup. The other options modify code in memory and require matching symbols and machine code. The energy, entity and radar paths have scenario tests on all eight builds above. See the [test instructions](tests/README.md#factorio-correctness-checks) for coverage and limitations.
- **Known caveat:** When using 1 GiB HugeTLB pages, disable Factorio's non-blocking saving (`non-blocking-saving=false`). See [huge-page configuration](docs/HUGE_PAGES.md) for details.

This is still experimental software. Test on a copy of your save and compare simulation checksums and UPS before adopting it for long-term play.

## Quick start

falloc is loaded using `LD_PRELOAD`. It does not require modifying the Factorio executable, installing a mod or running Factorio as root.

### Building

Build the library from a checkout of the `universal` branch.

```bash
git switch universal
make
```

This produces `libfactorio_alloc.so`, optimized for the CPU of the build machine using `-march=native`.

For a baseline x86-64 build, run `make portable` and use `libfactorio_alloc_portable.so` in the launch commands below. The library checks CPU features at startup. Without AVX2, all three energy optimizations stay off. Without BMI2, both radar optimizations stay off.

To obtain the absolute path to the compiled library:

```bash
realpath libfactorio_alloc.so
```

### Steam

Open Factorio's properties in your Steam library and enter the following under **Launch Options**:

```bash
LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so %command%
```

Replace `/absolute/path/to/` with the actual location of the library. If Steam Linux Runtime rejects the native build or host glibc version, see [building and testing](docs/BUILDING.md) for `make portable` and [troubleshooting](docs/TROUBLESHOOTING.md#steam-linux-runtime).

Individual flags override the `FA_ALL_OPT=1` defaults. See [configuration](docs/CONFIGURATION.md) for the full list of variables.

### Standalone and headless Factorio

From your Factorio installation directory:

```bash
LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so ./bin/x64/factorio
```

For headless servers, append your usual server arguments. Add `FA_STATS=1` before the command to see which optimizations activated.

### Removing falloc

Simply remove `LD_PRELOAD` and any `FA_*` environment variables from your launch command or Steam launch options. No changes to your saves or mods are necessary.

## Huge pages

falloc works without manually reserving huge pages. However, reserving 1 GiB huge pages can further improve performance on supported systems.

For example, to reserve eight 1 GiB pages until reboot:

```bash
echo 8 | sudo tee /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages
```

Choose a reservation that leaves enough RAM for the operating system and other applications. You can run once with `FA_STATS=1` to check `high-water` and `peak-live` memory usage when sizing your reservation.

> **Important:** Disable Factorio's non-blocking saving when using 1 GiB HugeTLB pages. Otherwise the saving process can crash. See [huge-page configuration](docs/HUGE_PAGES.md) for instructions and details.

## Optional optimizations

- `FA_HUGE_TEXT`: remaps eligible executable segments using transparent huge pages (`1` for executable segments, `2` also for read-only segments).
- `FA_CB_OPT`: batches control behavior updates (`1` temporal prefetching, `2` non-temporal body prefetching, `3` batching only). Primarily benefits circuit- and combinator-heavy Factorio 2.x factories.
- `FA_EN_OPT`, `FA_EN_SPARSE` and `FA_EN_WINDOW` use AVX2 for energy demand, skip unchanged energy buffers under full power and distribute eligible demand calculations across workers.
- `FA_EOL_OPT` prefetches entities on the main thread while walking selected update lists.
- `FA_RADAR_OPT` and `FA_RADAR_SCAN` use BMI2 for chart lookups and sector selection.

Set `FA_ALL_OPT=0` (alias `FA_OPT_ALL=0`) to turn off the preset. Individual flags override the preset in either direction. See the [configuration reference](docs/CONFIGURATION.md) for exact values and hardware requirements.

## Documentation

- [Huge-page configuration](docs/HUGE_PAGES.md) — configuring 1 GiB huge pages, memory requirements and important saving precautions.
- [Configuration reference](docs/CONFIGURATION.md) — complete environment variable reference and tuning options.
- [Technical internals](docs/INTERNALS.md) — allocator architecture, executable remapping and control behavior optimization.
- [Benchmarks](docs/BENCHMARKS.md) — earlier allocator comparisons and methodology.
- [Building and testing](docs/BUILDING.md) — advanced build options, portable builds and test suites.
- [Troubleshooting](docs/TROUBLESHOOTING.md) — common issues, compatibility and diagnostics.

## License

[MIT](LICENSE)
