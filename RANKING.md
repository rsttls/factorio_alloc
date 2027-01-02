# Feature Ranking by UPS Gain

Ranks the winning and notable benchmarked features from [EXPERIMENTS.md](EXPERIMENTS.md) (`2.1.28-experiemental`, including all `FA_ALL_OPT=1` and `FA_RELAXED=1` flags), sorted best → worst by 2-CPU whole-tick UPS gain. Historical `experimental:BENCHMARKS.md` features (`PGSP`, `FA_SCOUT`) are listed separately under **Deprecated**.

Hardware: **Intel i7-12700KF** (`CB_OPT=1`) and **AMD Ryzen 5 5500** (`CB_OPT=2`).

> **Note:** Individual rows were measured incrementally against different baselines and save subsets (2 vs 4 vs 5 saves). Treat adjacent rows within `±0.3%` as approximate and do **not** sum rows blindly.

---

## Feature Ranking (Sorted Best → Worst)

| # | Feature / Flag | Preset | Determinism | Intel Δ UPS | AMD Δ UPS | Peak / Scope Notes |
|---:|---|---|---|---:|---:|---|
| 1 | **`falloc` core allocator** (vs `glibc`) | Core | Vanilla-exact | **+22.60%** | **+24.63%** | 5-save geo (Exp 44); vs `mimalloc` HP: `+3.89% / +4.98%` |
| 2 | **`FA_CB_SKIP=1`** (v2, 12 classes + comb drain) | **`FA_RELAXED=1`** | Self-det | **+9.20%** | **+8.22%** | 4-save geo (Exp 28); `8M-ammo` `+15.35%/+13.33%`, `abucnasty` `+12.67%/+11.28%` |
| 3 | **`FA_CB_SKIP=3`** (v2, vanilla-exact merge) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+7.72%** | **+6.83%** | 4-save geo (Exp 28); `8M-ammo` `+13.96%/+11.57%`, `abucnasty` `+10.28%/+9.79%` |
| 4 | **`FA_RADAR_SCAN=4`** (columns-first) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+2.44% – +7.00%** | **+1.96% – +8.67%** | Radar saves (Exp 22): `8M-ammo` `+7.00%/+8.67%`, `8M-prom` `+2.44%/+1.96%` stacked |
| 5 | **`FA_EN_SPARSE=1`** (sparse full-power energy) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+3.24%** | **+2.49%** | 2-save geo (`abucnasty` `+4.00%`, `ammo` `+2.48%` Intel; `+1.75%` AMD on `CB=2`, Exp 15) |
| 6 | **`FA_EOL_OPT=2`** (8-list AMAC prefetch) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+2.18%** | **+2.68%** | 2-save geo (`clux` + `ammo`) over `CB+HT+EN` (Exp 10) |
| 7 | **`FA_CB_OPT=1/2` + `FA_HUGE_TEXT=2`** | **`FA_ALL_OPT=1`** | Vanilla-exact | **+2.77%** (`CB=1`) | **+1.92%** (`CB=2`) | 4-save geo vs `falloc` (Matrix; Zen 5 `CB=2` alone `-5.6%`) |
| 8 | **`FA_HUB_COUNTS=1`** (item totals of platform hubs) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+2.02%** | **+2.46%** | 5-save geo over `FA_ALL_OPT=1` (Exp 59) |
| 9 | **`FA_EOL_SORT=2`** (all-8 addr radix sort) | Opt-in | Non-det (3 of 5 saves differ between runs, Exp 61) | **+1.54% – +1.62%** | **+1.71%** | `clux` + `8M-prom` geo stacked on `EOL_WIN=4` (Exp 26) |
| 10 | **`FA_EOL_SORT=10`** (order in which the save loaded them) | Opt-in | Self-det | **+1.62%** | **+1.92%** | 5-save geo over `FA_ALL_OPT=1` (Exp 63), with `FA_RELAXED=1` `+2.96%` / `+3.35%` |
| 11 | **`FA_AC_NURBS=1` + `FA_AC_BLEND=2`** | **`FA_ALL_OPT=1`** | Vanilla-exact | **+1.46%** | **+1.36%** | Combined 4-save geo (Exp 43); `clux` `+2.72%/+2.28%`, `8M-prom` `+2.80%/+2.98%` |
| 12 | **`FA_RADAR_OPT=1`** (in-place BMI2 `PDEP`) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+1.81%** | **+0.96%** | 2-save geo (`ammo` + `8M-prom`) stacked (`+1.19%` AMD on `CB=2`, Exp 16) |
| 13 | **`FA_EOL_WIN=4`** (sliding-win 3-stage 2-hop) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.89%** | **+1.17% – +1.60%** | `clux` + `8M-prom` geo stacked (Exp 25) |
| 14 | **`FA_FLOW_FANOUT=1`** (one lookup across eight statistics intervals) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+1.06%** | **+1.30%** | 5-save geo over the previous preset (Exp 68) |
| 15 | **`FA_CHART_BATCH=1`** (batch chart queue) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.81%** | **+1.31%** | 4-save geo (Exp 41); `8M-ammo` `+2.35%/+3.80%` |
| 16 | **`FA_EOL_SORT=7`** (`(cx,cy)+unitNumber`) | **`FA_RELAXED=1`** | Self-det (addr-indep) | **+1.00%** | — *(~+1.1% in stack)* | `clux` + `8M-prom` geo, 100% addr-independent & self-det (Exp 26) |
| 17 | **`FA_AC_NURBS=1`** (fused spline eval) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+1.03%** | **+0.91%** | 4-save geo standalone (Exp 43); `clux` `+1.99%/+1.90%`, `8M-prom` `+2.04%/+2.11%` |
| 18 | **`FA_EN_OPT=1`** (`useDemand` store-skip AVX2) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.14%** | **+2.02%** *(+1.61%)* | Over `CB+HT` in 4-save Matrix (`+0.07%` Intel / `+1.61%` AMD in 3×2000 confirm, Exp 5) |
| 19 | **`FA_EN_WINDOW=1`** (2-way LPT demand window) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.66%** | **+0.76% – +1.15%** | 2-save geo (`abucnasty` + `ammo`) stacked (`+1.15%` AMD on `CB=2`, Exp 20) |
| 20 | **`FA_CB_PREP=1`** (woken control behaviors ordered with a bitmap) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.76%** | **+0.86%** | 5-save geo over `FA_ALL_OPT=1` (Exp 58) |
| 21 | **`FA_EOL_PRED=1`** (predicted lab + thruster order) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.52%** | **+0.98%** | 5-save geo (Exp 53) |
| 22 | **`FA_AC_SPAWN=1`** (collector search for new chunks) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.69%** | **+0.53%** | 5-save geo (Exp 53); `clux` `+1.73%`, `8M-prom` `+1.57%` on Intel |
| 23 | **`FA_INS_STACKS=1`** (inserters pass over empty stacks) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.60%** | **+0.51%** | 5-save geo (Exp 54); `Megabase_600` `+3.21%/+4.06%`, other saves about 0 |
| 24 | **`FA_EN_LAZY=3`** (Beacon steady fast-path) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.61%** | **+0.41%** | 4-save geo (`+0.70/+0.67 pp` on `FA_RELAXED=1`, Exp 29) |
| 25 | **`FA_COLOC_OPT=3`** (`Asm+Furn+Lab` co-loc) | Branch `COLOC_OPT` | Vanilla-exact | **+0.07%** *(+0.03% stk)* | **+0.73%** *(-0.01% stk)* | Over `CB2+HT2` alone; flat once `EN+EOL` are on (Exp 14) |
| 26 | **`FA_RADAR_QUEUE=1`** (sector priority queue) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.50%** | **+0.18%** | 4-save geo (Exp 38); `8M-ammo` `+1.52%/-0.02%`, `8M-prom` `+0.60%/-0.34%` |
| 27 | **`-DFA_EN_V128=1`** (electric network in 128 bit) | Build option | Vanilla-exact | **+1.15%** | **-0.60%** | 5-save geo (Exp 55); for the i7-12700KF, keep it off on AMD |
| 28 | **`FA_AC_BLEND=2`** (arm blend row limit) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.34%** | **+0.33%** | 4-save geo standalone (Exp 43); `clux` `+0.72%/+0.58%`, `8M-prom` `+0.62%/+0.78%` |
| 29 | **`FA_ORBIT_SLOTS=1`** (cargo slot count cache) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.59%** | **+0.04%** | 5-save geo (Exp 45); `abucnasty` `+2.15%` Intel / `-0.32%` AMD |
| 30 | **`FA_REPACK=2`** (online POD `Inventory` repack) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.23%** | **+0.29%** | 4-save geo, 7/8 save×host positive (Exp 7) |
| 31 | **`FA_TL_SCHEDULE=1`** (bounded suffix promo) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.08%** | **+0.43%** | 4-save geo (Exp 34); `abucnasty` `+0.44%/+0.83%` |
| 32 | **`FA_PACK_21=3`** (tight 2.1 + odd64B) | **`FA_ALL_OPT=1`** | Vanilla-exact | **+0.02%** | **+0.33%** | 4-save geo (Exp 9); `=1` saves ~11.5 MiB |
| 33 | **`FA_POLLUTION_PREFETCH=1`** | Opt-in | Vanilla-exact | **-0.18%** | **+0.46%** | 4-save geo (Exp 42) |
| 34 | **`FA_CRAFT_OPT=3`** (fused crafting setup) | Opt-in | Vanilla-exact | **+0.12%** | — | Intel 2-save (`1×600`, Exp 21) |

