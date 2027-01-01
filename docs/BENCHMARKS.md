# Benchmarks

[Back to README](../README.md) · [Configuration reference](CONFIGURATION.md) · [Huge-page guide](HUGE_PAGES.md)

For the **Factorio 2.1.28-experiemental** branch, see [EXPERIMENTS.md](../EXPERIMENTS.md) for the complete benchmark history, including `FA_ALL_OPT=1`, `FA_CB_SKIP`, `FA_EN_LAZY`, and `FA_RELAXED=1`.

This page preserves an earlier, single-save comparison of the RC allocator with glibc and mimalloc. Its only optional features were `FA_CB_OPT` and `FA_HUGE_TEXT`. The results below exclude the energy, entity and radar optimizations.

## Results overview

The first Linux benchmark batch uses Factorio 2.1.28 (headless) and the unmodded `dmb_abucnasty_2026_08_28.zip` save. It contains 160 runs across two machines (8 configurations × 10 runs per machine, 1,500 updates per run).

| Configuration | UPS gain vs glibc (geomean) ↑ | UPS gain vs mimalloc (geomean) ↑ |
| :--- | ---: | ---: |
| glibc (baseline) | 0.00% | -12.96% |
| mimalloc — default | +13.57% | -1.15% |
| mimalloc — THP, purge delay −1 | +13.99% | -0.78% |
| mimalloc — huge pages, purge delay −1 | +14.89% | 0.00% |
| falloc — core, THP | +20.60% | +4.96% |
| falloc — core, huge pages | +21.22% | +5.50% |
| falloc — THP, CB1/CB2 + HT2 | +25.23% | +8.99% |
| **falloc — huge pages, CB1/CB2 + HT2** | **+25.78%** | **+9.48%** |

The overview uses the geometric mean of the per-system UPS ratios, with equal weighting for the Intel and AMD systems. The mimalloc reference is the fastest tested mimalloc configuration on each host (huge pages, purge delay −1 on both). CB1 was used on Intel and CB2 on AMD; the combined rows summarize the tested host-specific settings, rather than a single identical CB mode. Positive values indicate more UPS; negative values indicate less UPS.

- Across both systems, the core allocator with THP delivers **+20.60% UPS vs glibc** and **+4.96% vs best mimalloc**, without enabling the optional executable remapping or control behavior optimization.
- With huge pages, CB1/CB2 and HT2, falloc delivers **+25.78% UPS vs glibc** and **+9.48% vs best mimalloc** across both systems (geometric means).
- All 160 reported simulation checksums match (`1568392812`).

## Detailed results

### Factorio 2.1.28 — dmb_abucnasty (December 2026)

