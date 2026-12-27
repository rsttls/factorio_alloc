# factorio_alloc (falloc)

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

In the initial Linux benchmarks (Factorio 2.1.28 headless, one unmodded save, Intel Core i7-12700KF and AMD Ryzen 5 5500), falloc delivered the following UPS improvements:

| Configuration | vs glibc | vs best tested mimalloc |
| :--- | ---: | ---: |
| Core falloc (THP) | +20.60% | +4.96% |
| Core falloc (1 GiB huge pages) | +21.22% | +5.50% |
| falloc (huge pages + optional optimizations) | **+25.78%** | **+9.48%** |

These are geometric means across the two CPUs. The optional settings in this table cover only `FA_HUGE_TEXT` and `FA_CB_OPT`. The mimalloc baseline is mimalloc 3.7 with huge pages and purging disabled, the fastest tested mimalloc configuration on both machines. All 160 benchmark runs produced matching simulation checksums.

See [benchmarks](docs/BENCHMARKS.md) for detailed per-CPU results, the save download and methodology. Extended benchmarks on internal saves can be found in the experimental branches.

## Compatibility

The core allocator is designed for x86-64 Linux and Factorio 1.1, 2.0 and 2.1, including stripped executables. Building requires GCC, GNU Make and glibc. Optional optimizations depend on executable layout and kernel capabilities; control behavior optimization targets Factorio 2.x.

## Stability

falloc is split into a core memory allocator and optional optimizations, which have different risk profiles:

- **Core allocator (default):** Pure `LD_PRELOAD` allocator with no binary patching or modification of Factorio's code. In addition to its own test suite (`make test`), it has been stress-tested on large non-Factorio workloads (including compiling the Linux kernel and Z3 proof suites) and verified for bit-identical Factorio simulation checksums across versions 1.1, 2.0, and 2.1.
- **Optional features** are disabled by default. `FA_HUGE_TEXT` remaps executable and read-only segments at startup. The other options modify code in memory and require matching symbols and machine code. The experimental energy, entity and radar paths have correctness tests for Factorio 2.1.28 on x86-64 Linux. See the [test instructions](tests/README.md#factorio-2128-correctness-checks) for coverage and limitations.
- **Known caveat:** When using 1 GiB HugeTLB pages, disable Factorio's non-blocking saving (`non-blocking-saving=false`). See [huge-page configuration](docs/HUGE_PAGES.md) for details.

This is still experimental software. Test on a copy of your save and compare simulation checksums and UPS before adopting it for long-term play.

## Quick start

falloc is loaded using `LD_PRELOAD`. It does not require modifying the Factorio executable, installing a mod or running Factorio as root.

### Building

Clone the repository and build the library:

```bash
git clone https://github.com/rsttls/factorio_alloc.git
cd factorio_alloc
make
```

This produces `libfactorio_alloc.so`, optimized for the CPU of the build machine using `-march=native`.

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

To enable all optional features, including the experimental ones, use the following launch options.

```bash
FA_ALL_OPT=1 LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so %command%
```

Individual flags override the `FA_ALL_OPT=1` defaults. See [configuration](docs/CONFIGURATION.md) for the full list of variables.

### Standalone and headless Factorio

From your Factorio installation directory:

```bash
LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so ./bin/x64/factorio
```

To enable optional optimizations and allocator statistics (AMD example; use `FA_CB_OPT=1` on Intel):

```bash
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_STATS=1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio
```

For headless servers, append your usual server arguments.

The flags above are examples, not necessarily the optimal configuration for your system. See the configuration and benchmark sections for more information.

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
- `FA_EN_OPT`, `FA_EN_SPARSE` and `FA_EN_WINDOW` use AVX2 for energy demand, skip unchanged energy buffers under full power and distribute eligible groups across workers.
- `FA_EOL_OPT` prefetches entities on the main thread while walking selected update lists.
- `FA_RADAR_OPT` and `FA_RADAR_SCAN` use BMI2 for chart lookups and sector selection.

The initial benchmarks used these optional settings.

| CPU | Optional settings |
| :--- | :--- |
| AMD | `FA_CB_OPT=2 FA_HUGE_TEXT=2` |
| Intel | `FA_CB_OPT=1 FA_HUGE_TEXT=2` |

The initial benchmark batch did not compare CB1 and CB2 head-to-head on either CPU. Actual performance depends on your processor and save.

See the [configuration reference](docs/CONFIGURATION.md) for all settings.

## Documentation

- [Huge-page configuration](docs/HUGE_PAGES.md) — configuring 1 GiB huge pages, memory requirements and important saving precautions.
- [Configuration reference](docs/CONFIGURATION.md) — complete environment variable reference and tuning options.
- [Technical internals](docs/INTERNALS.md) — allocator architecture, executable remapping and control behavior optimization.
- [Benchmarks](docs/BENCHMARKS.md) — detailed performance results and benchmarking methodology.
- [Building and testing](docs/BUILDING.md) — advanced build options, portable builds and test suites.
- [Troubleshooting](docs/TROUBLESHOOTING.md) — common issues, compatibility and diagnostics.

## License

[MIT](LICENSE)