---

Exp 47 also measured `FA_CRAFT_FLOW=1` (+0.56% Intel / +0.75% AMD), `FA_CRAFT_ITEMS=1` (+0.30% / +0.69%) and `FA_CRAFT_STEP=1` (+0.11% / +0.11%). All three are included in `FA_ALL_OPT=1`.

## Presets & Full-Stack Totals

| Preset / Stack | Source | Baseline | Intel Geomean | AMD Geomean | Determinism |
|---|---|---|---:|---:|---|
| `FA_ALL_OPT=1 + FA_RELAXED=1` of Exp 49 | Exp 49 (5 saves, `2×1500`) | Exp 44 `glibc` | **+61.78%** | **+62.10%** | Self-det (`Intel == AMD`) |
| `FA_ALL_OPT=1` with hub counts and CB preparation before the hub guards | Exp 59 (5 saves, `4×1500`) | `FA_ALL_OPT=1` of Exp 54 | **+2.91%** | **+2.95%** | Vanilla-exact (`Intel == AMD`) |
| `FA_ALL_OPT=1` of Exp 54 | Exp 54 (5 saves, `2×1500`) | `FA_ALL_OPT=1` of Exp 49 | **+1.78%** | **+2.06%** | Vanilla-exact (`Intel == AMD`) |
| `FA_ALL_OPT=1` of Exp 49 | Exp 49 (5 saves, `2×1500`) | Exp 44 `glibc` | **+57.51%** | **+59.93%** | Vanilla-exact (`Intel == AMD`) |
| Previous `FA_ALL_OPT=1 + FA_RELAXED=1` | Exp 44 (5 saves, `2×1500`) | `glibc` | **+56.05%** | **+57.77%** | Self-det (`Intel == AMD`) |
| Previous `FA_ALL_OPT=1` | Exp 44 (5 saves, `2×1500`) | `glibc` | **+52.14%** | **+56.00%** | **Vanilla-exact** (`Intel == AMD`) |
| **`falloc`** (default, all opts off) | Exp 44 (5 saves, `2×1500`) | `glibc` | **+22.60%** | **+24.63%** | Vanilla-exact |
| **`mimalloc`** (`18G/4G` HugePages) | Exp 44 (5 saves, `2×1500`) | `glibc` | **+18.01%** | **+18.72%** | Vanilla-exact |

---

## Deprecated (`experimental` Branch)

| Feature / Flag | Source | Determinism | Intel Δ UPS | AMD Δ UPS | Notes |
|---|---|---|---:|---:|---|
| **`PGSP replay (children=1)`** | `experimental:BENCHMARKS.md` | Vanilla-exact | **+4.3%** | **+7.2%** *(9950X3D)* | `8M-prom` (`-4.1%` Intel / `-6.6%` to `-7.2%` Zen 5 tick time); `children=0`: `+2.9%/+4.3%`; superseded by profile-free optimizations |
| **`FA_SCOUT=2/5`** (helper thread prefetch) | `experimental:BENCHMARKS.md` / Exp 8, 10 | Vanilla-exact | **-2.03% to -2.95%** | **+0.88% to +3.65%** | AMD-only win (`+3.65%` w/ `EOL=2`); hurts Intel unless `FA_SCOUT_AUTO=1` disables it |
| **`v2_all`** (`PGSP + SCOUT_AUTO + CB + HT`) | `experimental:BENCHMARKS.md` Wave 2 | Vanilla-exact | **+4.40% to +8.39%** | **+5.42% to +10.49%** | 6 saves vs `falloc` (incl. Factorio 1.1.110 SE) |
