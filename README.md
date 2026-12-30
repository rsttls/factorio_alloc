# factorio_alloc (falloc)

> **Experimental branch (`2.1.28-experiemental`) targeting Factorio 2.1.28 on x86-64 Linux.** For general use on other versions, see [main](https://github.com/rsttls/factorio_alloc/tree/main). For the stable Factorio 2.1.28 preset, see [2.1.28](https://github.com/rsttls/factorio_alloc/tree/2.1.28).
>
> **All optional optimizations are off by default on this branch (`FA_ALL_OPT=0`, `FA_RELAXED=0`).** Use `FA_ALL_OPT=1` for the vanilla-exact preset. It includes `FA_CB_SKIP=3`, `FA_CHART_BATCH=1`, `FA_AC_BLEND=2` and `FA_AC_NURBS=1` on supported builds. Adding `FA_RELAXED=1` selects `FA_CB_SKIP=1` and `FA_EOL_SORT=7` while keeping chart batching and both collector optimizations enabled.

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
- Optional self-deterministic relaxed optimizations (`FA_RELAXED=1`, `FA_EOL_SORT`, `FA_CB_SKIP=1`, `FA_EN_LAZY=1`) for singleplayer / homogeneous setups.
- Configurable optimization parameters.
- No external allocator dependencies.

**Performance gains depend on your CPU, save, game version, and configuration.**

## Performance

The Intel and AMD comparisons against `main` used the **previous preset**. To select those settings today, use `FA_ALL_OPT=1 FA_CB_SKIP=0 FA_CHART_BATCH=0 FA_AC_BLEND=0 FA_AC_NURBS=0`. Across four saves the previous preset improved UPS over an optimized `main` configuration by **7.73% on Intel** and **9.98% on AMD** (geometric means).

Experiments 28 and 41 measured each addition separately against that baseline. Experiment 43 measured both collector optimizations together with CB skipping and chart batching already enabled. Their gains cannot be added to predict the combined result.

| Addition | Intel | AMD | Experiment |
|---|---:|---:|---:|
| `FA_CB_SKIP=3` | +7.72% | +6.83% | 28 |
| `FA_CHART_BATCH=1` | +0.81% | +1.31% | 41 |
| `FA_AC_BLEND=2 FA_AC_NURBS=1` | +1.46% | +1.36% | 43 |

The optional `FA_EN_LAZY=3` gained **0.61% on Intel** and **0.41% on AMD** when tested separately. The earlier relaxed configuration with `FA_EN_LAZY=3` gained **11.24% on Intel** and **9.86% on AMD** over the previous preset (Exps 27–29). To reproduce it, use `FA_ALL_OPT=1 FA_RELAXED=1 FA_EN_LAZY=3 FA_CHART_BATCH=0 FA_AC_BLEND=0 FA_AC_NURBS=0`.

See [EXPERIMENTS.md](EXPERIMENTS.md) for the complete 4-save experiment log and [docs/BENCHMARKS.md](docs/BENCHMARKS.md) for the earlier allocator comparison against glibc and mimalloc.

### Intel Core i7-12700KF (previous preset vs `main` vs stock glibc)

| Save | Stock (glibc) UPS | `main` UPS | Full UPS | Full vs `main` | Full vs stock |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `clux-5M-prom-106` | 75.19 | 96.82 | 99.39 | +2.65% | +32.19% |
| `dmb_abucnasty_2026_08_28` | 111.99 | 136.42 | 146.30 | +7.24% | +30.64% |
| `mrx8024-8M-ammo` | 126.26 | 160.41 | 184.63 | +15.09% | +46.23% |
| `mrx8024-8M-prom` | 47.23 | 61.80 | 65.69 | +6.29% | +39.06% |
| **Geometric mean gain** | — | — | — | **+7.73%** | **+36.89%** |

### AMD Ryzen 5 5500 (previous preset vs `main`)

| Save | `main` UPS | Full UPS | Full vs `main` |
| :--- | ---: | ---: | ---: |
| `clux-5M-prom-106` | 62.27 | 64.16 | +3.04% |
| `dmb_abucnasty_2026_08_28` | 90.14 | 98.43 | +9.20% |
| `mrx8024-8M-ammo` | 102.55 | 125.04 | +21.93% |
| `mrx8024-8M-prom` | 40.42 | 43.11 | +6.64% |
| **Geometric mean gain** | — | — | **+9.98%** |

## Compatibility

This branch targets Factorio 2.1.28 on x86-64 Linux only. Building requires GCC, GNU Make and glibc. Individual optimizations depend on CPU features, kernel support and the layout of the Factorio executable.

## Stability

falloc on `2.1.28-experiemental` has three risk and determinism tiers:

- **Core allocator (default, `FA_ALL_OPT=0 FA_RELAXED=0`):** Pure `LD_PRELOAD` allocator without modifying game code. Stress-tested on large non-Factorio workloads and verified for bit-identical vanilla Factorio simulation checksums across versions 1.1, 2.0, and 2.1.
- **Vanilla-exact game optimizations (`FA_ALL_OPT=1`, optional `FA_EN_LAZY=3`):** `FA_HUGE_TEXT` remaps executable and read-only segments at startup. The other options modify code in memory only after validating ELF symbols and machine code at runtime, and preserve vanilla simulation checksums.
- **Self-deterministic relaxed optimizations (`FA_RELAXED=1`, `FA_EOL_SORT`, `FA_CB_SKIP=1`, `FA_EN_LAZY=1`):** Opt-in optimizations that trade vanilla checksum compatibility for extra UPS while preserving run-to-run and cross-CPU (Intel == AMD) determinism and identical singleplayer gameplay/visuals. See [self-determinism and relaxed optimizations](docs/CONFIGURATION.md#self-determinism-and-relaxed-optimizations).
- **Known caveat:** When using 1 GiB HugeTLB pages, disable Factorio's non-blocking saving (`non-blocking-saving=false`). See [huge-page configuration](docs/HUGE_PAGES.md) for details.

This is experimental software. Test on a copy of your save and compare simulation checksums and UPS before adopting it for long-term play.

## Quick start

falloc is loaded using `LD_PRELOAD`. It does not require modifying the Factorio executable, installing a mod or running Factorio as root.

### Building

Clone the repository and build the library:

```bash
git clone --branch 2.1.28-experiemental https://github.com/rsttls/factorio_alloc.git
cd factorio_alloc
make
```

This produces `libfactorio_alloc.so`, optimized for the CPU of the build machine using `-march=native`. For another CPU, run `make portable` (defaults to `x86-64-v3`) and use `libfactorio_alloc_portable.so`.

To obtain the absolute path to the compiled library:

```bash
realpath libfactorio_alloc.so
```

### Steam

Open Factorio's properties in your Steam library and enter the following under **Launch Options** for the vanilla-exact preset (auto-selects `FA_CB_OPT=1` on Intel and `FA_CB_OPT=2` on AMD):

```bash
FA_ALL_OPT=1 LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so %command%
```

To also enable the verified self-deterministic relaxed preset:

```bash
FA_ALL_OPT=1 FA_RELAXED=1 FA_EN_LAZY=3 LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so %command%
```

Replace `/absolute/path/to/` with the actual location of the library. If Steam Linux Runtime rejects the native build or host glibc version, see [building and testing](docs/BUILDING.md) for `make portable` and [troubleshooting](docs/TROUBLESHOOTING.md#steam-linux-runtime).

Individual flags override `FA_ALL_OPT=1` and `FA_RELAXED=1` defaults. See [configuration](docs/CONFIGURATION.md) for the full list of variables.

`FA_ALL_OPT=1` enables [chart batching](docs/INTERNALS.md#chart-batching) for base Factorio and Space Age on the supported Linux 2.1.28 headless build with BMI2. Use `FA_CHART_BATCH=2 FA_STATS=2` to check predictions against Factorio or `FA_CHART_BATCH=0` to disable it.

On large polluted maps, `FA_POLLUTION_PREFETCH=1` [prefetches chunks](docs/INTERNALS.md#pollution-prefetch) for Factorio's diffusion loop. It works independently of chart batching on the supported Linux 2.1.28 headless build. Both presets leave it off. Allow at least 64 ticks for the first pass.

For experimental radar sector selection, start with `FA_RADAR_QUEUE=2 FA_STATS=2` to check the queue against the existing scan. Mode `1` uses the queue's choices. Both presets leave it off. See the [radar notes](docs/INTERNALS.md#radar) for limitations and counters.

For Space Age asteroid collectors on Linux 2.1.28 headless, `FA_ALL_OPT=1` limits [blend rows](docs/INTERNALS.md#collector-arm-blending) for fully retracted and partially extended arms (`FA_AC_BLEND=2`) and computes [arm position and tangent](docs/INTERNALS.md#collector-arm-splines) together (`FA_AC_NURBS=1`). Set either flag to `0` to disable it independently. Use `FA_AC_BLEND=3 FA_AC_NURBS=2 FA_STATS=2` to check both predictions against Factorio.

For inserters picking up from belts, `FA_TL_SEEK=2 FA_STATS=2` compares shorter item searches with a full forward walk. Mode `1` uses the shorter searches. Both presets leave this [belt lookup experiment](docs/INTERNALS.md#inserter-belt-lookups) off.

### Standalone and headless Factorio

From your Factorio installation directory:

```bash
FA_ALL_OPT=1 LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so ./bin/x64/factorio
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

## Testing

Run `make test` for the offline test suite. See [tests/README.md](tests/README.md) for details and additional suites.

## Documentation

- [Huge-page configuration](docs/HUGE_PAGES.md) — configuring 1 GiB huge pages, memory requirements and important saving precautions.
- [Configuration reference](docs/CONFIGURATION.md) — complete environment variable reference, vanilla-checksum status and self-determinism guide.
- [Technical internals](docs/INTERNALS.md) — allocator architecture, executable remapping and optimization modules.
- [Benchmarks](docs/BENCHMARKS.md) — earlier allocator comparisons and methodology.
- [Experiments](EXPERIMENTS.md) — full 4-save benchmark and R&D log on `2.1.28-experiemental`.
- [Building and testing](docs/BUILDING.md) — advanced build options, portable builds and test suites.
- [Troubleshooting](docs/TROUBLESHOOTING.md) — common issues, compatibility and diagnostics.

## License

[MIT](LICENSE)