| Test parameter | Value |
| :--- | :--- |
| Factorio | 2.1.28 (Linux headless) |
| Save | [`dmb_abucnasty_2026_08_28.zip`](https://drive.google.com/file/d/1m1bll2rB55GpwOhoA1Th-HFiSVVYVlTY/view?usp=sharing) |
| Mods | None |
| falloc | Release-candidate build from the [project repository](https://github.com/rsttls/factorio_alloc/) |
| mimalloc | 3.7 |
| Updates per run | 1,500 |
| Runs per configuration | 10 |
| Simulation checksum | `1568392812` |
| Results supplied | 2026-12-26 |

The falloc build was benchmarked from the RC branch; the exact commit hash was not recorded in the supplied results.

#### Test systems

| | Intel | AMD |
| :--- | :--- | :--- |
| CPU | Intel Core i7-12700KF | AMD Ryzen 5 5500 |
| CPU frequency (reported by fastfetch) | 4.80 GHz | 4.27 GHz |
| Motherboard | MSI MS-7D31 (1.0) | ASRock AB350M Pro4 R2.0 |
| Available RAM (reported total) | 125.65 GiB | 15.48 GiB |
| OS | Ubuntu 24.04.4 LTS (x86-64) | Fedora Linux 45 Server Edition (x86-64) |
| Kernel | `6.8.0-155-generic` | `7.3.6-3.cachyserver1.fc45.x86_64` |
| Reserved 1 GiB HugeTLB pages | 18 (18 GiB) | 10 (10 GiB) |
| falloc explicit huge-page pool | `FA_POOL_GB=18` | `FA_POOL_GB=10` |

The reported CPU frequency is system inventory information, not a measured sustained benchmark clock. CPU affinity, power governor, system THP policy and measured page backing were not recorded in the supplied results.

#### Configuration labels

| Label | Meaning |
| :--- | :--- |
| glibc | System allocator; baseline |
| mimalloc default | Default mimalloc configuration |
| mimalloc THP / huge pages, purge delay −1 | Tuned mimalloc configurations with purging disabled, as labeled in the logs |
| falloc core, THP | Core allocator with transparent huge pages; no optional optimization flags indicated |
| falloc core, huge pages | Core allocator using a reserved 1 GiB HugeTLB pool: `FA_POOL_GB=18` on Intel and `FA_POOL_GB=10` on AMD |
| CB1 / CB2 | `FA_CB_OPT=1` / `FA_CB_OPT=2` |
| HT2 | `FA_HUGE_TEXT=2` (executable and read-only segment remapping) |

Exact runtime environment variables and measured page backing for the mimalloc configurations were not supplied. See the [configuration reference](CONFIGURATION.md) and [huge-page guide](HUGE_PAGES.md) for falloc settings.

#### mimalloc build

mimalloc 3.7 was built in Release mode with the following CMake options:

```bash
-DMI_OVERRIDE=ON \
-DMI_OPT_ARCH=ON \
-DMI_ALLOW_THP=FULL \
-DMI_OVERRIDE_CXX=ON \
-DMI_SECURE=OFF \
-DCMAKE_BUILD_TYPE=Release
```

#### Intel Core i7-12700KF

| Configuration | Mean ms/update ↓ | UPS ↑ | UPS gain vs glibc ↑ | UPS gain vs mimalloc ↑ | Run time range (s) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| glibc (baseline) | 9.175 | 109.00 | 0.00% | -12.28% | 13.388–13.877 |
| mimalloc — default | 8.143 | 122.81 | +12.67% | -1.16% | 12.126–12.284 |
| mimalloc — THP, purge delay −1 | 8.093 | 123.56 | +13.36% | -0.55% | 12.100–12.168 |
| falloc — core, THP | 7.675 | 130.29 | +19.54% | +4.87% | 11.489–11.536 |
| falloc — THP, CB1 + HT2 | 7.378 | 135.54 | +24.35% | +9.08% | 11.051–11.086 |
| mimalloc — huge pages, purge delay −1 | 8.048 | 124.25 | +13.99% | 0.00% | 12.030–12.104 |
| falloc — core, huge pages | 7.644 | 130.81 | +20.02% | +5.28% | 11.439–11.498 |
| **falloc — huge pages, CB1 + HT2** | 7.350 | **136.06** | **+24.83%** | **+9.51%** | 11.009–11.058 |

#### AMD Ryzen 5 5500

| Configuration | Mean ms/update ↓ | UPS ↑ | UPS gain vs glibc ↑ | UPS gain vs mimalloc ↑ | Run time range (s) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| glibc (baseline) | 14.023 | 71.31 | 0.00% | -13.64% | 20.058–21.410 |
| mimalloc — default | 12.250 | 81.63 | +14.48% | -1.14% | 18.286–18.447 |
| mimalloc — THP, purge delay −1 | 12.234 | 81.74 | +14.63% | -1.01% | 18.286–18.396 |
| falloc — core, THP | 11.527 | 86.76 | +21.66% | +5.06% | 17.182–17.377 |
| falloc — THP, CB2 + HT2 | 11.120 | 89.93 | +26.11% | +8.90% | 16.593–16.832 |
| mimalloc — huge pages, purge delay −1 | 12.110 | 82.58 | +15.80% | 0.00% | 18.115–18.203 |
| falloc — core, huge pages | 11.455 | 87.30 | +22.43% | +5.72% | 17.084–17.256 |
| **falloc — huge pages, CB2 + HT2** | 11.065 | **90.38** | **+26.74%** | **+9.45%** | 16.514–16.671 |

#### Interpretation

- The fastest **core-only** setting on both machines uses huge pages: +20.0% UPS on Intel and +22.4% on AMD versus glibc.
- Adding CB1/CB2 and HT2 to the huge-page configuration yields a further +4.0% UPS on Intel and +3.5% on AMD versus core falloc with huge pages.
- The Intel and AMD optional configurations use different CB modes. These results do not directly establish whether CB1 or CB2 is faster on either CPU.
- The differences between core THP and core huge-page runs are small in this batch (about 0.4% and 0.6% UPS on Intel and AMD respectively). Further workloads and controlled repeats are needed before drawing broad conclusions about page sizes.
- Matching checksums support determinism for this workload and these runs; they are not a guarantee of compatibility for all saves or Factorio versions.

<details>
<summary>Raw measured run times (all 160 runs)</summary>

Each line lists the 10 elapsed times in milliseconds, in original run order. Every run performed 1,500 updates and reported checksum `1568392812`.

The original Intel log's `HP2` label is a confirmed typo for `HT2` (`FA_HUGE_TEXT=2`); the detailed table uses the corrected label.

**Intel**

```text
glibc
  13387.622, 13669.819, 13760.788, 13807.729, 13805.612, 13819.249, 13876.770, 13840.985, 13835.874, 13814.637
mimalloc default
  12126.363, 12151.763, 12161.866, 12173.563, 12203.312, 12251.152, 12252.288, 12259.985, 12274.532, 12283.750
mimalloc THP + PURGE_DELAY=-1
  12099.996, 12138.196, 12127.263, 12120.591, 12131.633, 12152.496, 12146.250, 12168.454, 12161.021, 12151.444
falloc THP
  11536.170, 11510.912, 11518.825, 11501.301, 11500.026, 11507.181, 11498.730, 11535.811, 11488.869, 11525.867
falloc THP + CB1 + HP2
  11068.170, 11062.839, 11050.595, 11074.227, 11066.863, 11060.263, 11066.069, 11070.345, 11065.876, 11086.341
mimalloc huge + purge=-1
  12030.019, 12054.339, 12061.598, 12077.827, 12083.353, 12076.596, 12068.867, 12084.438, 12085.412, 12103.591
falloc huge
  11497.891, 11480.385, 11471.192, 11438.934, 11468.878, 11444.593, 11464.742, 11481.830, 11474.027, 11445.017
falloc huge + CB1 + HT2
  11057.757, 11019.635, 11040.130, 11017.199, 11027.818, 11015.572, 11008.966, 11021.998, 11012.313, 11022.433
```

**AMD**

```text
glibc
  20846.229, 20058.411, 20600.577, 21022.426, 21207.549, 21310.455, 21333.039, 21333.219, 21409.539, 21230.818
mimalloc default
  18307.775, 18357.942, 18286.349, 18431.726, 18436.713, 18447.469, 18286.197, 18350.802, 18403.159, 18442.910
mimalloc THP + PURGE_DELAY=-1
  18303.080, 18318.687, 18389.315, 18345.430, 18285.701, 18363.962, 18392.939, 18389.987, 18319.154, 18396.037
falloc THP
  17377.237, 17265.173, 17315.139, 17304.600, 17312.329, 17279.218, 17287.188, 17238.327, 17181.938, 17339.152
falloc THP + CB2 + HT2
  16831.772, 16657.622, 16660.937, 16698.934, 16657.554, 16715.228, 16639.222, 16592.645, 16679.441, 16666.790
mimalloc huge + purge=-1
  18152.758, 18153.629, 18149.508, 18115.029, 18160.011, 18195.784, 18175.077, 18165.290, 18180.798, 18202.710
falloc huge
  17256.131, 17197.995, 17195.029, 17170.959, 17084.204, 17114.010, 17190.907, 17181.759, 17175.600, 17251.077
falloc huge + CB2 + HT2
  16549.862, 16575.166, 16614.446, 16514.132, 16636.880, 16671.248, 16590.222, 16565.874, 16638.493, 16613.605
```

</details>

## Methodology

For each configuration in the initial batch, all ten runs were included; no runs were discarded. Metrics are calculated from the full reported elapsed times, rather than the rounded per-update averages printed by Factorio.

- **Mean ms/update:** total elapsed milliseconds across runs divided by total updates. Lower is better.
- **UPS:** total updates divided by total elapsed time in seconds. Higher is better.
- **UPS gain vs glibc:** `(UPS_configuration / UPS_glibc - 1) × 100%`.
- **UPS gain vs mimalloc:** `(UPS_configuration / UPS_best_mimalloc - 1) × 100%`, using the fastest tested mimalloc configuration on the same host (huge pages, purge delay −1 in this batch).
- **Geometric mean UPS gain:** `(product of per-system UPS ratios)^(1/N) - 1`, expressed as a percentage, where `N` is the number of comparable systems. Compute the ratios using the relevant baseline before averaging; never take the geometric mean of signed percentage gains. This gives each system equal weight and avoids mixing absolute UPS across different CPUs. All gain metrics describe throughput changes, not percentage reductions in elapsed time.
- **Run time range:** minimum and maximum complete-run time across the ten repeats, expressed in seconds.

Each comparison uses the corresponding baseline on its own host. Per-configuration UPS is derived from all ten runs; no best-run selection is used. Only normalized speedup ratios are aggregated across systems.

## Running your own benchmarks

Use the same save, game version, mods, CPU affinity, power settings and background load across configurations. Use enough runs and updates to obtain stable results, and compare the simulation checksum against vanilla on every run. Do not mix results from different workloads or hosts into one baseline.

The examples use the initial batch's run count and length. Start with a clean environment so inherited `FA_*` settings do not override the examples. Use the same page configuration for both sides of a comparison.

### Full 2.1.28 preset

```bash
FA_ALL_OPT=1 FA_POOL_GB=-1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1500 --benchmark-runs 10
```

This example uses THP and the expanded Exp 49 preset. To reproduce the original `all_opt` stack or older baselines, see the [explicit overrides](CONFIGURATION.md#optional-features-vanilla-exact). To isolate the extra optimizations, replace `FA_ALL_OPT=1` with `FA_ALL_OPT=0 FA_HUGE_TEXT=2 FA_CB_OPT=1` on Intel or `FA_ALL_OPT=0 FA_HUGE_TEXT=2 FA_CB_OPT=2` on AMD.

### Vanilla (glibc)

```bash
./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1500 --benchmark-runs 10
```

Ensure no alternative allocator is preloaded.

### Core falloc (THP)

```bash
FA_ALL_OPT=0 FA_POOL_GB=-1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1500 --benchmark-runs 10
```

### Core falloc (1 GiB HugeTLB pages)

Reserve sufficient 1 GiB huge pages first, following the [huge-page guide](HUGE_PAGES.md). The initial batch explicitly used `FA_POOL_GB=18` on Intel and `FA_POOL_GB=10` on AMD. Adjust the reservation and pool size for your system.

```bash
FA_ALL_OPT=0 FA_POOL_GB=18 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1500 --benchmark-runs 10
```

`FA_POOL_GB=0` is an alternative that automatically detects free reservations; verify that the intended page backing was actually used.

### Earlier RC settings (control behavior and executable remapping)

```bash
FA_ALL_OPT=0 FA_POOL_GB=10 FA_HUGE_TEXT=2 FA_CB_OPT=2 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 1500 --benchmark-runs 10
```

The example above is the AMD huge-page configuration from this batch. The equivalent settings for Intel are `FA_ALL_OPT=0 FA_POOL_GB=18 FA_HUGE_TEXT=2 FA_CB_OPT=1`. For THP runs, use `FA_POOL_GB=-1`. See the [configuration reference](CONFIGURATION.md).

> **Important:** Disable Factorio's non-blocking saving when using 1 GiB HugeTLB pages, as described in the [huge-page guide](HUGE_PAGES.md).

## Adding new results

Add a separate subsection under **Detailed results** for each new benchmark batch or workload. Record:

- Factorio version, save name or download URL, mod versions and expected checksum.
- falloc commit/release, build settings, baseline glibc and mimalloc versions.
- CPU, RAM configuration, OS, kernel, CPU affinity and power settings.
- Page configuration, allocator environment variables and confirmation of actual page backing.
- Updates per run, number of repeats, run order and any exclusions.
- Raw elapsed times or a link to checked-in raw benchmark logs.

Use the same result columns and formulae as above. If either baseline changes, recompute gains using the relevant host and workload. Keep workload-specific results separate. Aggregate normalized speedup ratios with geometric means only for comparable, matched results; state the number of systems or workloads and any weighting.
