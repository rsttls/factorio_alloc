# Benchmarks

Unless a section specifies otherwise, benchmarks ran on the Ryzen 5 5500 server (`rsttls@192.168.1.130`: AMD Ryzen 5 5500 Zen 3, 6C/12T, 16 MiB L3, 15 GiB RAM, `6 × 1 GiB` static HugeTLB, Fedora 45 / Linux `7.3.6-3.cachyserver1.fc45.x86_64`) with `free_hugepages == 6` verified before and after every run and 100% identical simulation checksums across all compared configs.

See [README.md](README.md) for the core allocator, [PGSP.md](PGSP.md) for PGSP v2, and [PREFETCHING.md](PREFETCHING.md) for `FA_SCOUT` and `FA_CB_OPT`.

---

## Entity update candidates

**The [EOL safety audit](PREFETCHING.md#entityorderlist-safety-audit) ruled out the proposed whole-function replacement.** No new EOL benchmarks were run. The old bridge numbers below apply to the historical implementation only.

- In the [contributor runs](#contributor-benchmarks-ryzen-9-9950x3d--intel-i7-12700kf-6d9b28d), the six-list T0 mask reduced tick time on the i7-12700KF by 1.4% on `prom` and 2.2% on `clux`. On the 9950X3D, `prom` improved by 1.7% and 3.1% on the two CCDs. Intel's NTA arm increased tick time by 0.5% on `prom` and 0.4% on `clux`.
- In the [Scout comparison](#automatic-disabled-and-fixed-lead-scout-2026-12-22), auto Scout improved Ryzen UPS by 3.40% on `clux` and 3.02% on `prom`. It lost UPS on all six Intel saves. Those comparisons included PGSP replay and huge text. A future isolated experiment needs fresh same-build controls.
- The historical `r3_all_2k` verbose tables put Inserter at 2.7593 of 9.2703 ms of `entityUpdate` on `clux` and 3.2449 of 14.2381 ms on `prom`. Native 2.1.28 already prefetches 11 lines for the next Inserter. A new hint must justify its incremental cost. The [CB state-write results](#patch-3-interleaved-comparison) were mixed by CPU, and [TL write hints](#interleaved-tl-comparison) still lost to native on average.

---

## Transport line prefetching

**The TL detour has been retired.** The mode and batch labels below describe historical builds. Each of the seven batch-8 configurations increased the geometric mean of `transportLinesUpdate` time on both CPUs. The clearest regression was on `ammo`, where even the worker without hints took 10.88% longer on Ryzen and 9.11% longer on Intel.

### Interleaved TL comparison

`results_ed41248_tl.md` identifies the allocator as `ed41248-dirty`. The uncommitted changes are unspecified. Each CPU ran four unmodded saves with two 1,500-tick repetitions per candidate. The native control used the same allocator with `FA_TL_OPT=0`. All runs used `FA_STATS=1 FA_CB_OPT=0 FA_SCOUT=0`. The report does not include free HugeTLB counts before and after each run.

All **112 candidate checksums** matched the control for the same host and save. Checksums differed between hosts. All 64 first-repetition `[FA]` lines identified game build `8e96f86f` and the expected mode and batch cap. The 56 candidate `[FA TL]` lines confirmed the requested hint settings.

The table shows four-save geometric mean changes against neighboring native controls. Lower TL time and higher UPS are better. All candidates used `FA_TL_BATCH=8`. PW means `PREFETCHW` on the first two body lines. The four-line variant adds two NTA reads. Only the last row enabled a child hint.

| Candidate | Mode | Ryzen 5 5500 TL time | Ryzen UPS | Core i7-12700KF TL time | Intel UPS |
| --- | ---: | ---: | ---: | ---: | ---: |
| Batch only | 4 | +4.20% | -0.35% | +3.06% | -0.22% |
| One ahead, PW | 3 | +1.55% | -0.28% | +0.88% | -0.11% |
| D1=2, PW | 1 | +2.80% | -0.32% | +1.03% | -0.06% |
| D1=2, PW, four lines | 1 | +1.45% | +0.11% | +2.34% | -0.21% |
| D1=2, NTA | 2 | +2.70% | -0.07% | +2.36% | -0.27% |
| D1=3, PW | 1 | +2.87% | +0.12% | +1.20% | -0.08% |
| D1=4, PW, one child at D2=2 | 1 | +6.90% | -0.33% | +7.56% | -0.54% |

**One-ahead PW recovered part of the batch-only cost on every save.** Comparing each worker's TL time relative to its own controls gives about 2.5% lower time on Ryzen and 2.1% lower on Intel for mode 3 versus mode 4. Mode 3 adds both cross-group hints and one-ahead hints. The report cannot separate their effects or distinguish write hints from T0 at the same distance.

| Save | Mean lines/group, Ryzen / Intel | Ryzen batch only | Ryzen one ahead | Intel batch only | Intel one ahead |
| --- | ---: | ---: | ---: | ---: | ---: |
| `clux` | 21.743 / 21.723 | +2.52% | +0.11% | +2.97% | +0.58% |
| `prom` | 22.824 / 22.832 | +1.94% | -0.18% | +1.18% | -0.76% |
| `abucnasty` | 14.313 / 14.321 | +1.72% | -1.05% | -0.76% | -2.96% |
| `ammo` | 28.596 / 28.610 | +10.88% | +7.56% | +9.11% | +6.95% |

Percentages are TL time changes against native. The first repetition showed identical group and line totals across candidates within each host and save. No empty groups were observed, so the empty-group shortcut still has only synthetic coverage. `ammo` had the longest groups and the fewest group visits. The report lacks per-worker timings to establish whether load imbalance explains its slowdown.

All rolling workers sampled 320-byte bodies with `node_off=decoded_off=0x18` in one to six attempts. The highest-ranked child was at `0x50` or `0x108`. The D1=4 configuration took longer than native in all 16 repetitions. Without a D1=4 control with children disabled, the cost of the child hint alone is unknown. The resync count per 100 line visits ranged from 0.35–0.64 in modes 3 and 4 to 0.81–1.23 at D1=4. Rolling workers also count changes to later links, so these rates measure different events.

### What earlier runs tested

- The Round 3 worker synchronously chased a third successor. On a PGSP layout it increased `transportLinesUpdate` time by 2.89%. Round 4 removed that worker.
- Round 6 tried two-ahead T0 bodies at batches 1 and 4, two-ahead NTA bodies at batch 1, and one-ahead T0 bodies at batch 4. Both two-ahead modes also issued T0 hints for calibrated children. The one-ahead worker gained 0.53% UPS on `abucnasty` and 0.93% on `prom` relative to `r6_pgsp`.
- With the faster `univ_r5` setup in the [four-save validation](#factorio-2128-full-4-save-validation-fa_tl_opt-on-univ_r5-2000-ticks-3-reps-shuffled-ck4281504388), both batch-4 variants lost UPS on all four saves. Mode 3 lost 0.03% to 0.63% and mode 1 lost 0.38% to 1.17%. The PGSP, CB and Scout settings in that run limit comparisons with the new report.

### Mode 1 before TL worker specialization

Transport line updates accounted for 6.04% to 8.81% of mean tick time in this earlier report. A 5% reduction in that phase would save about 0.30% to 0.44% of tick time if everything else stayed fixed.

Both server sections of `results_a03eb29_tl1.md` identify `a03eb29` despite the stale `5efb519` title. Each row averages two 1,500-tick runs. Ryzen is the Ryzen 5 5500 and Intel is the Core i7-12700KF. TL time is the verbose `transportLinesUpdate` mean. The last column divides that value by the timing summary's mean ms/tick.

| CPU | Unmodded save | UPS | ms/tick | TL ms/tick | TL share |
| --- | --- | ---: | ---: | ---: | ---: |
| Ryzen | `clux` | 58.1 | 17.207 | 1.170 | 6.80% |
| Ryzen | `abucnasty` | 85.0 | 11.765 | 1.036 | 8.81% |
| Ryzen | `ammo` | 97.5 | 10.256 | 0.791 | 7.71% |
| Ryzen | `prom` | 37.8 | 26.489 | 1.599 | 6.04% |
| Intel | `clux` | 93.0 | 10.749 | 0.834 | 7.76% |
| Intel | `abucnasty` | 126.9 | 7.878 | 0.678 | 8.61% |
| Intel | `ammo` | 149.3 | 6.700 | 0.536 | 8.00% |
| Intel | `prom` | 59.9 | 16.683 | 1.099 | 6.59% |

All 16 runs exited successfully. Each first-repetition discovery log showed `tlm:beg=0x28,end=0x30,sent=0x48(det=1)`. This confirms layout discovery. The report omits the final `[FA]` line, so installation and batch size are unverified. It also lacks a TL-off control, simulation checksums and HugeTLB availability checks. These timings cannot establish a speedup or validate the later worker changes.

---

## Control behavior prefetching (2026-12-23)

**Early wire hints increased CB time on every save on both CPUs.** At batch 64 and `16/10/4`, adding early hints alone reduced average UPS by 1.11% on the Ryzen 5 5500 and 0.33% on the Core i7-12700KF. We removed the early hints. [Mode 2](PREFETCHING.md#mode-2-prefetch-hints) now defaults to the state-only configuration where supported. State-only writes showed small UPS gains on Intel and losses on Ryzen in both interleaved comparisons.

The four reports below cover four unmodded saves on each CPU, with two 1,500-tick repetitions per candidate and save. CB time means `controlBehaviorUpdate` in ms/tick. Higher UPS and lower CB time are better. The reports do not establish free HugeTLB page counts before and after each run. Checksum coverage is listed separately for each comparison.

### Patch 1 and the hotfix

At `5efb519`, `FA_CB_OPT=2` used decoded wire offsets, reused the previous vtable lookup and queued dispatches in a ring. The first five numeric columns come from `results.md`. The reported UPS changes compare mode 2 with the same build's `default` row. They measure enabling the entire pipeline. The report rounds UPS to one decimal place.

The hotfix used fixed ring storage and specialized the batch loop for T0 or NTA. The final two columns come from the separate mode 2 run in `results_3f17bd9.md`. Both server sections identify `3f17bd9` despite the older commit in the report title. Without a concurrent control, the hotfix's incremental effect is unknown. Neither Patch 1 report includes simulation checksums.

| CPU | Save | Default UPS | Mode 2 UPS | Δ UPS | Default CB | Mode 2 CB | Hotfix UPS | Hotfix CB |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Ryzen | `abucnasty` | 86.1 | 89.3 | +3.72% | 2.398 | 2.037 | 89.4 | 2.037 |
| Ryzen | `ammo` | 97.1 | 104.5 | +7.63% | 1.805 | 1.423 | 103.4 | 1.448 |
| Ryzen | `clux` | 58.7 | 59.2 | +0.82% | 1.407 | 1.224 | 59.0 | 1.218 |
| Ryzen | `prom` | 38.0 | 38.7 | +1.89% | 2.340 | 1.979 | 38.6 | 1.973 |
| Intel | `abucnasty` | 129.4 | 132.5 | +2.41% | 1.667 | 1.537 | 132.3 | 1.541 |
| Intel | `ammo` | 151.7 | 155.8 | +2.69% | 1.189 | 1.103 | 155.5 | 1.102 |
| Intel | `clux` | 94.5 | 95.8 | +1.40% | 0.797 | 0.709 | 95.7 | 0.714 |
| Intel | `prom` | 60.6 | 61.5 | +1.41% | 1.437 | 1.278 | 61.4 | 1.280 |

Mode 2 reduced CB time on all eight CPU and save combinations. The largest whole-tick gain was on Ryzen `ammo`, where CB time fell from 1.805 to 1.423 ms/tick. The separate `FA_CB_OPT=0` run on that save also beat `default` by 1.54% UPS, illustrating the variation between runs.

### Patch 2 interleaved comparison

At `cafc044`, the runner alternated each candidate with a full NTA control at batch 64, distances `16/10/4` and write hints off. Each repetition used the mean of the two neighboring controls. The table averages the four per-save percentage changes in `results_cafc044.md` with equal weight. The separate CB-off run supplied the checksum reference. Both hosts reported Factorio build ID `8e96f86fca72e243949cba5b637b309aee0c84dd` in the first repetition.

Compact hints targeted the behavior base and both wire fields. The fourth target added `+0x180`. Full coverage also included `+0x100` and `+0x1c0`. The recorded layout had wire offsets `0xb8` and `0x140` and state offset `0x1d8`. The state hint targeted the mutated byte. The output hint targeted the worker's `mt_out` once per update.

| Candidate | D1/D2/D3 | Ryzen Δ UPS | Ryzen Δ CB time | Intel Δ UPS | Intel Δ CB time |
| --- | --- | ---: | ---: | ---: | ---: |
| Compact NTA | 16/10/4 | -1.94% | +11.08% | -0.59% | +5.40% |
| Compact T1 | 16/10/4 | -1.95% | +11.85% | -1.01% | +4.50% |
| Compact T1 + `0x180` | 16/10/4 | -1.26% | +9.75% | -0.86% | +4.27% |
| Compact T1 | 10/6/3 | -1.53% | +10.72% | -1.19% | +5.54% |
| Compact T1 + `0x180` | 10/6/3 | -1.08% | +9.12% | -0.78% | +4.62% |
| Full T1 | 16/10/4 | -0.16% | +1.98% | -0.51% | +1.07% |
| Full NTA + state write | 16/10/4 | -0.16% | -0.38% | +0.27% | -0.54% |
| Full NTA + state and output writes | 16/10/4 | -0.08% | -0.44% | +0.15% | -0.52% |

Adding `+0x180` reduced the average UPS loss for compact T1 at both distances. Full T1 also lost to full NTA on average. Only compact T1 variants ran at `10/6/3`. The sweep omitted `8/5/2` and output-only writes, so it leaves the effect of shorter distances on full NTA open.

#### State-only write hint by save

Control UPS is the mean of all 18 control runs per CPU and save. Each delta uses neighboring controls as above. Entity time means `entityUpdate` in ms/tick.

| CPU | Save | Control UPS | Δ UPS | Δ CB time | Δ entity time | Rep 1 Δ UPS | Rep 2 Δ UPS |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Ryzen | `abucnasty` | 88.75 | +0.44% | -1.73% | -1.06% | -0.02% | +0.90% |
| Ryzen | `ammo` | 103.19 | -0.77% | +0.97% | +0.85% | -0.33% | -1.21% |
| Ryzen | `clux` | 58.89 | -0.23% | -0.37% | +0.28% | -0.37% | -0.09% |
| Ryzen | `prom` | 38.65 | -0.06% | -0.37% | +0.13% | +0.14% | -0.27% |
| Intel | `abucnasty` | 132.32 | +0.39% | -0.67% | -0.51% | +0.61% | +0.17% |
| Intel | `ammo` | 155.31 | +0.63% | -1.22% | -0.63% | +0.94% | +0.32% |
| Intel | `clux` | 95.84 | +0.19% | +0.15% | -0.28% | +0.27% | +0.10% |
| Intel | `prom` | 61.52 | -0.12% | -0.41% | +0.12% | -0.12% | -0.13% |

State-only writes improved UPS in both repetitions on Intel `abucnasty`, `ammo` and `clux`. They lost both repetitions on Intel `prom` and on Ryzen `ammo` and `clux`. The small changes and two repetitions per save warrant caution. All 128 candidate runs exited successfully and matched the CB-off checksum for the same host and save. The reference checksums differed between hosts.

### Patch 3 interleaved comparison

The cleanup at `76bd1b0` removed the compact, T1 and output variants. Patch 3 added Stage 0 wire hints in `8e3dd3c` and refined the bounds check in `096d5ee` and `53f8880`. One comparison checked both fields. Stage 1 still prefetched them after confirming the behavior type.

At `a03eb29`, the runner interleaved each candidate with a full NTA control using `FA_CB_OPT=2 FA_CB_EARLY=0 FA_CB_PREFETCHW=0 FA_CB_BATCH=64` and `16/10/4`. Each CPU and save had 14 control runs. The table gives equal weight to the four per-save percentage changes in `results_a03eb29.md`, each measured against neighboring controls. The mode 2 defaults at that commit corresponded to **Both, 64, 16/10/4** on these hosts.

| CPU | Hints | Batch | D1/D2/D3 | Δ UPS | Δ ms/tick | Δ CB time | Δ entity time | Δ cycles | Δ L1 loads |
| --- | --- | ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Ryzen | State only | 64 | 16/10/4 | -0.35% | +0.35% | -0.70% | +0.07% | -0.13% | +0.08% |
| Ryzen | Early only | 64 | 16/10/4 | -1.11% | +1.13% | +4.96% | +0.57% | +1.83% | +0.38% |
| Ryzen | Both | 64 | 16/10/4 | -0.73% | +0.74% | +5.34% | +0.06% | +1.65% | +0.33% |
| Ryzen | Both | 64 | 16/10/6 | -1.06% | +1.10% | +5.95% | +0.51% | +2.06% | +0.32% |
| Ryzen | Both | 64 | 20/12/6 | -0.54% | +0.54% | +5.24% | -0.23% | +1.73% | +0.37% |
| Ryzen | Both | 128 | 16/10/4 | -0.92% | +0.93% | +5.05% | +0.29% | +1.91% | +0.39% |
| Intel | State only | 64 | 16/10/4 | +0.16% | -0.16% | -0.66% | -0.17% | -0.35% | -0.07% |
| Intel | Early only | 64 | 16/10/4 | -0.33% | +0.33% | +1.43% | +0.16% | +0.59% | +0.57% |
| Intel | Both | 64 | 16/10/4 | -0.03% | +0.03% | +0.93% | -0.15% | +0.26% | +0.52% |
| Intel | Both | 64 | 16/10/6 | -0.05% | +0.05% | +1.11% | -0.22% | +0.37% | +0.64% |
| Intel | Both | 64 | 20/12/6 | -0.26% | +0.26% | +3.14% | -0.25% | +1.12% | +0.52% |
| Intel | Both | 128 | 16/10/4 | +0.01% | -0.01% | +1.01% | -0.30% | +0.37% | +0.74% |

- **Early hints alone** reduced UPS in all 16 repetitions. Across the five configurations with early hints, CB time and cycles rose in all 40 per-save comparisons. L1 data loads rose in 38. At `16/10/4`, Stage 1 repeated the predicted wire hints six items later on matching behaviors. The counters cover the whole run. Isolating the cost of those repeats would require a variant that skips only the hints already issued for confirmed matches.
- **State writes alone** gave the highest mean UPS on Intel. The control led on Ryzen. Compared with state writes alone, enabling early hints at batch 64 and `16/10/4` worsened the control-relative CB time by 6.04 percentage points on Ryzen and 1.60 on Intel. The corresponding UPS changes were -0.38 and -0.19 percentage points.
- **Longer distances and larger batches** yielded no consistent recovery. Batch 128 ran only at `16/10/4` with both hints. The report leaves batch 128 at `16/10/6` and `20/12/6` untested.

The report's direct comparison of `both_d4` with `pw_only` uses raw means. On Ryzen `ammo`, that gives +1.41% UPS, but the neighboring controls rose from about 102.7 to 104.6 UPS between those runs. Against their own controls, the two candidates lost 1.28% and 0.84% respectively. The table uses the interleaved comparison throughout.

All 96 candidate runs exited successfully and matched their host and save's CB-off checksum. Reference checksums differed between hosts. First-repetition logs confirmed all seven configurations on each save and CPU, including the requested batch, distances, `cbw` and `cbearly`. Both hosts reported the same Factorio build ID and wire and state offsets as in Patch 2.

---

## Scout hardware waits and keep-alive hints (2026-12-22)

Both servers built commit `59da52e` natively. Each of four configurations ran three shuffled 2,000-tick repetitions on all six saves per server. The values are median whole-tick ms/tick with the minimum and maximum in brackets. All enabled Scout configurations used a fixed lead of 1024 KiB on Ryzen and 1600 KiB on Intel. The two options were tested separately.

All runs used the host's `pgsp_v2_all_<save>.bin` with `FA_STATS=1 FA_HUGE_TEXT=2 FA_PGSP_TIGHT=0 FA_SCOUT_AUTO=0 FA_SCOUT_PIPE=0 FA_FB_BUDGET=0 FA_SCOUT_MGR=0`. The enabled Scout configurations used `FA_SCOUT=1 FA_SCOUT_THREADS=1 FA_SCOUT_CHILDREN=1`. The wait and keep-alive configurations set `FA_SCOUT_WAIT=1` and `FA_KEEPALIVE=1`, respectively. The two Space Exploration saves used Factorio 1.1.110 with `FA_CB_OPT=0`, and the other saves used Factorio 2.1.28 with `FA_CB_OPT=2`.

| CPU | Save | Scout off | Scout | Scout + wait | Scout + keep-alive |
| --- | --- | ---: | ---: | ---: | ---: |
| Ryzen 5 5500 | `ammo` | 9.171 [9.130–9.250] | 9.130 [9.066–9.138] | 9.136 [9.133–9.142] | 9.088 [9.079–9.142] |
| Ryzen 5 5500 | `clux` | 15.382 [15.352–15.487] | 14.924 [14.917–14.986] | 14.966 [14.940–15.040] | 14.829 [14.825–14.907] |
| Ryzen 5 5500 | `prom` | 23.590 [23.552–23.617] | 22.887 [22.734–22.895] | 22.832 [22.804–22.898] | 22.757 [22.731–22.952] |
| Ryzen 5 5500 | `abucnasty` | 10.357 [10.326–10.369] | 10.309 [10.236–10.348] | 10.347 [10.278–10.392] | 10.352 [10.331–10.371] |
| Ryzen 5 5500 | `fse` | 7.034 [7.023–7.044] | 7.219 [7.211–7.300] | 7.286 [7.280–7.314] | 7.225 [7.216–7.276] |
| Ryzen 5 5500 | `fse_latest` | 9.570 [9.551–9.609] | 9.558 [9.523–9.699] | 9.557 [9.556–9.649] | 9.582 [9.543–9.729] |
| i7-12700KF | `ammo` | 6.061 [6.037–6.065] | 6.370 [6.344–6.377] | 6.349 [6.341–6.361] | 6.351 [6.343–6.364] |
| i7-12700KF | `clux` | 9.962 [9.959–9.972] | 10.122 [10.118–10.165] | 10.126 [10.098–10.139] | 10.153 [10.145–10.176] |
| i7-12700KF | `prom` | 15.570 [15.569–15.585] | 15.687 [15.669–15.691] | 15.686 [15.671–15.697] | 15.688 [15.664–15.689] |
| i7-12700KF | `abucnasty` | 7.058 [7.048–7.061] | 7.272 [7.270–7.284] | 7.269 [7.264–7.278] | 7.274 [7.270–7.282] |
| i7-12700KF | `fse` | 4.001 [3.975–4.005] | 4.265 [4.243–4.286] | 4.276 [4.264–4.287] | 4.255 [4.242–4.284] |
| i7-12700KF | `fse_latest` | 5.521 [5.515–5.524] | 5.970 [5.947–5.976] | 5.940 [5.877–5.975] | 5.967 [5.960–5.994] |

Against ordinary Scout, Ryzen keep-alive improved the `clux` median by 0.64% UPS and was faster in all three repetitions. Ryzen `ammo` and `prom` medians improved by 0.46% and 0.57%, respectively, but keep-alive won only one of three matched repetitions on each. No other candidate showed a consistent gain across saves. Intel Scout off remained faster than all three enabled configurations on every save. These are short-screen results, not long-run validation.

All 144 runs completed with exactly 2,000 entity-update samples, matching checksums across configurations and hosts, and all profile arenas reported completed. The runner verified 10 free 1 GiB pages on Ryzen and 18 on Intel before and after each run. All wait runs reported nonzero `mwaitx` (Ryzen) or `umwait` (Intel) instruction counts. All keep-alive runs reported active hints. The runner checked Factorio version but did not independently verify binary build IDs or per-symbol replay coverage in this round. Full logs and incremental JSON results are in `~/tmp/falloc-59da52e` on Ryzen and `~/benchmarking/falloc-59da52e` on Intel.

---

## Packed PGSP arenas and Scout fill-buffer budgets (2026-12-22)

Both servers built commit `dd64fe2` with `-march=native`. Each configuration ran three times for 2,000 ticks on each save and CPU. The order was shuffled with seed 42017 within each save and repetition. Each run used the host's `pgsp_v2_all_<save>.bin` profile, `FA_STATS=1`, Factorio 2.1.28, and `--benchmark-verbose entityUpdate`. The two experiments used separate configurations. The table cells show median whole-tick ms/tick followed by the minimum and maximum.

The packing comparison used PGSP replay with Scout, CB optimization, huge text, and Scout budgeting disabled. The columns vary `FA_PGSP_TIGHT`.

| CPU | Save | 0 | 16 | 32 |
| --- | --- | ---: | ---: | ---: |
| Ryzen 5 5500 | `clux` | 15.504 [15.503–15.610] | 15.545 [15.542–15.677] | 15.620 [15.522–15.631] |
| Ryzen 5 5500 | `prom` | 23.784 [23.780–23.806] | 23.839 [23.826–23.851] | 23.799 [23.793–23.827] |
| i7-12700KF | `clux` | 10.100 [10.099–10.112] | 10.118 [10.113–10.142] | 10.119 [10.108–10.121] |
| i7-12700KF | `prom` | 15.746 [15.732–15.754] | 15.752 [15.747–15.761] | 15.744 [15.739–15.754] |

Neither stride produced a repeatable improvement. Both hosts packed ten `prom` arenas at 16 and nine at 32, and six `clux` arenas at 16 and five at 32. Every packed arena reported zero skipped placements.

The Scout comparison used ordinary PGSP replay, `FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_SCOUT_PIPE=0 FA_SCOUT_AUTO=0`, one Scout thread and no Scout manager. The enabled configurations used a fixed lead of 1024 KiB on Ryzen and 1600 KiB on Intel. The columns vary `FA_FB_BUDGET`, with Scout disabled as an additional reference.

| CPU | Save | Scout off | Uncapped (0) | Adaptive (1) | Fixed (2) |
| --- | --- | ---: | ---: | ---: | ---: |
| Ryzen 5 5500 | `clux` | 15.436 [15.383–15.463] | 14.962 [14.927–14.976] | 15.146 [15.115–15.170] | 15.159 [15.114–15.181] |
| Ryzen 5 5500 | `prom` | 23.569 [23.563–23.591] | 22.918 [22.873–22.956] | 23.116 [23.098–23.202] | 23.120 [23.061–23.305] |
| i7-12700KF | `clux` | 9.971 [9.968–9.976] | 10.162 [10.116–10.165] | 10.080 [10.079–10.086] | 10.062 [10.055–10.077] |
| i7-12700KF | `prom` | 15.559 [15.543–15.602] | 15.687 [15.678–15.702] | 15.629 [15.616–15.630] | 15.631 [15.594–15.647] |

On Ryzen, both budgets lost to uncapped Scout in every repetition on both saves. On Intel, both budgets beat uncapped Scout in every repetition, but Scout off remained faster in every repetition. The adaptive startup probe chose a knee of 24 on Ryzen and 16 on Intel in all six runs per host. Its estimated window was 18 and 9 respectively, with a burst of 3. These probe results are estimates rather than direct occupancy measurements.

All 84 runs had 2,000 entity-update samples and matching checksums across configurations and hosts, `3654526172` for `clux` and `2271139033` for `prom`. Replay completed 113/113 arenas for `clux` on both hosts and 137/137 on Ryzen or 138/138 on Intel for `prom`. Free 1 GiB HugeTLB pages returned to 10 on Ryzen and 18 on Intel after each run. Full logs and the runner are in `~/tmp/falloc-dd64fe2-bench` on Ryzen and `/home/rsttls/benchmarking/falloc-dd64fe2-bench` on Intel.

These initial results do not establish a promising packing or Scout-budget win, so no full-stack packing follow-up or 10k→36k validation was run. Both options remain opt-in.

---

## Automatic, disabled, and fixed-lead Scout (2026-12-22)

Each host built allocator commit `578f828` with `-march=native`. All configurations kept `FA_SCOUT_PIPE=0`, `FA_STATS=1`, `FA_HUGE_TEXT=2`, and the host's existing `pgsp_v2_all_<save>.bin`. The unmodded saves ran on Factorio 2.1.28 with `FA_CB_OPT=2`. The two Space Exploration saves ran on Factorio 1.1.110 with `FA_CB_OPT=0`.

| Configuration | Settings |
| --- | --- |
| Auto | `FA_SCOUT=1 FA_SCOUT_AUTO=1 FA_SCOUT_LEAD_KB=0` |
| Disabled | `FA_SCOUT=0 FA_SCOUT_AUTO=0 FA_SCOUT_LEAD_KB=0` |
| Fixed L3/16 | `FA_SCOUT=1 FA_SCOUT_AUTO=0` with `FA_SCOUT_LEAD_KB=1024` on Ryzen or `1600` on Intel |

Each of the three configurations ran twice per save and CPU in a fresh process for exactly 1,000 ticks. The order rotated by save and reversed for the second repeat. The fixed lead was L3/16 on every save. The table shows both whole-tick means in ms/tick, in repeat order. UPS change equals `100 × (mean disabled / mean candidate − 1)`.

| CPU | Save | Disabled | Auto | Fixed L3/16 | Auto UPS | Fixed UPS |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Ryzen 5 5500 | `ammo` | 9.268 / 9.215 | 9.166 / 9.224 | 9.158 / 9.190 | +0.51% | +0.74% |
| Ryzen 5 5500 | `clux` | 15.515 / 15.411 | 14.917 / 14.991 | 14.920 / 14.912 | +3.40% | +3.67% |
| Ryzen 5 5500 | `abucnasty` | 10.495 / 10.483 | 10.467 / 10.448 | 10.410 / 10.398 | +0.30% | +0.82% |
| Ryzen 5 5500 | `prom` | 23.523 / 23.579 | 22.920 / 22.803 | 22.853 / 23.009 | +3.02% | +2.70% |
| Ryzen 5 5500 | `fse` | 7.070 / 7.097 | 7.285 / 7.317 | 7.346 / 7.315 | −2.98% | −3.37% |
| Ryzen 5 5500 | `fse_latest` | 9.467 / 9.471 | 9.504 / 9.455 | 9.465 / 9.380 | −0.11% | +0.49% |
| i7-12700KF | `ammo` | 6.120 / 6.128 | 6.135 / 6.149 | 6.394 / 6.398 | −0.29% | −4.25% |
| i7-12700KF | `clux` | 10.013 / 10.009 | 10.138 / 10.193 | 10.183 / 10.167 | −1.52% | −1.61% |
| i7-12700KF | `abucnasty` | 7.122 / 7.124 | 7.159 / 7.295 | 7.362 / 7.316 | −1.44% | −2.94% |
| i7-12700KF | `prom` | 15.601 / 15.606 | 15.728 / 15.742 | 15.759 / 15.741 | −0.84% | −0.93% |
| i7-12700KF | `fse` | 4.003 / 4.015 | 4.072 / 4.069 | 4.320 / 4.313 | −1.51% | −7.12% |
| i7-12700KF | `fse_latest` | 5.470 / 5.429 | 5.548 / 5.537 | 5.842 / 5.844 | −1.68% | −6.73% |

**Ryzen 5 5500.** Scout helped most on `clux` and `prom`. Fixed L3/16 improved `clux` UPS by 3.67%, and auto improved `prom` by 3.02%. Both Scout settings beat disabled on both repeats for these saves and cut mean `entityUpdate` time by 3.38% to 4.34%. On `fse`, disabled won both repeats. Across all six saves, the equal-weight geometric mean UPS change was +0.67% for auto and +0.82% for fixed.

**Core i7-12700KF.** Disabled beat both Scout settings on both repeats of all six saves. Auto lost 0.29% to 1.68% UPS and finished at the off arm in seven of its 12 runs. Fixed L3/16 lost 0.93% to 7.12%, with the largest losses on `fse` and `fse_latest`. The geometric mean UPS change was −1.21% for auto and −3.96% for fixed.

Mean `entityUpdate` time in ms/tick across the two repeats. The auto column at right shows the final arm in repeat order.

| CPU | Save | Disabled | Auto | Fixed L3/16 | Auto final arms |
| --- | --- | ---: | ---: | ---: | --- |
| Ryzen 5 5500 | `ammo` | 4.219 | 4.257 | 4.239 | L3/16 / L3/8 |
| Ryzen 5 5500 | `clux` | 9.600 | 9.207 | 9.183 | L3/16 / L3/16 |
| Ryzen 5 5500 | `abucnasty` | 4.712 | 4.738 | 4.702 | L3/32 / L3/32 |
| Ryzen 5 5500 | `prom` | 14.601 | 14.023 | 14.108 | L3/16 / L3/16 |
| Ryzen 5 5500 | `fse` | 3.570 | 3.635 | 3.640 | L3/8 / L3/16 |
| Ryzen 5 5500 | `fse_latest` | 5.050 | 5.048 | 4.916 | off / off |
| i7-12700KF | `ammo` | 2.680 | 2.700 | 2.832 | off / off |
| i7-12700KF | `clux` | 6.264 | 6.350 | 6.364 | L3/16 / L3/16 |
| i7-12700KF | `abucnasty` | 2.938 | 2.998 | 3.086 | off / L3/32 |
| i7-12700KF | `prom` | 9.642 | 9.748 | 9.760 | L3/16 / L3/16 |
| i7-12700KF | `fse` | 2.056 | 2.078 | 2.126 | off / off |
| i7-12700KF | `fse_latest` | 2.865 | 2.903 | 2.998 | off / off |

All 72 runs had 1,000 `entityUpdate` samples, the expected Factorio build and checksum for the save, and full replay with the same arena counts as the previous lead-fix runs. Free 1 GiB HugeTLB pages returned to 10 on Ryzen and 18 on Intel after every run. Scout stats confirmed a matching lead in all 15 auto runs that finished on an active arm. All 24 manual runs reported the specified lead, including 18 that repinned. Disabled runs reported the Scout hook inactive.

---

## Rotating PGSP samples on `ammo` (2026-12-22)

Factorio 2.1.28, `mrx8024-8M-ammo_no_mods.zip`, native allocator build `2bab9ae`. Each host recorded one fixed and one rotating profile over ticks 50–1050 (101 samples each, `FA_PGSP_EXT=1 FA_PGSP_CHUNK=1`). Only `FA_PGSP_ROTATE` changed. Each replay ran in a fresh process for 2,000 ticks with `FA_STATS=1`. The table shows median ms/tick [min–max] across three pairs, with UPS change calculated from the two medians.

| Host | Replay | Fixed | Rotating | UPS change |
| --- | --- | ---: | ---: | ---: |
| Ryzen 5 5500 | PGSP only | 9.419 [9.391–9.444] | 9.412 [9.379–9.412] | +0.07% |
| i7-12700KF | PGSP only | 6.144 [6.143–6.153] | 6.156 [6.153–6.161] | −0.19% |
| Ryzen 5 5500 | Full | 9.109 [9.097–9.112] | 9.136 [9.084–9.148] | −0.30% |
| i7-12700KF | Full | 6.070 [6.067–6.080] | 6.066 [6.059–6.071] | +0.07% |

The full configuration adds `FA_HUGE_TEXT=2 FA_SCOUT=1 FA_SCOUT_AUTO=1 FA_CB_OPT=2`. We tested both orders on each CPU. Scout selected L3/8 or L3/16 on Ryzen and switched off on Intel. A symbol lookup overlapped the first two Intel full-configuration pairs, so we excluded and repeated both. Every replay completed all 101 fixed or 103 rotating arenas. Checksums matched across CPUs and configurations (1,200-tick recordings `560222889`, 2,000-tick replays `1939363485`). Free 1 GiB pages returned to 10 on Ryzen and 18 on Intel after each run.

We used [the coverage tool](PGSP.md#checking-sampling-coverage) to compare both profiles against a third recording that sampled every tick from 1051 through 1151. On each CPU, 66 of 104 later arenas matched by allocation site, slot size and ordinal count. They accounted for about 79% of later-active ordinals. The comparison assumes stable allocation order across recordings.

| CPU | Later-active ordinals compared | Cold with fixed sampling | Cold with rotation |
| --- | ---: | ---: | ---: |
| Ryzen 5 5500 | 305,299 | 4,357 (1.43%) | 6,277 (2.06%) |
| i7-12700KF | 305,847 | 4,677 (1.53%) | 6,598 (2.16%) |

The largest increases came from the `TransportBelt` and `Inserter` loader arenas. Rotation missed 1,486 additional belt ordinals on each CPU and 1,082–1,083 additional inserter ordinals. Other arenas offset some of that loss.

**Keep fixed sampling as the default.** Rotation increased the share of later-active ordinals classified cold on this save. The small timing differences changed direction between CPUs and configurations. These runs do not establish a general UPS gain.

---

## Scout child prefetch pipeline and lead preservation (2026-12-22)

Each configuration ran twice per save and CPU in fresh Factorio processes, with 1,000 ticks per run and `--benchmark-verbose entityUpdate`. The four unmodded saves used Factorio 2.1.28 and `FA_CB_OPT=2`. The two Space Exploration saves used Factorio 1.1.110. Both phases used the host's existing `pgsp_v2_all_<save>.bin` with `FA_STATS=1 FA_HUGE_TEXT=2 FA_SCOUT=1 FA_SCOUT_AUTO=1`.

### Interleaved pipeline comparison

The native allocator build at `d54ded3` compared mode 0 (existing Scout), mode 1 (delay child reads by eight entities), and mode 2 (also reduce hints to selected body lines and first-hop children). The mode order rotated by save and reversed for the second repeat. Each cell reports the two whole-tick means in ms/tick, in repeat order. UPS change equals `100 × (mean mode 0 / mean candidate − 1)`.

| CPU | Save | Mode 0 | Mode 1 | Mode 2 | Mode 1 UPS | Mode 2 UPS |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Ryzen 5 5500 | `ammo` | 9.197 / 9.206 | 9.171 / 9.192 | 9.256 / 9.330 | +0.22% | −0.98% |
| Ryzen 5 5500 | `clux` | 14.970 / 14.947 | 14.996 / 15.015 | 15.327 / 15.370 | −0.31% | −2.54% |
| Ryzen 5 5500 | `abucnasty` | 10.484 / 10.475 | 10.448 / 10.451 | 10.508 / 10.493 | +0.29% | −0.20% |
| Ryzen 5 5500 | `prom` | 23.020 / 22.855 | 22.811 / 23.183 | 23.343 / 23.310 | −0.26% | −1.67% |
| Ryzen 5 5500 | `fse` | 7.288 / 7.231 | 7.293 / 7.353 | 7.155 / 7.328 | −0.87% | +0.25% |
| Ryzen 5 5500 | `fse_latest` | 9.465 / 9.405 | 9.438 / 9.527 | 9.497 / 9.488 | −0.50% | −0.61% |
| i7-12700KF | `ammo` | 6.153 / 6.140 | 6.141 / 6.147 | 6.142 / 6.154 | +0.04% | −0.02% |
| i7-12700KF | `clux` | 10.196 / 10.171 | 10.228 / 10.218 | 10.186 / 10.182 | −0.39% | ≈0% |
| i7-12700KF | `abucnasty` | 7.158 / 7.167 | 7.152 / 7.164 | 7.144 / 7.294 | +0.06% | −0.78% |
| i7-12700KF | `prom` | 15.717 / 15.703 | 15.756 / 15.766 | 15.809 / 15.748 | −0.32% | −0.43% |
| i7-12700KF | `fse` | 4.060 / 4.061 | 4.068 / 4.077 | 4.096 / 4.079 | −0.29% | −0.66% |
| i7-12700KF | `fse_latest` | 5.504 / 5.529 | 5.523 / 5.521 | 5.512 / 5.497 | −0.10% | +0.22% |

Keep `FA_SCOUT_PIPE=0` as the default. Mode 1 had mixed results on both hosts, and the largest mode 2 losses were on Ryzen. Sparse hints raised mean `entityUpdate` from 9.219 to 9.566 ms on `clux` and from 14.102 to 14.464 ms on `prom`. Intel selected `off` in 23 of 36 runs, including all repeats on `ammo`, `fse`, and `fse_latest`. Those runs exercised the chosen pipeline during tuning, then paused it for the rest of the measurement.

The reported lead disagreed with the winning active arm in 16 Ryzen and two Intel runs. All 18 had repinned. For example, both Ryzen `ammo` baselines ended at 1,024 KiB under a reported L3/8 arm, which calls for 2,048 KiB on that CPU. These timings describe the tested settings with automatic tuning and the repin bug present.

### Follow-up on the lead fix

The later native build at `578f828` ran mode 0 only. These repeats were collected after the interleaved comparison and provide a correctness check for repinning. The UPS columns compare with the earlier mode 0 means and include changes in run conditions and tuner choices. For example, the two Ryzen `fse` repeats picked different arms and differed by 0.320 ms/tick.

| Save | Ryzen ms/tick | Ryzen final arm and lead | Ryzen UPS | Intel ms/tick | Intel final arm and lead | Intel UPS |
| --- | ---: | --- | ---: | ---: | --- | ---: |
| `ammo` | 9.186 / 9.178 | L3/8 (2,048 KiB) both | +0.21% | 6.161 / 6.135 | off both | −0.02% |
| `clux` | 15.051 / 15.119 | L3/16 (1,024 KiB) both | −0.84% | 10.201 / 10.219 | L3/16 (1,600 KiB) both | −0.26% |
| `abucnasty` | 10.440 / 10.399 | L3/32 (512 KiB) both | +0.58% | 7.164 / 7.148 | off both | +0.09% |
| `prom` | 22.848 / 23.014 | L3/16 (1,024 KiB) both | +0.03% | 15.763 / 15.755 | L3/16 (1,600 KiB) both | −0.31% |
| `fse` | 7.308 / 6.988 | L3/8 (2,048 KiB) / off | +1.56% | 4.061 / 4.076 | off both | −0.20% |
| `fse_latest` | 9.404 / 9.456 | L3/8 (2,048 KiB) / off | +0.05% | 5.499 / 5.501 | off both | +0.30% |

All 14 active-arm follow-up runs ended with the expected lead. Thirteen of those runs repinned. Both hosts completed all 48 runs with 1,000 recorded ticks and full PGSP replay in each run. Free 1 GiB HugeTLB pages returned to 10 on Ryzen and 18 on Intel after every run. Checksums matched by save across both phases and hosts. In table order they were `946855692`, `3977785850`, `1434922569`, `2076321789`, `1055561346`, and `3739303435`. Intel's Scout tests passed in modes 0–2 on both snapshots under GCC and GCC UBSan. On each snapshot, the static C++ test passed with glibc, the test allocator, and the release allocator. The test allocator skipped the arena check when it encountered an `operator new` epilogue it could not unwrap.

Prioritize a fixed-policy Scout comparison on the lead-fixed build. Compare automatic mode 0 with Scout disabled and mode 0 at a fixed lead. Use L3/16 for `clux` and `prom`, where both hosts chose it in every follow-up and `entityUpdate` accounted for about 62% of each tick. The Intel off-arm saves and the split Ryzen Space Exploration repeats give the same comparison a check on tuner overhead and inconsistent choices. Interleave two fresh 1,000-tick repeats per save and configuration, and score whole-tick UPS alongside `entityUpdate`.

---

## Wave 2 Final Dual-Server Validation (`3×2000`, Shuffled, 100% Checksum Match)

All 6 saves were benchmarked on **two distinct CPU architectures** with `libfactorio_alloc.so` built at `95bf0d7` (`FA_PGSP_REPLAY=pgsp_v2_all_<save>.bin FA_SCOUT=1 FA_SCOUT_AUTO=1 FA_HUGE_TEXT=2`, plus `FA_CB_OPT=2` on `2.1.28`), zero HugeTLB leaks, and 100% identical simulation checksums:
- **AMD Ryzen 5 5500** (`192.168.1.130`: Zen 3 6C/12T, 16 MiB L3, 15 GiB RAM, `10 × 1 GiB` HugeTLB, Fedora 45)
- **Intel i7-12700KF** (8P+4E / 1280 KiB L2, 25 MiB L3, 125 GiB RAM, `18 × 1 GiB` HugeTLB, Ubuntu 24.04 / gcc 13.3.0)

### AMD Ryzen 5 5500 (`bench_w2_final_3x2000_130.json`, `hp 10→10`)

| Save | Ver | `base` (ms) | `v2_all` (`hs=0`) | `v2_all_hs1` (`hs=1`) | `v2_all` vs `base` | `hs1` vs `v2` | Auto Arm |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`ammo`** | 2.1.28 | `9.967` | **`9.132`** | `9.148` | **`+9.15%`** | `-0.17%` | `L3/16` |
| **`clux`** | 2.1.28 | `16.270` | **`14.892`** | `15.039` | **`+9.26%`** | `-0.98%` | `L3/16` |
| **`prom`** | 2.1.28 | `25.105` | **`22.814`** | `22.882` | **`+10.04%`** | `-0.30%` | `L3/16` |
| **`abucnasty`** | 2.1.28 | `11.456` | **`10.368`** | `10.368` | **`+10.49%`** | `+0.00%` | `L3/32` |
| **`fse`** | 1.1.110 | `7.618` | **`7.227`** | `7.231` | **`+5.42%`** | `-0.06%` | `L3/16` |
| **`fse_latest`** | 1.1.110 | `10.268` | `9.635` | **`9.572`** | **`+6.57%`** | `+0.65%` | `L3/8` |

### Intel i7-12700KF (`bench_w2_final_3x2000_12700kf.json`, `hp 18→18`)

| Save | Ver | `base` (ms) | `v2_all` (`hs=0`) | `v2_all_hs1` (`hs=1`) | `v2_all` vs `base` | `hs1` vs `v2` | Auto Arm |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **`ammo`** | 2.1.28 | `7.074` | `6.541` | **`6.533`** | **`+8.15%`** | `+0.11%` | `off` |
| **`clux`** | 2.1.28 | `10.909` | **`10.352`** | `10.402` | **`+5.38%`** | `-0.48%` | `L3/8` |
| **`prom`** | 2.1.28 | `16.935` | **`15.968`** | `15.981` | **`+6.06%`** | `-0.08%` | `L3/16` |
| **`abucnasty`** | 2.1.28 | `8.182` | `7.549` | **`7.539`** | **`+8.39%`** | `+0.13%` | `off` |
| **`fse`** | 1.1.110 | `4.615` | **`4.421`** | `4.434` | **`+4.40%`** | `-0.29%` | `off` |
| **`fse_latest`** | 1.1.110 | `6.097` | **`5.781`** | `5.791` | **`+5.47%`** | `-0.17%` | `off` |

*Key findings from Wave 2 dual-server validation:*
- **12/12 saves positive vs `base` on both CPUs** (`+5.42%` to `+10.49%` on Ryzen 5 5500; `+4.40%` to `+8.39%` on Intel i7-12700KF).
- **`FA_SCOUT_AUTO=1` solved the i7-12700KF `1.1` regression** by turning Scout `off` where PGSP+CB already saturated DRAM/L3 (`fse`: `-2.83%` → **`+4.40%`**; `fse_latest`: `-1.34%` → **`+5.47%`**; `ammo`: `+4.97%` → **`+8.15%`**; `abucnasty`: `+6.94%` → **`+8.39%`**), while keeping Scout active at `L3/8`–`L3/32` where it genuinely helps (`clux`, `prom`, and all 6 saves on Ryzen 5 5500).
- **`FA_PGSP_HOT_SLICE=0` and `FA_SURF_SHARD=0` remain opt-in defaults:** `hs1` (gap-free 2-zone packing) was mixed across `3×2000` (`-0.06%` to `-0.98%` on 4/6 saves on both CPUs), and `FA_SURF_SHARD=1` was mixed in `2×1500` prototyping (`+0.09%` to `+0.56%` on Ryzen 5 5500, `-0.03%` to `-0.77%` on 4/6 saves on i7-12700KF).

### Wave 2 Auto-PGSP Live E2E (historical, feature removed)
- **Factorio `2.1.28` (`ammo`):** Miss → recorded 101 arenas (`46 MiB`, `mrx8024-8M-ammo_no_mods_8e96f86f.pgsp`) → Hit replayed `101/101` arenas. Verified coexistence with `FA_SCOUT=1 FA_CB_OPT=1` (identical checksum `173358409`).
- **Factorio `1.1.110 SE` (`fse`):** Confirmed `enm:m2(v11),...,cat=0xc8/0xd0(s=0x40,v=0x10/0x18)` and `mapload:on`. Miss → recorded 93 arenas (`25 MiB`, `fse_00b0d000.pgsp`) → Hit replayed `93/93` arenas.
- **Factorio `2.0.77` (`test20.zip`):** `Map::loadData` hook installed cleanly alongside all decoders (`mapload:on`).

---

## Round 6: Extended Prefetching & PGSP Ablation (`ENM` / `FFM` / `TLM` / Dual-Scout)

All Round 6 server benchmarks were run sequentially on `rsttls@192.168.1.130` (Ryzen 5 5500, 6C/12T, 16 MiB L3, `6 × 1 GiB` HugeTLB) with `free_hugepages == 6` verified before and after every run and 100% identical simulation checksums.

### Factorio 1.1.110 Space Exploration (1,000 ticks, 2 reps shuffled, `ck=2476048929`)

Both saves fit comfortably inside the `6 × 1 GiB` HugeTLB pool (`fse`: `4,254 MiB`, `fse_latest`: `4,969 MiB`):

| Config | `fse.zip` (ms) | vs `base` / vs `r5` | `fse_latest.zip` (ms) | vs `base` / vs `r5` |
| :--- | :---: | :---: | :---: | :---: |
| `base` (default, no hooks) | `10.008` | — | `12.895` | — |
| `univ_r5` (`pgsp_univ11_v3` + `FA_SCOUT=1`) | `7.353` | `+36.11%` / — | `9.544` | `+35.10%` / — |
| **`r6_pgsp`** (`FA_PGSP_EXT=1` + `FA_SCOUT=1`) | `7.303` | `+37.04%` / **`+0.68%`** | **`9.492`** | **`+35.84%`** / **`+0.55%`** |
| `r6_mgr1` (`r6_pgsp` + `FA_SCOUT_MGR=1`) | `7.321` | `+36.70%` / `+0.43%` | `9.538` | `+35.19%` / `+0.07%` |
| **`r6_s2`** (`r6_pgsp` + `FA_SCOUT_THREADS=2`) | **`7.274`** | **`+37.59%`** / **`+1.09%`** | `9.554` | `+34.96%` / `-0.10%` |
| `r6_s2_mgr1` (`r6_pgsp` + `THR=2 MGR=1`) | `7.304` | `+37.00%` / `+0.66%` | `9.547` | `+35.06%` / `-0.03%` |

*(On Factorio 1.1.110 SE, disassembly of `ElectricNetworkManager::update` at `0x92ba20` confirmed the decoded `_Rb_tree` at `0x160/0x170` is the `AccumulatorGroupManager` tree, while the bulk energy-source loop resides in `ElectricNetwork::update`.)*

### Factorio 2.1.28 Ablation (`abucnasty` & `prom`, 2,000 ticks, 2 reps shuffled, `ck=4281504388`)

| Config | `abucnasty` (ms) | vs `base` | vs `r5` | vs `r6` | `prom` (ms) | vs `base` | vs `r5` | vs `r6` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `base` (default, no hooks) | `13.902` | — | `-25.30%` | `-24.64%` | `31.855` | — | `-28.27%` | `-27.32%` |
| **`univ_r5`** (`v3` + `CB=2` + `SCOUT=1`) | **`10.385`** | **`+33.87%`** | — | **`+0.89%`** | **`22.848`** | **`+39.42%`** | — | **`+1.33%`** |
| `r6_pgsp` (`FA_PGSP_EXT=1` + `CB=2` + `SCOUT=1`) | `10.477` | `+32.69%` | `-0.88%` | — | `23.151` | `+37.59%` | `-1.31%` | — |
| `r6_mgr1` (`+ FA_SCOUT_MGR=1`) | `10.503` | `+32.37%` | `-1.12%` | `-0.24%` | `23.092` | `+37.95%` | `-1.05%` | `+0.26%` |
| `r6_mgr3` (`+ FA_SCOUT_MGR=3`) | `10.512` | `+32.25%` | `-1.21%` | `-0.33%` | `23.129` | `+37.73%` | `-1.21%` | `+0.10%` |
| `r6_tl1` (`+ FA_TL_OPT=1 FA_TL_BATCH=1`) | `10.454` | `+32.98%` | `-0.66%` | `+0.22%` | `23.213` | `+37.23%` | `-1.57%` | `-0.27%` |
| `r6_tl1_b4` (`+ FA_TL_OPT=1 FA_TL_BATCH=4`) | `10.518` | `+32.17%` | `-1.27%` | `-0.39%` | `22.932` | `+38.91%` | `-0.37%` | `+0.95%` |
| `r6_tl2` (`+ FA_TL_OPT=2 FA_TL_BATCH=1`) | `10.511` | `+32.26%` | `-1.20%` | `-0.32%` | `23.142` | `+37.65%` | `-1.27%` | `+0.04%` |
| `r6_tl3_b4` (`+ FA_TL_OPT=3 FA_TL_BATCH=4`) | `10.422` | `+33.40%` | `-0.36%` | **`+0.53%`** | `22.938` | `+38.88%` | `-0.39%` | **`+0.93%`** |
| `r6_s2` (`+ FA_SCOUT_THREADS=2`) | `10.589` | `+31.29%` | `-1.93%` | `-1.05%` | `23.321` | `+36.59%` | `-2.03%` | `-0.73%` |
| `r6_s2_mgr3` (`+ THR=2 MGR=3`) | `10.700` | `+29.92%` | `-2.95%` | `-2.08%` | `23.341` | `+36.48%` | `-2.11%` | `-0.81%` |

### Factorio 2.1.28 Full 4-Save Validation (`FA_TL_OPT` on `univ_r5`, 2,000 ticks, 3 reps shuffled, `ck=4281504388`)

| Save | `base` (ms) | **`univ_r5`** (ms) | `r5_tl3_b4` (ms) | `r5_tl1_b4` (ms) |
| :--- | :---: | :---: | :---: | :---: |
| **`mrx8024-8M-ammo_no_mods.zip`** | `12.819` | **`9.224` (+38.98%)** | `9.245` (-0.23% vs `r5`) | `9.306` (-0.88% vs `r5`) |
| **`clux-5M-prom-106_no_mods.zip`** | `20.313` | **`15.011` (+35.32%)** | `15.016` (-0.03% vs `r5`) | `15.069` (-0.38% vs `r5`) |
| **`mrx8024-8M-prom_no_mods.zip`** | `31.611` | **`22.965` (+37.65%)** | `23.109` (-0.63% vs `r5`) | `23.137` (-0.74% vs `r5`) |
| **`dmb_abucnasty_2026_08_28_no_mods.zip`** | `13.923` | **`10.440` (+33.36%)** | `10.476` (-0.34% vs `r5`) | `10.564` (-1.17% vs `r5`) |

*Takeaways from Round 6:*
- **`FA_PGSP_EXT` defaults to `0` (opt-in):** On saves that fit completely in `1 GiB` HugeTLB pages (Factorio `1.1.110 SE`), `FA_PGSP_EXT=1` gained `+0.55%–+0.68%` over `univ_r5`. On `2.1.28` megabases that spill past `6 GiB` HugeTLB (`8.4–9.5 GiB` high-water), adding ENM/FFM Wave-0 arenas pushed hotter EOL/CBM slabs past the `1 GiB` HugeTLB boundary (`-0.88%` to `-1.31%`).
- **`FA_TL_OPT=3 FA_TL_BATCH=4` eliminated the old Round 3 `FA_TL_OPT=1` regression** (`+2.89%` slower on `transportLinesUpdate`), improving `+0.53%`–`+0.93%` over `r6_pgsp` and landing within `-0.03%` to `-0.63%` of `univ_r5` across all 4 megabases.
- **`FA_SCOUT_MGR` and `FA_SCOUT_THREADS=2` remain opt-in:** On the 6C/12T Ryzen 5 5500, dedicating a 2nd physical core to Scout 1 stole a worker core from Factorio's parallel `entityUpdate`/`transportLinesUpdate` pool (`-0.73%` to `-2.08%` on `2.1.28`), whereas on `1.1.110 SE` `fse.zip` it reached `7.274 ms` (`+1.09%` vs `r5`, `+37.59%` vs `base`).

### Round 6 Multi-Version & Dual-Scout Topology Verification
- **Factorio 2.0.77 (`test20.zip`, 200t, `ck=3841123232`):** All 5 decoders verified (`eol`, `cbm`, `tlm det=1`, `enm:m2`, `ffm pre=0`), PGSP record hooks `eol=1 cbm=1 tlm=1 enm=1 ffm=1`, replay with `tl=1(b=1,on=1)` and `scout=1(on=1,mgr=3,thr=2) cpu=5 cpu2=4`.
- **Factorio 2.1.28 (`mrx8024-8M-ammo_no_mods.zip`, 100t, `ck=3114357159`):** Decoded `enm:m1,fl=0x90,nl=0x28,sl=0x10,esg=0x38/0x40,mem=0x28/0x30(s=0x30)` and `ffm:fl=0x18,b=0x20/0x28,seg=0xa8,pre=1`; walked `mgr_runs=199 mgr_objs=12,170,427` (ENM + FFM).
  - `taskset -c 0`: `cpu=-1 cpu2=-1` (graceful 0-scout fallback)
  - `taskset -c 0,6` (SMT siblings): `cpu=-1 cpu2=-1` (refused sibling cleanly)
  - `taskset -c 0,1` (2 physical cores): `cpu=0 cpu2=-1` (graceful 1-scout fallback)
  - `taskset -c 0,1,2` (3 physical cores): `cpu=2 cpu2=1` (`ch2=883,489`, `mgr_objs=10,021,258`)

---

## Contributor Benchmarks: Ryzen 9 9950X3D & Intel i7-12700KF (`6d9b28d`)

*Contributed community results testing the earlier hardcoded PGSP build (`6d9b28d`, prior to universal `FA_SCOUT`) on Factorio 2.1.28 headless, `5,000` ticks, `3` rotated rounds, PGSP profiles recorded ticks `50–2050` stride `10`.*

### 1. Ryzen 9 9950X3D vs. Intel i7-12700KF (`mrx8024-8M-prom`)

| Config | 9950X3D CCD0 (96 MB L3, 8C) | 9950X3D CCD1 (32 MB L3, 7C) | i7-12700KF (25 MB L3, 8P) |
| :--- | :---: | :---: | :---: |
| `base (patch defaults)` | `12.205` (`-`) | `15.680` (`-`) | `16.816` (`-`) |
| `PGSP replay (children=1)` | `11.395` (`-6.6%`) | `14.546` (`-7.2%`) | `16.127` (`-4.1%`) |
| `PGSP replay (children=0)` | `11.716` (`-4.0%`) | `15.000` (`-4.3%`) | `16.339` (`-2.8%`) |
| `FA_CB_OPT=2` | `11.516` (`-5.6%`) | `15.303` (`-2.4%`) | `16.614` (`-1.2%`) |
| `FA_EOL_OPT=1 (mask 0x01)` | `12.182` (`-0.2% ~`) | `15.646` (`-0.2% ~`) | `16.713` (`-0.6% ~`) |
| `FA_EOL_OPT=1 FA_EOL_MASK=63` | `11.998` (`-1.7%`) | `15.194` (`-3.1%`) | `16.575` (`-1.4%`) |
| `FA_EOL_OPT=2` | `12.107` (`-0.8%`) | `15.636` (`-0.3% ~`) | `16.897` (`+0.5%`) |
| `FA_HUGE_TEXT=2` | `12.182` (`-0.2%`) | `15.696` (`+0.1% ~`) | `16.837` (`+0.1% ~`) |
| `r3_all_2k (HT2+CB2+EOL1+PGSP)` | `10.767` (`-11.8%`) | `13.928` (`-11.2%`) | `15.855` (`-5.7%`) |
| `r3_all_2k + FA_EOL_MASK=63` | `10.731` (`-12.1%`) | `13.785` (`-12.1%`) | `15.815` (`-6.0% *`) |
| **UPS gain, best vs base** | **+13.7%** | **+13.7%** | **+6.3%** |

*\* 12700KF mask 63 row comes from a separate 4-round run (`-0.3%` vs `r3_all_2k` there).*

**Per Category (`r3_all_2k + mask 63` vs `base`):**

| Metric | CCD0 | CCD1 |
| :--- | :---: | :---: |
| Inserter | `-14.6%` | `-13.5%` |
| AssemblingMachine | `-27.6%` | `-27.3%` |
| Lab | `-33.4%` | `-41.1%` |
| Furnace | `-8.4%` | `-6.7%` |
| Asteroid | `-14.5%` | `-25.5%` |
| Projectile | `-1.4%` | `-2.1%` |

### 2. i7-12700KF Detailed Breakdown (`6d9b28d` vs. `main` `22b329b`)

| Config | `mrx8024-8M-prom` | `clux-5M-prom-106` |
| :--- | :---: | :---: |
| `main (22b329b)` | `16.827` (`+0.1% ~`) | `10.899` (`+0.4%`) |
| `base (patch defaults, SYM=1)` | `16.816` (`-`) | `10.854` (`-`) |
| `FA_SYM=0` | `16.866` (`+0.3%`) | `10.895` (`+0.4%`) |
| `FA_SYM_CAT=1` | `16.863` (`+0.3%`) | `10.861` (`+0.1% ~`) |
| `FA_TIER=1` / `2` / `3` | `16.861` / `16.858` / `16.844` | `10.865` / `10.873` / `10.856` |
| `FA_HUGE_TEXT=1` / `2` | `16.842` / `16.837` | `10.846` / `10.849` |
| `FA_CB_OPT=1` / `2` / `3` | `16.642` / `16.614` / `16.738` | `10.739` / `10.687` / `10.825` |
| `FA_EOL_OPT=1 (mask 0x01)` | `16.713` (`-0.6% ~`) | `10.734` (`-1.1%`) |
| `FA_EOL_OPT=2` | `16.897` (`+0.5%`) | `10.899` (`+0.4%`) |
| `FA_EOL_OPT=1 FA_EOL_MASK=63` | `16.575` (`-1.4%`) | `10.612` (`-2.2%`) |
| `FA_TL_OPT=1` (old synchronous `n3`) | `16.884` (`+0.4%`) | `10.890` (`+0.3%`) |
| `PGSP replay (children=1)` / `(children=0)` | `16.127` / `16.339` | `10.381` / `10.498` |
| `PGSP replay + COLD_TIER=1` | `16.097` (`-4.3%`) | `10.352` (`-4.6%`) |
| `r3_all_2k` (`HT2+CB2+EOL1+PGSP`) | `15.855` (`-5.7%`) | `10.184` (`-6.2%`) |
| `r3_all_2k + mask 63` (4-round) | `15.815` | `10.122` (`+COLD_TIER`: `10.102`) |
| `mimalloc 3.7, 16 x 1 GiB` | `17.729` (`+5.4%`) | `11.447` (`+5.5%`) |

**Key Takeaways:**
- Simulation checksums identical for every config on both 9950X3D CCDs (`4088558632`) and i7-12700KF.
- On Zen 5 (9950X3D), the full configuration gains roughly **2×** as much as on i7-12700KF (**+13.7%** UPS on both CCD0 96 MB L3 and CCD1 32 MB L3 vs **+6.3%** / **+7.9%** vs `main` and **+12.1%** / **+13.3%** vs `mimalloc` on 12700KF).
- `FA_CB_OPT=2` shows the largest architecture delta: `-5.6%` on Zen 5 CCD0 vs `-1.2%` on Intel.
- `PGSP` delivers `-6.6%` to `-7.2%` on Zen 5 even with 96 MB V-Cache L3 (and `-4.1%` to `-4.4%` on Intel).
- `FA_EOL_MASK=63` beat the narrow default mask on every CPU, directly validating the shift to universal, all-list `FA_SCOUT`.

---

## Universal Architecture Benchmarks (Round 5 — Zero Hardcoded Offsets)

### Factorio 2.1.28 (2,000 ticks, 3 reps shuffled)

Compares default `base` (`factorio_alloc`, zero hooks), hardcoded Round 3 `r3_all` (`FA_EOL_OPT=1 FA_CB_OPT=2 FA_HUGE_TEXT=2` + `pgsp2r3_2k`), zero-profile universal `univ_nopgsp` (`FA_SCOUT=1 FA_CB_OPT=2 FA_HUGE_TEXT=2`), `univ_r3pgsp` (universal `FA_SCOUT=1` + `FA_CB_OPT=2` + `FA_HUGE_TEXT=2` + `pgsp2r3_2k`), and fully offset-free `univ_all_v3` (universal `FA_SCOUT=1` + `FA_CB_OPT=2` + `FA_HUGE_TEXT=2` + `pgsp_univ21_v3`).

| Save | `base` | `r3_all` (hardcoded) | `univ_nopgsp` | **`univ_r3pgsp`** | `univ_all_v3` (zero offsets) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`mrx8024-8M-ammo_no_mods.zip`** | `9.958 ms` | `9.105 ms` | `9.507 ms` (+4.75% vs `base`) | **`9.034 ms` (+0.78% vs `r3_all`)** | `9.191 ms` (-0.94% vs `r3_all`) |
| **`clux-5M-prom-106_no_mods.zip`** | `16.211 ms` | `15.314 ms` | `15.311 ms` (+5.87% vs `base`) | **`14.802 ms` (+3.46% vs `r3_all`)** | `14.900 ms` (+2.78% vs `r3_all`) |
| **`mrx8024-8M-prom_no_mods.zip`** | `25.123 ms` | `23.424 ms` | `23.710 ms` (+5.96% vs `base`) | **`22.835 ms` (+2.58% vs `r3_all`)** | `22.973 ms` (+1.96% vs `r3_all`) |
| **`dmb_abucnasty_2026_08_28_no_mods.zip`** | `11.422 ms` | `10.309 ms` | `10.783 ms` (+5.92% vs `base`) | **`10.250 ms` (+0.58% vs `r3_all`)** | `10.395 ms` (-0.83% vs `r3_all`) |

*Takeaway:* Universal `FA_SCOUT` + `FA_CB_OPT` (`univ_r3pgsp`) beats hardcoded `r3_all` on all 4 saves (`+0.58%` to `+3.46%`). Fully offset-free `univ_all_v3` also beats `r3_all` on `clux` (`+2.78%`) and `prom` (`+1.96%`), trails by only `0.83%–0.94%` on `ammo`/`abucnasty`, and works automatically on Factorio `1.1` and `2.0` where hardcoded `r3_all` does not activate.

### Factorio 1.1.110 Space Exploration (1,000 ticks, 3 reps shuffled)

| Save | `stock` (`glibc`) | `base` | `univ_nopgsp` (`FA_SCOUT=1`) | **`univ_all_v3` (zero offsets)** |
| :--- | :---: | :---: | :---: | :---: |
| **`fse.zip`** | `10.046 ms` (99.54 UPS) | `7.678 ms` (+30.84%) | `7.604 ms` (+32.11%) | **`7.302 ms` (+37.58% vs `stock`, +5.14% vs `base`)** |
| **`fse_latest.zip`** | `12.907 ms` (77.48 UPS) | `10.170 ms` (+26.91%) | `9.873 ms` (+30.73%) | **`9.455 ms` (+36.51% vs `stock`, +7.56% vs `base`)** |

### Factorio 2.0.77 Auto-Decode & Smoke Verification (`test20.zip`, 200 ticks)
- `[FA DISCOVER]`: `eol:N=68,stride=0x58,cnt=0x50,3arg | cbm:beg=0x8,end=0x10,tk=0x38,mt=0x48/0x38,atm=0x40,vt=2,goocb=-528(0xc8/0x150) | tlm:beg=0x20,end=0x28,sent=0x48`
- `cb=2(on=1)`, `scout=1(on=1)`, PGSP record+replay hooks `eol=1 cbm=1 tlm=1`, identical checksum `3841123232`.
- *(The 4 megabases on the server were re-saved in 2.1.27 so 2.0.77 cannot load them directly; a fresh `test20.zip` was used.)*

### CPU Topology Edge Cases (Factorio 2.1.28 `ammo`, 50 ticks, checksum `2681641883`)
- `taskset -c 0` (single logical CPU): `cpu=-1, runs=0` (gracefully disabled)
- `taskset -c 0,6` (SMT siblings on Ryzen 5 5500): `cpu=-1, runs=0` (refused SMT sibling cleanly)
- `taskset -c 0,1` (two physical cores): `cpu=1, runs=486, repins=5` (pinned & dynamically repinned)

### PGSP N-Hop BFS Ablation (Pure `LD_PRELOAD`, 2,000 ticks, 3 reps shuffled)

| Save | `base` | `pgsp_r3` | `h1` | `h2_512_ramflt` | `h2` | `h3` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **`mrx8024-8M-ammo`** | `9.947 ms` | **`9.239 ms` (+7.66%)** | `9.310 ms` | `9.311 ms` (-0.71% vs `r3`) | `9.411 ms` | `9.378 ms` |
| **`mrx8024-8M-prom`** | `25.047 ms` | **`23.603 ms` (+6.12%)** | `23.685 ms` | `23.729 ms` (-0.43% vs `r3`) | `23.805 ms` | `23.855 ms` |

---

## Extended Steady-State Suite (`10k→36k`, `r3_all_2k` vs `glibc` / `mimalloc` / `old falloc`)

All results below come from a single matched, shuffled benchmark suite comparing four allocator configurations across `10,000` and `36,000` ticks (`3` reps each, `24` fully shuffled runs per save, zero profiler overhead during timed runs).

### Summary (`10k→36k` Steady-State, `r3_all_2k`)

| Save | `glibc` | `mimalloc` | `old falloc` | `r3_all_2k` | vs `glibc` | vs `mimalloc` | vs `old falloc` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **`mrx8024-8M-ammo_no_mods.zip`** | `12.200 ms` (81.97 UPS) | `10.218 ms` (97.86 UPS) | `9.635 ms` (103.79 UPS) | **`8.750 ms` (114.28 UPS)** | **+39.42%** | **+16.78%** | **+10.11%** |
| **`clux-5M-prom-106_no_mods.zip`** | `21.583 ms` (46.33 UPS) | `18.236 ms` (54.84 UPS) | `17.117 ms` (58.42 UPS) | **`15.982 ms` (62.57 UPS)** | **+35.05%** | **+14.11%** | **+7.10%** |
| **`mrx8024-8M-prom_no_mods.zip`** | `32.600 ms` (30.68 UPS) | `26.599 ms` (37.60 UPS) | `25.026 ms` (39.96 UPS) | **`23.493 ms` (42.57 UPS)** | **+38.77%** | **+13.22%** | **+6.53%** |
| **`dmb_abucnasty_2026_08_28_no_mods.zip`** | `13.933 ms` (71.77 UPS) | `12.039 ms` (83.06 UPS) | `11.283 ms` (88.63 UPS) | **`10.132 ms` (98.70 UPS)** | **+37.52%** | **+18.83%** | **+11.36%** |

## Test System & Methodology
- **CPU:** AMD Ryzen 5 5500 (Zen 3, 6C / 12T, 16 MiB L3)
- **RAM:** 15 GiB DDR4
- **Huge Pages:** `6 × 1 GiB` static HugeTLB pages (verified `free_hugepages == 6` before and after every run)
- **OS / Kernel:** Fedora 45 / Linux `7.3.6-3.cachyserver1.fc45.x86_64`, THP `[always]`
- **Factorio:** 2.1.28 headless Linux binary
- **Configs:**
  - `glibc` — stock system `glibc` allocator (no `LD_PRELOAD`)
  - `mimalloc` — `libmimalloc.so` 3.7 with `MIMALLOC_RESERVE_HUGE_OS_PAGES=6`, `MIMALLOC_PURGE_DELAY=-1`, `MIMALLOC_ALLOW_LARGE_OS_PAGES=1`
  - `old falloc` — previous public release (`22b329b`, default flags)
  - `r3_all_2k` — current `factorio_alloc` with a 2,000-tick PGSP v2 profile (`FA_PGSP_START=50 FA_PGSP_END=2050 FA_PGSP_STRIDE=10 FA_PGSP_CHILDREN=1`) + `FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_EOL_OPT=1`
- **Steady-state subtraction:** $\text{ss} = (36000 \cdot \bar{t}_{36k} - 10000 \cdot \bar{t}_{10k}) / 26000$.
- **Diagnostics:** Separate `1,000`-tick runs for `perf stat` (user-space `:u` events, isolated via `env` so `perf` itself never preloads the target allocator), `--benchmark-verbose all` (averaged over ticks `50..1000`), `FA_STATS=1`, and `MIMALLOC_SHOW_STATS=1`.
- **Correctness:** Simulation checksums matched identically across all 4 configs at both `10k` and `36k` ticks on all 4 saves.

---

## `mrx8024-8M-ammo_no_mods.zip`

- PGSP v2 2k profile: `68` arenas (`135,712` hot / `232,110` active / `3,084,630` total objects)
- Checksums: `10k=2166551246`, `36k=534392971`

### Shuffled `10k` / `36k` / Subtracted `10k→36k` (`3` reps each)

| Config | `0..10k` Mean (ms / UPS) | `0..36k` Mean (ms / UPS) | `10k→36k` Steady-State (ms / UPS) |
| :--- | :---: | :---: | :---: |
| `glibc` | `12.364 ± 0.053 ms` (80.88 UPS) | `12.246 ± 0.032 ms` (81.66 UPS) | **`12.200 ms` (81.97 UPS)** |
| `mimalloc` | `10.444 ± 0.037 ms` (95.75 UPS) | `10.281 ± 0.031 ms` (97.27 UPS) | **`10.218 ms` (97.86 UPS)** |
| `old falloc` | `9.847 ± 0.023 ms` (101.55 UPS) | `9.694 ± 0.035 ms` (103.16 UPS) | **`9.635 ms` (103.79 UPS)** |
| `r3_all_2k` | `8.912 ± 0.049 ms` (112.21 UPS) | `8.795 ± 0.045 ms` (113.70 UPS) | **`8.750 ms` (114.28 UPS)** |

### `r3_all_2k` Speedup

| Comparison | `0..10k` | `0..36k` | `10k→36k` Steady-State |
| :--- | :---: | :---: | :---: |
| **vs glibc** | +38.73% | +39.23% | **+39.42%** |
| **vs mimalloc** | +17.19% | +16.89% | **+16.78%** |
| **vs old falloc** | +10.49% | +10.22% | **+10.11%** |

*(PGSP stability note: `+10.49%` at `0..10k` → `+10.11%` on `10k→36k` vs `old falloc`, a drift of only `0.38 pp`.)*

### `perf stat` (`1,000` ticks, user-space `:u`)

| Config | `cycles:u` | `instructions:u` | IPC | `cache-misses:u` | `dTLB-load-misses:u` | `iTLB-load-misses:u` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `glibc` | 298,335,241,776 | 314,389,227,261 | 1.054 | 2,661,483,257 | 323,788,429 | 9,009,647 |
| `mimalloc` | 255,296,207,222 | 300,085,484,376 | 1.175 | 2,272,520,272 | 10,351,153 | 3,974,769 |
| `old falloc` | 256,166,897,201 | 325,501,330,994 | 1.271 | 2,102,481,851 | 7,526,332 | 4,081,597 |
| `r3_all_2k` | 236,462,459,465 | 330,734,868,073 | **1.399** | **1,941,605,381** | **4,911,169** | **1,990,774** |

### `--benchmark-verbose all` (`1,000` ticks, avg ticks `50..1000`, ms)

| Metric | `glibc` | `mimalloc` | `old falloc` | `r3_all_2k` |
| :--- | :---: | :---: | :---: | :---: |
| `wholeUpdate` | 12.4428 | 10.4527 | 9.8556 | **8.8621** |
| `entityUpdate` | 5.7280 | 4.9584 | 4.6795 | **4.0023** |
| `transportLinesUpdate` | 0.8667 | 0.6412 | 0.6801 | **0.5509** |
| `controlBehaviorUpdate` | 2.1801 | 1.8214 | 1.7989 | **1.4914** |
| `Inserter` | 1.4104 | 1.2114 | 1.2309 | **1.0084** |
| `AssemblingMachine` | 0.8428 | 0.7828 | 0.7459 | **0.5100** |
| `Furnace` | 0.3944 | 0.4072 | 0.3766 | **0.3464** |
| `Lab` | 0.4323 | 0.3192 | 0.3123 | **0.2267** |
| `Asteroid` | 0.0487 | 0.0364 | 0.0343 | **0.0290** |
| `AsteroidCollector` | 0.0574 | 0.0491 | 0.0524 | **0.0506** |
| `Radar` | 1.2266 | 1.2250 | **0.9997** | 1.0403 |

### Allocator Footprint
- `mimalloc`: `peak commit: 9.4 GiB`, `faults: 178`
- `old falloc`: `6.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 9,275.6 MiB`, `high-water: 9,523.9 MiB`, `meta: 9.8 MiB`, `arenas: 3,444/8,192`
- `r3_all_2k`: `6.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 9,258.6 MiB`, `high-water: 9,513.1 MiB`, `meta: 9.7 MiB`, `arenas: 2,921/8,192`, `PGSP replayed 68/68 (completed=67)`

---

## `clux-5M-prom-106_no_mods.zip`

- PGSP v2 2k profile: `67` arenas (`137,212` hot / `269,060` active / `1,464,801` total objects)
- Checksums: `10k=1833285832`, `36k=2656476114`

### Shuffled `10k` / `36k` / Subtracted `10k→36k` (`3` reps each)

| Config | `0..10k` Mean (ms / UPS) | `0..36k` Mean (ms / UPS) | `10k→36k` Steady-State (ms / UPS) |
| :--- | :---: | :---: | :---: |
| `glibc` | `20.619 ± 0.126 ms` (48.50 UPS) | `21.315 ± 0.103 ms` (46.91 UPS) | **`21.583 ms` (46.33 UPS)** |
| `mimalloc` | `17.392 ± 0.007 ms` (57.50 UPS) | `18.002 ± 0.035 ms` (55.55 UPS) | **`18.236 ms` (54.84 UPS)** |
| `old falloc` | `16.369 ± 0.060 ms` (61.09 UPS) | `16.909 ± 0.060 ms` (59.14 UPS) | **`17.117 ms` (58.42 UPS)** |
| `r3_all_2k` | `15.275 ± 0.066 ms` (65.47 UPS) | `15.785 ± 0.069 ms` (63.35 UPS) | **`15.982 ms` (62.57 UPS)** |

### `r3_all_2k` Speedup

| Comparison | `0..10k` | `0..36k` | `10k→36k` Steady-State |
| :--- | :---: | :---: | :---: |
| **vs glibc** | +34.98% | +35.03% | **+35.05%** |
| **vs mimalloc** | +13.86% | +14.04% | **+14.11%** |
| **vs old falloc** | +7.16% | +7.12% | **+7.10%** |

*(PGSP stability note: `+7.16%` at `0..10k` → `+7.10%` on `10k→36k` vs `old falloc`, a drift of only `0.06 pp`.)*

### `perf stat` (`1,000` ticks, user-space `:u`)

| Config | `cycles:u` | `instructions:u` | IPC | `cache-misses:u` | `dTLB-load-misses:u` | `iTLB-load-misses:u` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `glibc` | 251,927,047,862 | 195,467,676,624 | 0.776 | 2,615,208,837 | 401,222,031 | 5,439,838 |
| `mimalloc` | 214,147,265,489 | 189,866,094,234 | 0.887 | 2,200,217,933 | 2,618,652 | 4,694,404 |
| `old falloc` | 210,177,905,771 | 202,005,805,665 | 0.961 | 2,118,913,175 | 3,371,940 | 4,692,663 |
| `r3_all_2k` | 194,624,619,244 | 204,983,157,009 | **1.053** | **1,943,394,729** | **2,886,244** | **2,096,609** |

### `--benchmark-verbose all` (`1,000` ticks, avg ticks `50..1000`, ms)

| Metric | `glibc` | `mimalloc` | `old falloc` | `r3_all_2k` |
| :--- | :---: | :---: | :---: | :---: |
| `wholeUpdate` | 20.0938 | 17.0060 | 16.2215 | **14.9487** |
| `entityUpdate` | 12.5860 | 10.7391 | 10.1633 | **9.2703** |
| `transportLinesUpdate` | 1.1847 | 1.0135 | 1.0412 | **0.9112** |
| `controlBehaviorUpdate` | 1.6589 | 1.4297 | 1.3929 | **1.1985** |
| `Inserter` | 3.4228 | 3.1290 | 3.1161 | **2.7593** |
| `AssemblingMachine` | 1.2755 | 1.2704 | 1.1988 | **0.9939** |
| `Furnace` | 0.4160 | 0.4246 | 0.4017 | **0.3766** |
| `Lab` | 0.6252 | 0.5485 | 0.4628 | **0.3402** |
| `Asteroid` | 2.0156 | 1.3265 | 1.0936 | **1.0469** |
| `Projectile` | 1.1358 | 0.8620 | 0.8195 | **0.8038** |
| `AsteroidCollector` | 1.8067 | **1.6516** | 1.6896 | 1.6845 |
| `Radar` | 0.0143 | 0.0103 | **0.0084** | 0.0092 |

### Allocator Footprint
- `mimalloc`: `peak commit: 6.0 GiB`, `faults: 0`
- `old falloc`: `5.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 4,355.3 MiB`, `high-water: 4,403.4 MiB`, `meta: 4.4 MiB`, `arenas: 3,300/8,192`
- `r3_all_2k`: `5.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 4,370.5 MiB`, `high-water: 4,383.2 MiB`, `meta: 4.3 MiB`, `arenas: 2,829/8,192`, `PGSP replayed 67/67 (completed=66)`

---

## `mrx8024-8M-prom_no_mods.zip`

- PGSP v2 2k profile: `81` arenas (`195,597` hot / `431,117` active / `3,125,679` total objects)
- Checksums: `10k=887106189`, `36k=2883053757`

### Shuffled `10k` / `36k` / Subtracted `10k→36k` (`3` reps each)

| Config | `0..10k` Mean (ms / UPS) | `0..36k` Mean (ms / UPS) | `10k→36k` Steady-State (ms / UPS) |
| :--- | :---: | :---: | :---: |
| `glibc` | `32.154 ± 0.116 ms` (31.10 UPS) | `32.476 ± 0.295 ms` (30.79 UPS) | **`32.600 ms` (30.68 UPS)** |
| `mimalloc` | `26.168 ± 0.007 ms` (38.21 UPS) | `26.479 ± 0.116 ms` (37.77 UPS) | **`26.599 ms` (37.60 UPS)** |
| `old falloc` | `24.900 ± 0.091 ms` (40.16 UPS) | `24.991 ± 0.008 ms` (40.01 UPS) | **`25.026 ms` (39.96 UPS)** |
| `r3_all_2k` | `23.254 ± 0.032 ms` (43.00 UPS) | `23.426 ± 0.019 ms` (42.69 UPS) | **`23.493 ms` (42.57 UPS)** |

### `r3_all_2k` Speedup

| Comparison | `0..10k` | `0..36k` | `10k→36k` Steady-State |
| :--- | :---: | :---: | :---: |
| **vs glibc** | +38.28% | +38.63% | **+38.77%** |
| **vs mimalloc** | +12.53% | +13.03% | **+13.22%** |
| **vs old falloc** | +7.08% | +6.68% | **+6.53%** |

*(PGSP stability note: `+7.08%` at `0..10k` → `+6.53%` on `10k→36k` vs `old falloc`, a drift of `0.55 pp`.)*

### `perf stat` (`1,000` ticks, user-space `:u`)

| Config | `cycles:u` | `instructions:u` | IPC | `cache-misses:u` | `dTLB-load-misses:u` | `iTLB-load-misses:u` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `glibc` | 416,919,760,245 | 374,857,314,378 | 0.899 | 4,192,343,829 | 636,884,776 | 6,871,482 |
| `mimalloc` | 350,866,520,065 | 363,707,759,098 | 1.037 | 3,637,730,834 | 11,132,204 | 5,356,401 |
| `old falloc` | 342,121,562,604 | 386,014,648,096 | 1.128 | 3,432,275,943 | 7,109,712 | 5,611,998 |
| `r3_all_2k` | 317,977,556,399 | 391,390,230,988 | **1.231** | **3,100,233,837** | **5,172,222** | **2,190,058** |

### `--benchmark-verbose all` (`1,000` ticks, avg ticks `50..1000`, ms)

| Metric | `glibc` | `mimalloc` | `old falloc` | `r3_all_2k` |
| :--- | :---: | :---: | :---: | :---: |
| `wholeUpdate` | 31.2646 | 26.1495 | 24.7537 | **22.9683** |
| `entityUpdate` | 19.5341 | 16.5303 | 15.4627 | **14.2381** |
| `transportLinesUpdate` | 1.7477 | 1.4025 | 1.4421 | **1.3171** |
| `controlBehaviorUpdate` | 2.6940 | 2.3679 | 2.3152 | **1.9676** |
| `Inserter` | 4.1460 | 3.7057 | 3.6655 | **3.2449** |
| `AssemblingMachine` | 1.8680 | 1.8417 | 1.7265 | **1.3916** |
| `Furnace` | 1.0306 | 1.0577 | 1.0148 | **0.9576** |
| `Lab` | 0.9834 | 0.7654 | 0.6601 | **0.4607** |
| `Asteroid` | 3.0360 | 1.8929 | 1.6341 | **1.6043** |
| `Projectile` | 1.6319 | 1.2473 | **1.1728** | 1.1780 |
| `AsteroidCollector` | 2.7308 | 2.5833 | **2.5119** | 2.5158 |
| `Radar` | 1.1304 | 1.0548 | **0.9124** | 0.9228 |

### Allocator Footprint
- `mimalloc`: `peak commit: 8.2 GiB`, `faults: 3`
- `old falloc`: `6.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 8,285.9 MiB`, `high-water: 8,365.2 MiB`, `meta: 7.6 MiB`, `arenas: 3,763/8,192`
- `r3_all_2k`: `6.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 8,281.2 MiB`, `high-water: 8,364.5 MiB`, `meta: 7.5 MiB`, `arenas: 3,231/8,192`, `PGSP replayed 81/81 (completed=81)`

---

## `dmb_abucnasty_2026_08_28_no_mods.zip`

- PGSP v2 2k profile: `73` arenas (`178,393` hot / `268,467` active / `3,394,240` total objects)
- Checksums: `10k=346731698`, `36k=847863883`

### Shuffled `10k` / `36k` / Subtracted `10k→36k` (`3` reps each)

| Config | `0..10k` Mean (ms / UPS) | `0..36k` Mean (ms / UPS) | `10k→36k` Steady-State (ms / UPS) |
| :--- | :---: | :---: | :---: |
| `glibc` | `13.937 ± 0.051 ms` (71.75 UPS) | `13.934 ± 0.051 ms` (71.77 UPS) | **`13.933 ms` (71.77 UPS)** |
| `mimalloc` | `12.087 ± 0.038 ms` (82.73 UPS) | `12.053 ± 0.027 ms` (82.97 UPS) | **`12.039 ms` (83.06 UPS)** |
| `old falloc` | `11.398 ± 0.004 ms` (87.73 UPS) | `11.315 ± 0.012 ms` (88.38 UPS) | **`11.283 ms` (88.63 UPS)** |
| `r3_all_2k` | `10.234 ± 0.040 ms` (97.71 UPS) | `10.160 ± 0.021 ms` (98.42 UPS) | **`10.132 ms` (98.70 UPS)** |

### `r3_all_2k` Speedup

| Comparison | `0..10k` | `0..36k` | `10k→36k` Steady-State |
| :--- | :---: | :---: | :---: |
| **vs glibc** | +36.18% | +37.14% | **+37.52%** |
| **vs mimalloc** | +18.10% | +18.62% | **+18.83%** |
| **vs old falloc** | +11.37% | +11.36% | **+11.36%** |

*(PGSP stability note: `+11.37%` at `0..10k` → `+11.36%` on `10k→36k` vs `old falloc`, a drift of only `0.01 pp`.)*

### `perf stat` (`1,000` ticks, user-space `:u`)

| Config | `cycles:u` | `instructions:u` | IPC | `cache-misses:u` | `dTLB-load-misses:u` | `iTLB-load-misses:u` |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `glibc` | 332,325,681,761 | 296,834,806,869 | 0.893 | 3,088,924,703 | 340,124,242 | 6,058,132 |
| `mimalloc` | 285,279,368,831 | 284,238,053,479 | 0.996 | 2,598,611,250 | 11,366,281 | 4,482,404 |
| `old falloc` | 281,315,888,317 | 307,686,112,547 | 1.094 | 2,466,199,444 | 7,436,259 | 4,522,505 |
| `r3_all_2k` | 261,117,917,541 | 313,716,815,249 | **1.201** | **2,206,481,263** | **5,245,577** | **2,092,592** |

### `--benchmark-verbose all` (`1,000` ticks, avg ticks `50..1000`, ms)

| Metric | `glibc` | `mimalloc` | `old falloc` | `r3_all_2k` |
| :--- | :---: | :---: | :---: | :---: |
| `wholeUpdate` | 13.8506 | 12.0660 | 11.3945 | **10.2260** |
| `entityUpdate` | 6.2571 | 5.4811 | 5.2029 | **4.4988** |
| `transportLinesUpdate` | 1.0914 | 0.8424 | 0.9170 | **0.8073** |
| `controlBehaviorUpdate` | 2.8904 | 2.4501 | 2.3775 | **2.0463** |
| `Inserter` | 1.9906 | 1.7371 | 1.7538 | **1.5493** |
| `AssemblingMachine` | 1.3081 | 1.2141 | 1.1185 | **0.8005** |
| `Furnace` | 0.8012 | 0.8537 | 0.7773 | **0.7623** |
| `Lab` | 0.2989 | 0.2359 | 0.1981 | **0.1289** |
| `Asteroid` | 0.0702 | 0.0546 | 0.0487 | **0.0465** |
| `Projectile` | 0.0048 | 0.0043 | 0.0044 | **0.0044** |
| `AsteroidCollector` | 0.1405 | 0.1302 | 0.1316 | **0.1317** |
| `Radar` | 0.0426 | 0.0256 | 0.0200 | **0.0168** |

### Allocator Footprint
- `mimalloc`: `peak commit: 8.5 GiB`, `faults: 3`
- `old falloc`: `6.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 8,401.7 MiB`, `high-water: 8,671.4 MiB`, `meta: 8.9 MiB`, `arenas: 3,249/8,192`
- `r3_all_2k`: `6.0 GiB (1GiB hugetlb) / 128.0 GiB virtual`, `peak-live: 8,423.9 MiB`, `high-water: 8,693.6 MiB`, `meta: 8.8 MiB`, `arenas: 2,761/8,192`, `PGSP replayed 73/73 (completed=73)`
