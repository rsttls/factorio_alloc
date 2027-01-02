# factorio_alloc (falloc)

> **Experimental branch (`2.1.28-experiemental`) targeting Factorio 2.1.28 on x86-64 Linux.** For general use on other versions, see [main](https://github.com/rsttls/factorio_alloc/tree/main). For the stable Factorio 2.1.28 preset, see [2.1.28](https://github.com/rsttls/factorio_alloc/tree/2.1.28).
>
> **All optional optimizations are off by default on this branch (`FA_ALL_OPT=0`, `FA_RELAXED=0`).** Use `FA_ALL_OPT=1` for the vanilla-exact preset. It includes the `all_opt_max` stack from Exp 49, the three additions from Exp 54, `FA_CB_PREP=1`, `FA_HUB_COUNTS=1` and `FA_FLOW_FANOUT=1` on supported builds. See the [full preset](docs/CONFIGURATION.md#optional-features-vanilla-exact). Adding `FA_RELAXED=1` selects `FA_CB_SKIP=1` and `FA_EOL_SORT=7`. This disables `FA_CB_PREP` because it requires `FA_CB_SKIP=3`.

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
- Optional self-deterministic relaxed optimizations (`FA_RELAXED=1`, `FA_EOL_SORT`, `FA_CB_SKIP=1`, `FA_EN_LAZY=1`) for singleplayer only.
- Configurable optimization parameters.
- No external allocator dependencies.

**Performance gains depend on your CPU, save, game version, and configuration.**

## Performance

In [Exp 68](EXPERIMENTS.md#exp-68--fa_flow_fanout1-single-lookup-8-precision-flowstatistics-fanout-5-saves), sharing one lookup across eight statistics intervals improved UPS by **1.06% on Intel** and **1.30% on AMD** over the previous preset across five saves. All 40 checksums matched vanilla. Set `FA_FLOW_FANOUT=0` to restore the previous preset.

In [Exp 59](EXPERIMENTS.md#exp-59--fa_hub_counts1-platform-hub-totals-from-the-requester-5-saves), `FA_HUB_COUNTS=1` and `FA_CB_PREP=1` together improved UPS by **+2.91% on Intel** and **+2.95% on AMD** over the Exp 54 preset across five saves. These measurements predate the hub deconstruction and overflow guards.

In Exp 54, adding `FA_EOL_PRED=1`, `FA_AC_SPAWN=1` and `FA_INS_STACKS=1` improved UPS by a further **+1.78% on Intel** and **+2.06% on AMD** over the preset below, with vanilla checksums on all five saves. `FA_ALL_OPT=1` now includes them.

In Exp 49, the expanded `FA_ALL_OPT=1` preset matched vanilla checksums across five saves on Intel and AMD. The nine added modes improved UPS by **+2.84% on Intel** and **+1.63% on AMD** over the previous preset. Compared with the Exp 44 glibc results, the expanded preset reached **+57.51% on Intel** and **+59.93% on AMD**. Adding `FA_RELAXED=1` reached **+61.78%** and **+62.10%**, respectively, with matching Intel and AMD checksums. See [Exp 49](EXPERIMENTS.md#exp-49--full-stack-sweeps-all_opt-vs-all_opt_max-vs-relaxed-variants-5-saves).

### Historical Exp 44 comparison

Measured across 5 saves (`2×1500` ticks, after the `src/fa_en.c` `fp-contract=off` fix). The previous `FA_ALL_OPT=1` preset improved UPS over stock `glibc` by **+52.14% on Intel** and **+56.00% on AMD** (**+28.91%** and **+31.40%** over `mimalloc` with 1 GiB huge pages); adding `FA_RELAXED=1` reaches **+56.05% on Intel** and **+57.77% on AMD** (**+32.23%** and **+32.90%** over `mimalloc`).

`mimalloc` was run with `MIMALLOC_PURGE_DELAY=-1 MIMALLOC_ALLOW_THP=1 MIMALLOC_ALLOW_LARGE_OS_PAGES=1` (`18 GiB` huge pages on Intel, `4 GiB` huge pages on AMD). All 5 saves match vanilla `glibc` simulation checksums exactly under `mimalloc`, `falloc`, and `FA_ALL_OPT=1` (`Intel == AMD`). `FA_RELAXED=1` is intentionally self-deterministic (`Intel == AMD`, 20/20 runs) across all 5 saves.

See [EXPERIMENTS.md](EXPERIMENTS.md) for the complete experiment log and checksum table.

### Intel Core i7-12700KF (`2×1500` ticks)

| Save | `glibc` | `mimalloc` (18G HP) | `falloc` | `FA_ALL_OPT=1` | `ALL_OPT + RELAXED` | `ALL_OPT` vs `glibc` / `mimalloc` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| `Megabase_600_Nauvis_done` | 121.54 | 141.17 | 145.88 | 186.86 | 191.44 | +53.75% / +32.36% |
| `clux-5M-prom-106` | 75.13 | 91.78 | 94.99 | 106.14 | 108.17 | +41.29% / +15.65% |
| `dmb_abucnasty_2026_08_28` | 111.37 | 124.67 | 130.08 | 161.79 | 169.08 | +45.27% / +29.77% |
| `mrx8024-8M-ammo` | 125.25 | 147.63 | 152.56 | 216.12 | 220.97 | +72.55% / +46.39% |
| `mrx8024-8M-prom` | 47.44 | 58.00 | 60.86 | 71.01 | 72.28 | +49.70% / +22.42% |
| **Geomean vs `glibc`** | — | **+18.01%** | **+22.60%** | **+52.14%** | **+56.05%** | — |
| **Geomean vs `mimalloc`** | — | — | **+3.88%** | **+28.91%** | **+32.23%** | — |

### AMD Ryzen 5 5500 (`2×1500` ticks)

| Save | `glibc` | `mimalloc` (4G HP) | `falloc` | `FA_ALL_OPT=1` | `ALL_OPT + RELAXED` | `ALL_OPT` vs `glibc` / `mimalloc` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| `Megabase_600_Nauvis_done` | 77.45 | 90.50 | 95.12 | 120.32 | 121.89 | +55.35% / +32.95% |
| `clux-5M-prom-106` | 48.93 | 58.64 | 61.05 | 68.50 | 69.38 | +40.01% / +16.82% |
| `dmb_abucnasty_2026_08_28` | 71.24 | 81.91 | 86.40 | 109.78 | 112.18 | +54.10% / +34.03% |
| `mrx8024-8M-ammo` | 76.59 | 93.65 | 98.85 | 144.95 | 144.46 | +89.25% / +54.79% |
| `mrx8024-8M-prom` | 31.69 | 37.97 | 39.74 | 46.16 | 46.75 | +45.64% / +21.58% |
| **Geomean vs `glibc`** | — | **+18.72%** | **+24.63%** | **+56.00%** | **+57.77%** | — |
| **Geomean vs `mimalloc`** | — | — | **+4.98%** | **+31.40%** | **+32.90%** | — |

## Compatibility

This branch targets Factorio 2.1.28 on x86-64 Linux only. Building requires GCC, GNU Make and glibc. Individual optimizations depend on CPU features, kernel support and the layout of the Factorio executable.

## Stability

falloc on `2.1.28-experiemental` has three risk and determinism tiers:

- **Core allocator (default, `FA_ALL_OPT=0 FA_RELAXED=0`):** Pure `LD_PRELOAD` allocator without modifying game code. Stress-tested on large non-Factorio workloads and verified for bit-identical vanilla Factorio simulation checksums across versions 1.1, 2.0, and 2.1.
- **Vanilla-exact game optimizations (`FA_ALL_OPT=1`):** `FA_HUGE_TEXT` remaps executable and read-only segments at startup. The other options modify code in memory only after validating ELF symbols and machine code at runtime, and preserve vanilla simulation checksums.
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

### Supported Linux builds

The library automatically recognizes the x86-64 graphical standalone (`full`), Steam (`steam`) and headless (`headless`) releases of Factorio 2.1.28 build 88205. With `FA_ALL_OPT=1 FA_STATS=1`, check for `flowf=1(on=1)`, `cb_prep=1`, `hubc=1(on=1)`, `acb=2(on=1)`, `acn=1(on=1)` and, on BMI2 CPUs, `chart=1(on=1)`. See [local compatibility tests](tests/README.md#linux-build-compatibility).

### Steam

Open Factorio's properties in your Steam library and enter the following under **Launch Options** for the vanilla-exact preset (auto-selects `FA_CB_OPT=1` on Intel and `FA_CB_OPT=2` on AMD):

```bash
FA_ALL_OPT=1 LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so %command%
```

To also enable the verified self-deterministic relaxed preset:

```bash
FA_ALL_OPT=1 FA_RELAXED=1 LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so %command%
```

Replace `/absolute/path/to/` with the actual location of the library. If Steam Linux Runtime rejects the native build or host glibc version, see [building and testing](docs/BUILDING.md) for `make portable` and [troubleshooting](docs/TROUBLESHOOTING.md#steam-linux-runtime).

Individual flags override `FA_ALL_OPT=1` and `FA_RELAXED=1` defaults. See [configuration](docs/CONFIGURATION.md) for the full list of variables.

`FA_ALL_OPT=1` enables [chart batching](docs/INTERNALS.md#chart-batching) for base Factorio and Space Age on a supported Linux 2.1.28 build with BMI2. Use `FA_CHART_BATCH=2 FA_STATS=2` to check predictions against Factorio, `FA_CHART_BATCH=5` to isolate lookahead with native queue handling, or `FA_CHART_BATCH=0` to disable it.

On large polluted maps, `FA_POLLUTION_PREFETCH=1` [prefetches chunks](docs/INTERNALS.md#pollution-prefetch) for Factorio's diffusion loop. It works independently of chart batching on a supported Linux 2.1.28 build. Both presets leave it off. Allow at least 64 ticks for the first pass.

For experimental radar sector selection, start with `FA_RADAR_QUEUE=2 FA_STATS=2` to check the queue against the existing scan. Mode `1` uses the queue's choices and is enabled by `FA_ALL_OPT=1`. See the [radar notes](docs/INTERNALS.md#radar) for limitations and counters.

On rocket-heavy Space Age saves, `FA_ALL_OPT=1` enables `FA_ORBIT_SLOTS=1` to reuse [cargo slot counts](docs/INTERNALS.md#orbital-cargo-slots) during a logistics update. Use `FA_ORBIT_SLOTS=2 FA_STATS=2` to verify cache hits against Factorio.

For Space Age platforms with many collectors, `FA_AC_FANOUT=1` tests [new chunks against collectors](docs/INTERNALS.md#collector-fanout) four at a time on AVX2 CPUs. This experiment is opt-in. Use `FA_AC_FANOUT=2 FA_STATS=2` to compare each offer against Factorio.

For Space Age asteroid collectors on Linux 2.1.28, `FA_ALL_OPT=1` limits [blend rows](docs/INTERNALS.md#collector-arm-blending) for fully retracted and partially extended arms (`FA_AC_BLEND=2`) and computes [arm position and tangent](docs/INTERNALS.md#collector-arm-splines) together (`FA_AC_NURBS=1`). Set either flag to `0` to disable it independently. Use `FA_AC_BLEND=3 FA_AC_NURBS=2 FA_STATS=2` to check both predictions against Factorio.

For [inserters feeding labs from belts](docs/INTERNALS.md#inserters-feeding-labs), use `FA_ALL_OPT=1 FA_INS_LAB=2 FA_STATS=2` to check predictions while Factorio performs every update. Mode `1` skips eligible failed pickups. Both presets leave this experiment off. Live checksum equivalence is unverified.

For inserters picking up from belts, `FA_TL_SEEK=2 FA_STATS=2` compares shorter item searches with a full forward walk. Mode `1` uses the shorter searches. Both presets leave this [belt lookup experiment](docs/INTERNALS.md#inserter-belt-lookups) off.

Three [crafting experiments](docs/INTERNALS.md#crafting-machines) target work in progress (`FA_CRAFT_STEP`), item availability and capacity checks (`FA_CRAFT_ITEMS`), and production statistics lookups (`FA_CRAFT_FLOW`). `FA_ALL_OPT=1` enables all three in mode `1`. Use `2` with `FA_STATS=2` for shadow checks or `1` for live use. In [Exp 47](EXPERIMENTS.md), all 140 live runs matched vanilla checksums across five saves on Intel and AMD.

### Standalone and headless Factorio

From your Factorio installation directory:

```bash
FA_ALL_OPT=1 LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so ./bin/x64/factorio
```

The graphical standalone release reports `linux64, full` when you run `./bin/x64/factorio --version`. For headless servers, append your usual server arguments. Add `FA_STATS=1` before the command to see which optimizations activated.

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
