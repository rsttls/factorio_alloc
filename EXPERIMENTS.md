# Factorio 2.1.28 Optimization Experiments (`2.1.28-experiemental`)

Branched from `origin/RC` (`1962159`). All benchmarks run remotely via `falloc_benchmarker` on **AMD Ryzen 5 5500** (`amd`) and **Intel Core i7-12700KF** (`intel`) against Factorio **2.1.28** (all saves: `clux-5M-prom-106`, `dmb_abucnasty_2026_08_28`, `mrx8024-8M-ammo`, `mrx8024-8M-prom`). No local Factorio benchmarks, no glibc baselines.

## Repository Branch Map

| Branch | Base | Status | Purpose |
|---|---|---|---|
| `main` (`22b329b`) | `origin/main` | Untouched | Release branch |
| `RC` (`4e907df`) | `origin/RC` | Untouched | Release candidate (`FA_HUGE_TEXT=2`, `FA_CB_OPT=1/2`) |
| `experimental` (`8729d26`) | `origin/experimental` | Untouched | Prior Linux-only experimental branch |
| `EN_OPT` (`e308140`) | `RC` | Kept (local) | Standalone universal `FA_EN_OPT` (`ElectricSourceGroup` AVX2 / conditional-store skip) |
| `EN_SPARSE` (`eacd3e1`) | `RC` | Kept (local) | Standalone universal `FA_EN_SPARSE` (sparse full-power energy replay + `FA_EN_OPT` fallback) |
| `RADAR_OPT` (`3172d3d`) | `RC` | Kept (local) | Standalone universal `FA_RADAR_OPT` (BMI2 `PDEP` replacement for `Chart::beingProcessed`) |
| `EOL_OPT` (`d45e0eb`) | `RC` | Kept (local) | Standalone universal `FA_EOL_OPT` (synchronous main-thread 8-list AMAC prefetcher) |
| `COLOC_OPT` (`badb0e2`) | `RC` | Kept (local) | Standalone `FA_COLOC_OPT` (constructor-scoped vertical `[Parent | Child]` co-location) |
| `2.1.28-experiemental` | `RC` | Active (local) | Cumulative experiment log & combined feature branch |
| `heuristic` | `RC` | Removed | Virtual Page Meshing (regressed `-4.3%` to `-65.8%`) |
| `heretic` | `RC` | Removed | Speculative CoW Multi-Surface Execution (gate `-1.80%`; fork stalled at 200%) |
| `AC_OPT` | `RC` | Removed | `prospectChunksToCollector` AVX2 (`< 0.001%` of tick time; merged into `2.1.28-experiemental` as Exp 13) |

---

## Flag-Combination Matrix (`FA_HUGE_TEXT`, `FA_CB_OPT`, `FA_EN_OPT`)

- **Session:** `20261225T223045Z-1bfce9ffdb62` (`2×1500` ticks, all 4 saves, `--perf none --timings none`, `0` checksum mismatches)
- **Commit:** `bf26c5f` (`HEAD` on `2.1.28-experiemental`)
- **Baseline (`run0`):** `falloc = true`, `FA_STATS=0`, all opt flags `0` (default)
- **Note:** `amd` logged minimal background swap (`pswpin: 16, pswpout: 0`).

### Geomean Delta vs `baseline`

| Run | Flags | AMD Geomean | AMD `clux` / `abucnasty` / `ammo` / `8M-prom` | Intel Geomean | Intel `clux` / `abucnasty` / `ammo` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run0` | `baseline` | `+0.00%` | `+0.00 / +0.00 / +0.00 / +0.00` | `+0.00%` | `+0.00 / +0.00 / +0.00 / +0.00` |
| `run1` | `CB_OPT=1 HUGE_TEXT=2` | `+1.44%` | `+1.13 / +2.31 / +1.49 / +0.82` | `+2.77%` | `+1.46 / +3.86 / +4.24 / +1.57` |
| `run2` | `CB_OPT=2 HUGE_TEXT=2` | `+1.92%` | `+0.64 / +3.31 / +2.00 / +1.73` | `+2.10%` | `+1.46 / +2.63 / +2.66 / +1.64` |
| `run3` | `CB_OPT=1 HUGE_TEXT=2 EN_OPT=1` | `+3.49%` | `+1.16 / +6.62 / +4.11 / +2.14` | **`+2.91%`** | `+0.97 / +4.90 / +4.30 / +1.52` |
| `run4` | `CB_OPT=1 HUGE_TEXT=2 EN_OPT=2` | `+3.45%` | `+1.60 / +6.46 / +4.10 / +1.70` | `+2.89%` | `+0.99 / +4.90 / +4.30 / +1.41` |
| `run5` | `CB_OPT=1 HUGE_TEXT=2 EN_OPT=3` | `+3.49%` | `+1.50 / +6.16 / +4.33 / +2.02` | **`+2.91%`** | `+0.99 / +4.99 / +4.29 / +1.42` |
| `run6` | `CB_OPT=2 HUGE_TEXT=2 EN_OPT=1` | **`+3.54%`** | `+1.30 / +6.34 / +4.74 / +1.86` | `+2.30%` | `+1.00 / +3.75 / +3.09 / +1.40` |
| `run7` | `CB_OPT=2 HUGE_TEXT=2 EN_OPT=2` | `+3.52%` | `+1.24 / +6.49 / +4.70 / +1.76` | `+2.32%` | `+1.05 / +3.68 / +3.20 / +1.37` |
| `run8` | `CB_OPT=2 HUGE_TEXT=2 EN_OPT=3` | `+3.43%` | `+1.47 / +6.21 / +3.86 / +2.26` | `+2.45%` | `+1.06 / +3.85 / +3.48 / +1.43` |

### Takeaways
- **`FA_CB_OPT=1` is the best universal pairing:** On Intel it outperforms `CB_OPT=2` by **+0.61% to +0.67%** (`+2.91%` vs `+2.30%` with `EN_OPT=1`), while on AMD it trails `CB_OPT=2` by only **0.05%** (`+3.49%` vs `+3.54%`).
- **`FA_EN_OPT=1` or `3` slightly edges `EN_OPT=2`:** Adding software prefetch (`EN_OPT=2`) provides no net win over `EN_OPT=1` (no prefetch) or `EN_OPT=3` (branchless `getDemand`). Note that on Intel `clux`, enabling any `EN_OPT` mode gave `~+1.0%` vs `+1.46%` for `cb1_ht2` alone (`-0.47%` delta on that save).
- **Per-architecture peak:**
  - AMD: `cb2_ht2_en1` (`+3.54%`)
  - Intel: `cb1_ht2_en1` / `cb1_ht2_en3` (`+2.91%`)
  - Best single universal config: **`CB_OPT=1 HUGE_TEXT=2 EN_OPT=1` (or `3`)** (`+3.49%` AMD / `+2.91%` Intel)

---

## Individual Experiments

### Clean RC Baseline (Reference)
- **Session:** `20261225T130142Z-2ee2cc383d46` (`3×2000` ticks, all 4 saves)
- **Result:** `FA_HUGE_TEXT=2 FA_CB_OPT=2` vs `rc_default`:
  - AMD: **`+2.07%`** (`clux` 62.05, `abucnasty` 90.36, `ammo` 102.48, `8M-prom` 40.70)
  - Intel: **`+2.17%`** (`clux` 96.90, `abucnasty` 134.68, `ammo` 158.50, `8M-prom` 61.83)

---

### Exp 1 — `FA_CB_FAMILIES` (ControlBehavior extra families) — **Reverted**
- **Idea:** Extend `ControlBehaviorManager::update` prefetch/batching across additional pointer families (`nets` and `ent`).
- **Session:** `20261225T133758Z-baa506b51707`
- **Result (vs `rc_cb_legacy`):**
  - `cb_3fam_nets`: AMD `-0.07%`, Intel `-0.07%`
  - `cb_3fam_ent`: AMD `-1.14%`, Intel `-1.96%`
- **Decision:** Reverted. Extra indirection/prefetch overhead hurt both CPUs.

---

### Exp 2 — `FA_TL_OPT` (TransportLine prefetch) — **Reverted**
- **Idea:** Software prefetching on transport line updates (`d4_t0_child`, `d4_nta_child`, `d4_t0_body`).
- **Session:** `20261225T135612Z-d666b171c0c2`
- **Result (vs `rc_opt`):**
  - `tl_d4_t0_child`: AMD `-0.32%`, Intel `-0.27%`
  - `tl_d4_nta_child`: AMD `-0.20%`, Intel `-0.17%`
  - `tl_d4_t0_body`: AMD `+0.02%`, Intel `-0.10%`
- **Decision:** Reverted. Net flat-to-negative on both CPUs.

---

### Exp 3 — Allocator Layout Flags (`FA_ODD64=2`, `FA_A48=1`) — **Rejected**
- **Idea:** Alternative odd-64B / 48B alignment slot packing strategies in `fa_alloc.c`.
- **Session:** `20261225T141050Z-e4d9c8e23e0c`
- **Result (vs `rc_opt`):**
  - `odd64_2`: AMD `-0.14%`, Intel `-0.43%`
  - `a48_1`: AMD `-0.30%`, Intel `-0.32%`
- **Decision:** Rejected. Regressed both CPUs.

---

### Exp 4 — `FA_TT_OPT` (`TurretTargetManager::update` batch + prefetch) — **Reverted**
- **Idea:** Auto-decoded detour batching turret target scans (batch 8/16) with software prefetching on target lists.
- **Sessions:** `20261225T211844Z-46b7e2a7c618` (verify), `20261225T212012Z-fb7730381f98` (screen, `clux` & `8M-prom`)
- **Result (vs `ctrl`):**
  - `tt_b8_nopf`: AMD `+0.17%`, Intel `+0.08%`
  - `tt_b8_pf2`: AMD `-0.05%`, Intel `+0.10%`
  - `tt_b16_pf4`: AMD `-0.13%`, Intel `+0.11%`
- **Decision:** Reverted. Within noise / flat on both CPUs.

---

### Exp 5 — `FA_EN_OPT` (AVX2 `ElectricSourceGroup::getDemand` + `useDemand`) — **Kept (`bf26c5f`)**
- **Idea:** Auto-decoded, bit-identical AVX2 detours for `ElectricSourceGroup::getDemand()` and `ElectricSourceGroup::useDemand()` (`src/fa_en.c`, trampoline with RIP-rel relocation in `src/fa_factorio.c`).
  - `useDemand()` uses 64-bit bitwise equality (`_mm256_cmpeq_epi64`) to skip unchanged `buffer` stores — eliminating **74.8%–90.6%** of all 4-wide writes (`clux` 74.8%, `abucnasty` 90.6%, `ammo` 88.0%, `prom` 77.6%) with exact IEEE-754 semantics.
  - `getDemand()` uses 4-wide AVX2 load/unpack with exact-order scalar accumulation (`gd_zero` was only `0.9%–2.9%` because entities with `drain > 0` remain nonzero).
  - Modes: `1` = zero-skip, `2` = zero-skip + prefetch, `3` = branchless `getDemand` + conditional-store `useDemand`.
- **Sessions:**
  - Telemetry probe: `20261225T213300Z-5fd23f5540a7` (`getDemand` = 52.9%–59.1% of `ElectricNetworkManager::update`)
  - Verify (`chk=match` on all 4 saves): `20261225T214348Z-a9f7e7ff8425`
  - Paired screen (`abucnasty` & `ammo`, `2×1000`): `20261225T214728Z-5cd7802cf531` — AMD `+2.70% / +2.75% / +2.67%`, Intel `+0.64% / +0.80% / +0.77%`
  - 4-save confirm (`EN_OPT=2` vs `CB_OPT=2 HUGE_TEXT=2`, `3×2000`): `20261225T215909Z-3d35e478603e` — AMD **`+1.61%`** (`clux +0.38%`, `abucnasty +2.97%`, `ammo +2.40%`, `prom +0.70%`), Intel **`+0.07%`** (`clux -0.77%`, `abucnasty +0.74%`, `ammo +0.39%`, `prom -0.09%`)
  - 9-way flag combo matrix (`2×1500`): `20261225T223045Z-1bfce9ffdb62` — paired with `CB_OPT=1 HUGE_TEXT=2`, reaches **`+3.49%` AMD / `+2.91%` Intel** over `baseline` (see table above).
- **Decision:** Kept on `2.1.28-experiemental`.
- **Follow-ups:** Add unit tests in `tests/` for `fa_decode_esg_getdemand`, `fa_decode_esg_usedemand`, `fa_build_trampoline`, and AVX2 vs scalar edge cases; investigate why `EN_OPT` loses ~`0.47%` on Intel `clux` vs `cb1_ht2` alone.

---

## Ideas 6–9 Isolated Flag Screen (`822aab1`)

All candidates tested independently against same-session `ctrl` (`FA_HUGE_TEXT=2 FA_CB_OPT=1 FA_EN_OPT=1`, `FA_STATS=0`, `2×1500` ticks, all 4 saves, `--perf none --timings none`, `0` checksum mismatches).

- **Smoke & activation check:** `20261226T021224Z-3f36617cc752` (`clux`, `1×300`, `FA_STATS=2`, `15/15` `chk=match`, `0` warnings) — confirmed live activation on all flags:
  - `surf=1/2/3`: `on=1, n=25`
  - `repack=1/2`: `eol=1, on=1, n=29119, sk=5112/0`
  - `scout=1/2/3/4`: `eol=1, on=1, cpu=11, w=7257..7330, e=3.83M..5.55M`
  - `p21=1/2/3`: active (`p21=1/3` reduced `peak-live` by ~11.5 MiB)
  - `churn=1/2`: `n=129, z1=147456`
- **Session A (Ideas 6 & 9):** `20261226T021709Z-870088226ca1` (`72/72` on both hosts, `0` checksum mismatches; AMD `pswpout: 128`, CV `<= 0.81%`; Intel CV `<= 0.27%`)
- **Session B (Ideas 7 & 8):** `20261226T030938Z-558f2b5f5569` (`56/56` on both hosts, `0` checksum mismatches; AMD `pswpout: 128`, CV `<= 0.64%`; Intel CV `<= 0.96%`; `run0` drift vs Session A: AMD `-0.11%..+0.37%`, Intel `-0.04%..+0.09%`)

### Exp 6 — `FA_SURF_PART` (Surface-partitioned arenas, `82d49ef`) — **Drop**
- **Idea:** Partition arena keys by active surface/platform via auto-discovered `Surface::load` and `Surface::update` trampolines (`1`=all >= 64 B, `2`=classes >= 240 B, `3`=load-time only >= 64 B).

| Run | Flag | AMD Geomean | AMD `clux` / `abucnasty` / `ammo` / `8M-prom` | Intel Geomean | Intel `clux` / `abucnasty` / `ammo` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run1` | `FA_SURF_PART=1` | `+0.05%` | `-0.65 / +0.02 / +0.66 / +0.17` | `-0.34%` | `-0.25 / -0.31 / -0.53 / -0.27` |
| `run2` | `FA_SURF_PART=2` | `+0.01%` | `-0.10 / -0.08 / -0.01 / +0.22` | `-0.26%` | `-0.15 / -0.34 / -0.28 / -0.24` |
| `run3` | `FA_SURF_PART=3` | `+0.15%` | `-0.31 / +0.22 / +0.58 / +0.13` | `-0.27%` | `-0.28 / -0.36 / -0.22 / -0.20` |

- **Recommendation:** Drop. Flat on AMD, consistently negative on Intel (`-0.26%` to `-0.34%`) from extra arena fragmentation.

### Exp 7 — `FA_REPACK` (Online POD `Inventory::data` linear repack, `1999d43`) — **Keep (winner)**
- **Idea:** Single-pass, per-surface online linear repacking of strictly POD `Inventory::data` arrays (`item == nullptr`, valid owner, 8-byte `new[]` cookie preserved) at the start of `EntityOrderList::update` (`1`=entity-major, `2`=field-grouped).

| Run | Flag | AMD Geomean | AMD `clux` / `abucnasty` / `ammo` / `8M-prom` | Intel Geomean | Intel `clux` / `abucnasty` / `ammo` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run4` | `FA_REPACK=1` | `+0.16%` | `-0.21 / +0.48 / -0.04 / +0.39` | `+0.19%` | `+0.08 / +0.20 / +0.14 / +0.32` |
| `run5` | `FA_REPACK=2` | **`+0.29%`** | `+0.39 / +0.37 / -0.11 / +0.52` | **`+0.23%`** | `+0.17 / +0.37 / +0.10 / +0.27` |

- **Recommendation:** Keep **`FA_REPACK=2`** — universal win on both AMD (`+0.29%`) and Intel (`+0.23%`), positive on 7/8 save×host pairs. Follow-up: test `FA_REPACK=2` combined with `FA_PACK_21` (`1`/`3`) on `3×2000`.

### Exp 8 — `FA_SCOUT` (PDB-guided surgical entity prefetcher, `1999d43`) — **AMD-only win / Needs Intel fix**
- **Idea:** Helper-thread surgical entity prefetcher with auto-calibrated `Inventory::data` and 1-hop/2-hop child chasing (`1`=surgical `PREFETCHT2`, `2`=children-only `PREFETCHT2`, `3`=full surgical `PREFETCHT0`, `4`=hot-entity-list-filtered `PREFETCHT2`).

| Run | Flag | AMD Geomean | AMD `clux` / `abucnasty` / `ammo` / `8M-prom` | Intel Geomean | Intel `clux` / `abucnasty` / `ammo` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run6` | `FA_SCOUT=1` | `+0.84%` | `+1.16 / +0.50 / +0.45 / +1.26` | `-2.25%` | `-1.68 / -3.13 / -3.28 / -0.88` |
| `run7` | `FA_SCOUT=2` | **`+0.88%`** | `+1.32 / +0.39 / +0.32 / +1.52` | `-2.03%` | `-1.74 / -2.66 / -2.38 / -1.33` |
| `run8` | `FA_SCOUT=3` | `+0.84%` | `+1.13 / +0.44 / -0.01 / +1.82` | `-2.56%` | `-2.40 / -3.49 / -3.54 / -0.78` |
| `run9` | `FA_SCOUT=4` | `+0.58%` | `+1.15 / +0.20 / +0.03 / +0.93` | `-1.72%` | `-1.39 / -2.65 / -2.13 / -0.69` |

- **Recommendation:** Do **not** enable by default universally yet. Strong win on AMD (`+0.88%` with `FA_SCOUT=2`, up to `+1.82%` on `8M-prom` with `FA_SCOUT=3`), but `-1.72%` to `-2.56%` regression on Intel (likely P-core SMT/L3 contention or E-core auto-pinning). Follow-up: test explicit `FA_SCOUT_CPU` pinning (P-core sibling vs separate P-core vs E-core) and `FA_SCOUT_LEAD_KB` tuning on Intel.

### Exp 9 — `FA_PACK_21` & `FA_CHURN_ISO` (`20ce4c2`) — **Mixed / Test `FA_PACK_21`**
- **Idea:**
  - `FA_PACK_21`: `1`=exact 2.1.28 tight slots (`464 B` for `Pipe`/`AsteroidCollector`, `624 B` for `Loader`/`Lab`), `2`=targeted `256 -> 320 B` odd-64B anti-aliasing for `Asteroid`/`LogisticCell`, `3`=both.
  - `FA_CHURN_ISO`: `1`=Zone-1 tail slice isolation + 4-page slab cap for churn arenas, `2`=Zone-1 + disable `next_fit` + aggressive empty-slab recycle.

| Run | Flag | AMD Geomean | AMD `clux` / `abucnasty` / `ammo` / `8M-prom` | Intel Geomean | Intel `clux` / `abucnasty` / `ammo` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run10` | `FA_PACK_21=1` | `+0.06%` | `+0.18 / +0.09 / -0.55 / +0.55` | **`+0.12%`** | `+0.30 / -0.11 / +0.00 / +0.30` |
| `run11` | `FA_PACK_21=2` | `+0.14%` | `-0.06 / +0.29 / +0.12 / +0.23` | `-0.07%` | `-0.12 / +0.08 / -0.13 / -0.12` |
| `run12` | `FA_PACK_21=3` | **`+0.33%`** | `+0.38 / +0.40 / +0.29 / +0.26` | `+0.02%` | `+0.20 / -0.23 / -0.07 / +0.19` |
| `run13` | `FA_CHURN_ISO=1` | `+0.16%` | `-0.24 / +0.38 / +0.13 / +0.38` | `-0.13%` | `-0.32 / +0.00 / -0.11 / -0.11` |
| `run14` | `FA_CHURN_ISO=2` | `-0.14%` | `-0.57 / +0.10 / +0.01 / -0.12` | `-0.28%` | `-0.41 / -0.12 / -0.02 / -0.56` |

- **Recommendation:** Drop `FA_CHURN_ISO` (`-0.13%` to `-0.28%` on Intel; `churn_iso_2` negative on both). Keep **`FA_PACK_21=1`** (marginal universal positive: `+0.06%` AMD / `+0.12%` Intel, saves ~11.5 MiB peak-live) and **`FA_PACK_21=3`** (positive on all 4 AMD saves `+0.33%`, flat `+0.02%` Intel) for combination testing with `FA_REPACK=2`.

---

### Exp 10 — `FA_EOL_OPT` (Synchronous 8-list AMAC Bridges) & `FA_SCOUT=5` (Full-Body T0) — **Keep (`FA_EOL_OPT=2`, `152961a`)**
- **Idea:**
  - `FA_EOL_OPT` (`src/fa_eol.c`): Auto-scanned, zero-hardcoded-VA synchronous main-thread multi-stage AMAC prefetch bridges on `EntityOrderList::update` inner loops (`1`=classic 6-list, `2`=8-list adding `AsteroidCollector` & `Radar`, `3`=deeper 8-list lookahead). Prefetches directly into the main core's own L1/L2 with zero cross-core snoops.
  - `FA_SCOUT=5` (`src/fa_scout.c`): Original full-body `PREFETCHT0` + 1/2-hop children + auto `L3/16` lead (`1024 KiB` AMD / `1600 KiB` Intel).
- **Sessions:**
  - Smoke & activation (`clux`, `1×300`, `FA_STATS=2`): `20261226T040351Z-3c777c901911` (`7/7` `chk=match`, `eol_opt=1(n=6)`, `eol_opt=2/3(n=8)`, `scout=5(on=1)`)
  - 2-save screen (`clux` + `ammo`, `2×1500`, `FA_STATS=0`, `0` warnings, `0` checksum mismatches): `20261226T040620Z-69bf82a9fe99` (CV `<= 0.71%` AMD, `<= 0.21%` Intel)

| Run | Flags (vs `CB_OPT=1 HUGE_TEXT=2 EN_OPT=1`) | AMD Geomean | AMD `clux` / `ammo` | Intel Geomean | Intel `clux` / `ammo` |
|---|---|---:|---|---:|---|
| `run0` | `ctrl` | `+0.00%` | `+0.00 / +0.00` | `+0.00%` | `+0.00 / +0.00` |
| `run1` | `FA_EOL_OPT=1` (6-list) | `+2.29%` | `+2.35 / +2.24` | `+2.00%` | `+2.51 / +1.48` |
| `run2` | **`FA_EOL_OPT=2` (8-list)** | **`+2.68%`** | `+2.72 / +2.64` | **`+2.18%`** | `+2.77 / +1.59` |
| `run3` | `FA_EOL_OPT=3` (deep 8-list) | `+1.92%` | `+2.35 / +1.49` | `+2.16%` | `+2.67 / +1.66` |
| `run4` | `FA_SCOUT=5` (full-body T0) | `+0.53%` | `+1.36 / -0.30` | `-2.95%` | `-2.10 / -3.79` |
| `run5` | `FA_EOL_OPT=2 FA_REPACK=2` | `+2.39%` | `+2.70 / +2.08` | **`+2.21%`** | `+2.78 / +1.63` |
| `run6` | **`FA_EOL_OPT=2 FA_SCOUT=5`** | **`+3.65%`** | `+4.54 / +2.77` | `-1.34%` | `+0.13 / -2.79` |

- **Takeaways:**
  - **`FA_EOL_OPT=2` is a massive universal win** on top of `CB_OPT=1 HUGE_TEXT=2 EN_OPT=1`: **`+2.68%` AMD / `+2.18%` Intel** (beating classic 6-list `FA_EOL_OPT=1` by `+0.39%` AMD / `+0.18%` Intel).
  - **`FA_SCOUT=5`** remains strongly AMD-only (`+3.65%` stacked with `FA_EOL_OPT=2`, up to **`+4.54%`** on `clux`) while regressing Intel (`-2.95%` alone, `-1.34%` stacked with `FA_EOL_OPT=2`).


## Exp 11 — PDB-Guided Bit-Identical AVX2 Optimizations (`FA_SP_OPT`, `FA_CN_OPT`, `FA_EN_OPT=4`, `FA_LN_OPT`)

- **Smoke (`clux-5M-prom-106`, `1×300`, `FA_STATS=2`):** `20261226T044831Z-871cbe0755f1` (`12/12` complete, checksum `4111175224` across all runs).
- **2-save screen (`clux-5M-prom-106` + `mrx8024-8M-ammo`, `2×1500`, `FA_STATS=0`, vs `ctrl` = `HT=2 CB=1 EN=1 EOL=2`):** `20261226T045110Z-4492116560e2` (`48/48` complete, `0` warnings, unique checksums: `clux = 4212373921`, `ammo = 1524464054`).

| Run | Flags (vs `ctrl`) | AMD `clux` | AMD `ammo` | AMD geo | Intel `clux` | Intel `ammo` | Intel geo |
|---|---|---:|---:|---:|---:|---:|---:|
| `run0` (`ctrl`) | `HT=2 CB=1 EN=1 EOL=2` | 63.93 | 105.94 | +0.00% | 98.53 | 161.51 | +0.00% |
| `run1` (`sp1`) | `+ FA_SP_OPT=1` | -0.55% | +0.57% | +0.01% | -1.20% | -1.72% | **-1.46%** |
| `run2` (`cn1`) | `+ FA_CN_OPT=1` | -0.79% | +0.84% | +0.02% | -0.21% | -0.04% | -0.13% |
| `run3` (`en4`) | `FA_EN_OPT=4` (+ `useProduction`) | -0.22% | +0.56% | **+0.17%** | -0.05% | -0.05% | -0.05% |
| `run4` (`ln1`) | `+ FA_LN_OPT=1` | -0.34% | +0.43% | +0.04% | -0.02% | +0.18% | **+0.08%** |
| `run5` (`all`) | `EN=4 SP=1 CN=1 LN=1` | -0.54% | +0.39% | -0.07% | -1.20% | -1.90% | **-1.55%** |

- **Takeaways:**
  - All four PDB-guided AVX2 opts are **100% deterministic** (identical checksums on both hosts) and built cleanly with `-Wall -Wextra -Werror`.
  - **`FA_SP_OPT=1` hurts Intel (`-1.46%`)** — likely AVX2-SSE transition or trampoline/register-spill overhead on Intel's P-cores when called inside the `SpacePlatform::update` loop (`0x28f8082`). **Drop**.
  - **`FA_CN_OPT=1` (`+0.02%` AMD / `-0.13%` Intel)**, **`FA_EN_OPT=4` (`+0.17%` AMD / `-0.05%` Intel)**, and **`FA_LN_OPT=1` (`+0.04%` AMD / `+0.08%` Intel)** are within noise / negligible on these two saves.
  - Confirms the earlier architectural hypothesis: **`FA_EN_OPT=1` (`useDemand` conditional-store skipping)** and **`FA_EOL_OPT=2` (synchronous main-thread 8-list AMAC prefetch)** remain the only large universal wins on 2.1.28.

---

## Exp 12 — Expanded `FA_EOL_OPT` (19 Auto-Discovered Bridges + `PREFETCHW` Mode, `22a53fc`)

- **Idea:** Expanded `FA_EOL_OPT` from 8 bridges (`FA_EOL_OPT=2`) to 16 (`FA_EOL_OPT=4`: +`MiningDrill`, `ConstructionRobot`, `Roboport`, `Loader` (`node_off=0x138`), `Thruster`, `RocketSilo`, `FluidTurret`, `Pump`) and 19 (`FA_EOL_OPT=5`: +`Turret` vcall `vt[0x1290/8]`, `LogisticRobot` custom `logi_pat` 4-call loop with auto-decoded `flag_off=0xd9`, `AgriculturalTower`), plus `FA_EOL_OPT=6` (CPUID-gated `PREFETCHW` on verified dirty lines) and hex `FA_EOL_MASK` ablation support.
- **Offline 2.1.28 decode test (`tests/cases/eol_opt.c`):** `PASS real 2.1.28 offline decode (eol_bridges=19, lrobot_flag=0xd9)`.
- **Smoke (`clux-5M-prom-106`, `1×300`, `FA_STATS=2`):** `20261226T051815Z-0de75809c8b7` (`7/7` complete on both hosts; exact bridge counts confirmed: `n=8, 16, 19, 19, 9, 9, 10`).
- **2-save screen (`clux-5M-prom-106` + `mrx8024-8M-ammo`, `2×1500`, `FA_STATS=0`, vs `ctrl` = `HT=2 CB=1 EN=1 EOL=2`):** `20261226T052111Z-b8b0fc0dcfea` (`28/28` complete on both hosts, `0` failures).

| Run | Flags (vs `ctrl`) | AMD `clux` | AMD `ammo` | AMD geo | Intel `clux` | Intel `ammo` | Intel geo |
|---|---|---:|---:|---:|---:|---:|---:|
| `run0` (`ctrl`) | `HT=2 CB=1 EN=1 EOL=2` (8-list) | 63.31 | 106.60 | +0.00% | 98.55 | 161.53 | +0.00% |
| `run1` (`eol4_16`) | `FA_EOL_OPT=4` (16-list) | +0.34% | -0.90% | -0.28% | -0.03% | -0.61% | -0.32% |
| `run2` (`eol5_19`) | `FA_EOL_OPT=5` (19-list) | +0.53% | -0.42% | +0.05% | +0.13% | -0.35% | -0.11% |
| `run3` (`eol6_19w`) | `FA_EOL_OPT=6` (19-list + `PREFETCHW`) | +0.54% | -0.53% | +0.00% | +0.22% | -0.41% | -0.10% |
| `run4` (`eol_turret`) | `EOL=5 MASK=0x100ff` (8 + `Turret`) | +0.32% | -0.69% | -0.19% | -0.08% | -0.03% | -0.06% |
| `run5` (`eol_logi`) | `EOL=5 MASK=0x200ff` (8 + `LogisticRobot`) | +0.09% | -0.18% | -0.05% | -0.09% | +0.02% | -0.04% |
| `run6` (`eol_drill_thr`) | `EOL=5 MASK=0x011ff` (8 + `MiningDrill` + `Thruster`) | +0.34% | -0.13% | **+0.10%** | +0.04% | +0.02% | **+0.03%** |

- **Takeaways:**
  - The original 8-list **`FA_EOL_OPT=2`** remains the best universal setting.
  - Adding the 11 extra entity loops gives a small positive signal on `clux` (`+0.34%` to `+0.54%` AMD, `+0.13%` to `+0.22%` Intel), offset by a regression on `ammo` (`-0.42%` to `-0.90%` AMD, `-0.35%` to `-0.61%` Intel), leaving geomean flat-to-slightly-negative.
  - `MiningDrill + Thruster` (`0x011ff`) was the only positive geomean on both hosts (`+0.10%` AMD / `+0.03%` Intel), within noise.
  - `PREFETCHW` (`FA_EOL_OPT=6`) offered no measurable gain over regular read prefetch (`FA_EOL_OPT=5`).

---

## Exp 13 — `FA_AC_OPT` (`SpacePlatform::prospectChunksToCollector` AVX2 4-Wide Detour)

- **Idea:** Auto-discover and replace `SpacePlatform::prospectChunksToCollector(AsteroidCollector&)` with either a scalar C reference (`FA_AC_OPT=2`) or a 4-wide AVX2 no-FMA implementation (`FA_AC_OPT=1`), reading `QualityPrototype::indexToPrototype` from the RIP-relative `mov` instruction.
- **Diagnostic probe (`clux-5M-prom-106`, `1×500`, Intel, `FA_STATS=2`):** `20261226T074852Z-8e8a3c9400aa`
  - Auto-discovery: `ac:on=1(v=1,flg=0x6e,cb=0x160,ch=0xb0/0xb8,pos=0x20,spd=0x30,pspd=0x2e0,ctr=0x1b8)`.
  - Exact determinism match: both `mode=2` (scalar) and `mode=1` (AVX2) executed `calls=5 chunks=1583 hits=335` (`rej1_blk=15, rej2_blk=151` in AVX2).
  - Cycles: `mode=2` = `136,604` (`86.3 cyc/chunk`, `95.53 UPS`), `mode=1` = `391,704` (`247.4 cyc/chunk`, `94.69 UPS`, `-0.87%`).
- **Takeaway:** `< 0.001%` of tick time on `clux`; 4-save sweep skipped and the standalone `AC_OPT` branch removed.

---

## Exp 14 — `FA_COLOC_OPT` (Constructor-Scoped Vertical `[Parent | Child]` Entity Co-Location)

- **Idea:** Wrap 5 auto-discovered `InstanceLoader` `__invoke` entry points (`AssemblingMachine`, `Furnace`, `Lab`, `Inserter`, `AsteroidCollector`) and place strict 1:1 owned children (`Inventory::resizeData`, `ElectricEnergySourcePrototype::createInternal`, `EnergySourcePrototype::loadInstance`) immediately behind their parent inside 256 KiB fused blocks (`KIND_FUSED_HEAD=5` / `KIND_FUSED_TAIL=6`), keeping `sizeof(PageMeta) == 32` and `sizeof(Arena) == 64`. Excludes `ControlBehavior`.
- **Diagnostic probe (`dmb_abucnasty`, `1×500`, Intel, `FA_STATS=2`):** `20261226T075326Z-2fe7a774aee6`
  - `coloc:on=1(mode=1,mask=0x1f,l=11111,c=111)`, 0 skipped, **0 leaked blocks** on exit (`asm=20433/71571`, `furn=2850/11340`, `lab=3964/12668`, `ins=99969/97092`, `acoll=406/3194`).
- **4-save screen (`2×1500`, `FA_STATS=0`, both hosts, vs `CB_OPT=2 + HUGE_TEXT=2`):** `20261226T075554Z-28e3fb1a7dfd` (`32/32` per host)

| Run | Flags | AMD geo | AMD (`clux` / `abucnasty` / `ammo` / `8M-prom`) | Intel geo | Intel (`clux` / `abucnasty` / `ammo` / `8M-prom`) |
|---|---|---:|---|---:|---|
| `run1` | `FA_COLOC_OPT=1` (all 5) | +0.36% | -0.24% / +0.15% / +0.68% / +0.83% | -0.35% | -0.03% / -0.29% / -0.66% / -0.41% |
| `run2` | `FA_COLOC_OPT=2` (excl. Inserter) | +0.43% | +0.06% / +0.25% / +0.60% / +0.80% | -0.15% | +0.05% / -0.03% / -0.56% / -0.05% |
| `run3` | `FA_COLOC_OPT=3` (`Asm+Furn+Lab`) | **+0.73%** | +0.46% / +0.44% / +0.72% / **+1.29%** | **+0.07%** | +0.40% / +0.07% / -0.25% / +0.07% |

- **Takeaway:** `FA_COLOC_OPT=3` is a universal win (decay-free, 0 leaked blocks); kept on its own `COLOC_OPT` branch off `RC`.

---

## Stacked Winners Comparison (`FA_COLOC_OPT=3` on top of `EN_OPT=1 + EOL_OPT=2`)

- **Previous session:** `20261226T054527Z-eb02f441140a` (`f306bb9`, `2×1500` ticks, all 4 saves, `--tests none --perf none --timings none`).
- **New session:** `20261226T083415Z-3a63bd42e49f` (`eafb6e9`, `2×1500` ticks, all 4 saves, `--tests none --perf none --timings none`).
- **Fix applied before run (`eafb6e9`):** In `src/fa_factorio.c`, moved `else if (cfg_coloc_opt > 0)` to the end of the `if / else if` chain in `fa_factorio_discover()` because it previously shadowed `fa_eol_syms.*` whenever `FA_COLOC_OPT > 0`. Smoke check (`20261226T083326Z-5c9b7f04fd9c`, Intel `clux`, `1×300`, `FA_STATS=2`) confirmed all 5 active together (`htext=2(60M)`, `cb=1(on=1)`, `en=1(on=1)`, `eol_opt=2(n=8)`, `coloc:on=1(mode=3,mask=0x7,l=11111,c=111)`, `0` leaked blocks).
- **Checksums:** 100% identical across both sessions (`clux=4212373921`, `abucnasty=1560402840`, `ammo=1524464054`, `8M-prom=764029196`).

### Geomean Delta vs `baseline` (`run0` of `20261226T054527Z-eb02f441140a`)

| Config | AMD Geomean | AMD `clux` / `abucnasty` / `ammo` / `8M-prom` | Intel Geomean | Intel `clux` / `abucnasty` / `ammo` / `8M-prom` |
|---|---:|---|---:|---|
| `baseline` | `+0.00%` | `+0.00 / +0.00 / +0.00 / +0.00` | `+0.00%` | `+0.00 / +0.00 / +0.00 / +0.00` |
| `CB_OPT=1 HT=2` | `+1.89%` | `+1.16 / +3.62 / +1.53 / +1.28` | `+2.85%` | `+1.48 / +4.15 / +4.19 / +1.61` |
| `CB_OPT=2 HT=2` | `+2.24%` | `+1.24 / +3.61 / +2.48 / +1.65` | `+2.14%` | `+1.60 / +2.77 / +2.71 / +1.48` |
| `EN_OPT=1 EOL_OPT=2` | `+3.98%` | `+2.79 / +6.20 / +4.38 / +2.57` | `+2.31%` | `+2.26 / +3.03 / +1.99 / +1.94` |
| `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2` | `+6.45%` | `+4.03 / +10.47 / +7.28 / +4.13` | `+4.92%` | `+3.60 / +6.89 / +5.81 / +3.41` |
| `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2` | **`+6.71%`** | `+4.10 / +10.60 / +7.91 / +4.36` | `+4.37%` | `+3.64 / +5.74 / +4.68 / +3.46` |
| `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2 COLOC_OPT=3` | `+6.44%` | `+4.60 / +9.85 / +7.06 / +4.32` | **`+4.95%`** | `+3.77 / +6.72 / +5.84 / +3.52` |
| `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2 COLOC_OPT=3` | `+6.62%` | `+4.11 / +10.41 / +7.66 / +4.42` | `+4.36%` | `+3.73 / +5.70 / +4.57 / +3.45` |

### Incremental Impact of `FA_COLOC_OPT=3`
- On `CB_OPT=1`: AMD **`-0.01%`** (`+0.55 / -0.56 / -0.21 / +0.18`), Intel **`+0.03%`** (`+0.16 / -0.16 / +0.02 / +0.11`).
- On `CB_OPT=2`: AMD **`-0.08%`** (`+0.01 / -0.17 / -0.23 / +0.06`), Intel **`-0.01%`** (`+0.09 / -0.03 / -0.11 / -0.01`).
- **Takeaway:** Although `FA_COLOC_OPT=3` gave `+0.73%` AMD / `+0.07%` Intel over `CB_OPT=2 + HT=2` alone, stacking it on top of `EN_OPT=1 + EOL_OPT=2` is flat within noise (`-0.08%` to `+0.03%`) because `EOL_OPT=2`'s synchronous AMAC prefetcher already covers much of the same entity/child cache-miss latency.
- **Best universal stack:** **`CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2`** (`+6.45%` AMD / `+4.92%` Intel). On AMD-only tuning, `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2` peaks at **`+6.71%`**.

---

## Exp 15 — `FA_EN_SPARSE` (Sparse Full-Power Energy Updates, `c7b0bb1`) — **Keep (massive universal win)**

- **Idea:** From `IDEAS.md` §1. Wrap `ElectricNetworkManager::update(uint32_t)` to scope a per-thread, `mmap`-backed pending-group hash table and compact 32-bit change log (`(blk << 4) | mask`). During `ElectricSourceGroup::getDemand()`, predict factor-1.0 changed lanes in registers using native x86 FP operand order (`maxpd(0, buf - drain)`, `minpd(bsz, t2 + limit)`). During `ElectricSourceGroup::useDemand()`, when `factor == 1.0` and params match within the same owning update and changed blocks `<= FA_EN_SPARSE_THRESH` (default `25%`), replay only the changed blocks/lanes with `prefetch` 20 entries ahead instead of rereading the entire source array. Falls back to dense `FA_EN_OPT` otherwise.
- **Unit test (`tests/cases/en_sparse.c`):** `PASS en_sparse` (sizes `0..1024`, limits `DBL_MAX / 5.0 / 0.0`, drains `0 / 0.1 / 2000`, `drainApplied` `0/1`, factors `0 / 1e-9 / 1e-8 / 0.5 / 1.0`, edge floats, interleaved multi-group, deliberate in-place mutation caught by `FA_EN_SPARSE=2`).
- **Stage A — Intel diagnostic & correctness probe (`1×300`, all 4 saves, `FA_STATS=2`):** `20261226T093215Z-692a68f9c640`
  - **Checksums:** 100% match on all 4 saves (`clux=4111175224`, `abucnasty=1547662711`, `ammo=2780132466`, `8M-prom=2211418518`).
  - **Verification (`FA_EN_SPARSE=2`):** **`verify_mismatch=0`**, `dup=0`, `unc=0`, `fb_param=0` across all 4 saves (**333,288 groups / 48,213,272 4-wide blocks**).
  - **Replay coverage (`FA_EN_SPARSE=1`, `th=25`):**
    - `clux`: `5.12M / 7.19M` blocks (`71.2%`), `386K` changed (`7.5%`) — `+1.05%` UPS
    - `abucnasty`: `15.00M / 17.11M` blocks (`87.7%`), `438K` changed (`2.9%`) — **`+6.78%`** UPS
    - `ammo`: `10.48M / 11.85M` blocks (`88.5%`), `460K` changed (`4.4%`) — **`+4.94%`** UPS
    - `8M-prom`: `8.84M / 12.07M` blocks (`73.3%`), `637K` changed (`7.2%`) — `+1.29%` UPS
  - Geomean on Intel probe: **`+3.49%`** on top of `HT=2 CB=1 EN=1 EOL=2`.
- **Stage B — 4-config 2-save screen (`2×1500`, `abucnasty` + `ammo`, `FA_STATS=0`, both hosts):** `20261226T093650Z-a063b6d9ce21` (`16/16` per host, `0` failures; checksums `abucnasty=1560402840`, `ammo=1524464054`).

| Run | Flags (vs `rc_cb1_ht2`) | AMD Geomean | AMD `abucnasty` / `ammo` | Intel Geomean | Intel `abucnasty` / `ammo` |
|---|---|---:|---|---:|---|
| `run0` | `CB_OPT=1 HT=2` | `+0.00%` | `90.30 / 103.24` | `+0.00%` | `136.00 / 160.23` |
| `run1` | `CB_OPT=1 HT=2 EN_SPARSE=1` | **`+4.34%`** | `+5.56% / +3.13%` | **`+3.65%`** | `+4.79% / +2.52%` |
| `run2` | `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2` | `+5.58%` | `+6.96% / +4.22%` | `+2.03%` | `+2.49% / +1.58%` |
| `run3` | **`CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1`** | **`+8.21%`** | **`+8.37% / +8.04%`** | **`+5.34%`** | **`+6.59% / +4.10%`** |

- **Incremental gain over `HT=2 CB=1 EN=1 EOL=2`:**
  - **AMD:** **`+2.49%` geomean** (`+1.32%` `abucnasty`, `+3.67%` `ammo`)
  - **Intel:** **`+3.24%` geomean** (`+4.00%` `abucnasty`, `+2.48%` `ammo`)
- **AMD `FA_CB_OPT=2` confirmation (`2×1500`, `abucnasty` + `ammo`, `FA_STATS=0`, `16/16`):** `20261226T094903Z-8895cb968e39` (checksums match: `abucnasty=1560402840`, `ammo=1524464054`).

| Run | Flags (vs `rc_cb2_ht2`) | AMD Geomean | AMD `abucnasty` / `ammo` |
|---|---|---:|---|
| `run0` | `CB_OPT=2 HT=2` | `+0.00%` | `90.51 / 102.27` |
| `run1` | `CB_OPT=2 HT=2 EN_SPARSE=1` | **`+5.13%`** | `+4.92% / +5.33%` |
| `run2` | `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2` | `+6.60%` | `+6.93% / +6.27%` |
| `run3` | **`CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1`** | **`+8.47%`** | **`+8.45% / +8.49%`** |

  - Incremental gain over `HT=2 CB=2 EN=1 EOL=2`: AMD **`+1.75%` geomean** (`+1.42%` `abucnasty`, `+2.09%` `ammo`).
- **Decision:** Massive universal win (far exceeds the `+0.6%` standalone branch bar). Cut standalone `EN_SPARSE` branch off `RC`.

---

### Exp 16 — `FA_RADAR_OPT`: BMI2 `PDEP` replacement for `Chart::beingProcessed`
- **Commit:** `e7f916a` (`src/fa_radar.c`, `tests/cases/radar_opt.c`, `src/fa_factorio.c`, `src/fa_alloc.c`, `src/fa_types.h`).
- **Goal:** Replace the 8-load `Util::mortonTable` lookup in `_ZNK5Chart14beingProcessedERK13ChunkPosition` (`0x295d4b0`, 186 B, verified ABI `RDI=begin, RSI=end, EDX=x, ECX=y -> AL`) with two hardware BMI2 `PDEP` deposits (`0x5555555555555555` and `0xaaaaaaaaaaaaaaaa`) and an early `begin == end` check.
- **Modes:** `FA_RADAR_OPT=1` (in-place 84 B zero-stack BMI2 stub), `2` (diagnostic `rdtsc` + exactness verifier via trampoline), `3` (detour `jmp` to C BMI2).
- **Unit tests:** `PASS radar_opt (stub_len=84)` — bit-by-bit Morton key equivalence over `[-150, 150]^2`, signed extrema, and 1M random pairs; lookup equivalence across word counts `1..1024`, empty vectors, and explicit upper-32-bit garbage in `rdx`/`rcx`; decoder negative checks.
- **Stage A — Intel diagnostic & mode probe (`20261226T101107Z-7f9b9384a1d6`, `1×300`, `ammo` + `8M-prom`, `FA_STATS=2`):**
  - `radar:v=1(on=1,len=186)`, co-active with `htext=2 cb=1 en=1 eol_opt=2(n=8) ensp=1(on=1,th=25)`.
  - `ammo`: `calls=20,624,400`, `empty=2,362`, `oob=18,684`, `hits=339,447`, **`mismatch=0`**, **`orig_cyc=47.4 → bmi2_cyc=19.8`** (2.39× faster).
  - `8M-prom`: `calls=19,314,600`, `empty=2,523`, `oob=46,855`, `hits=705,918`, **`mismatch=0`**, **`orig_cyc=49.8 → bmi2_cyc=19.8`** (2.52× faster).
  - Mode 1 (in-place): `+1.68%` geomean (`ammo +2.35%`, `8M-prom +1.02%`) vs mode 3 (detour): `+1.44%` (`ammo +2.11%`, `8M-prom +0.78%`).
- **Stage B — `CB_OPT=1` 4-config 2-save screen (`20261226T101445Z-35781500b0fd`, `2×1500`, `ammo` + `8M-prom`, `FA_STATS=0`):**

| Run | Config | AMD Geomean | AMD `ammo` / `8M-prom` | Intel Geomean | Intel `ammo` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run0` | `CB_OPT=1 HT=2` | `+0.00%` | `102.38 / 40.63` | `+0.00%` | `160.22 / 62.16` |
| `run1` | `CB_OPT=1 HT=2 RADAR_OPT=1` | **`+1.15%`** | `+1.51% / +0.79%` | **`+1.67%`** | `+2.50% / +0.85%` |
| `run2` | `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1` | `+5.78%` | `+7.96% / +3.64%` | `+3.38%` | `+4.20% / +2.58%` |
| `run3` | **`CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1 RADAR_OPT=1`** | **`+6.79%`** | **`+9.61% / +4.04%`** | **`+5.25%`** | **`+6.87% / +3.65%`** |

  - Incremental gain over `run2` (`stack_cb1`): **AMD `+0.96%`**, **Intel `+1.81%`**.
- **Stage C — AMD `CB_OPT=2` stacked confirmation (`20261226T102820Z-4653d698e7fa`, `2×1500`, `ammo` + `8M-prom`, `FA_STATS=0`):**

| Run | Config | AMD Geomean | AMD `ammo` / `8M-prom` |
|---|---|---:|---|
| `run0` | `CB_OPT=2 HT=2` | `+0.00%` | `101.77 / 40.57` |
| `run1` | `CB_OPT=2 HT=2 RADAR_OPT=1` | **`+1.45%`** | `+1.90% / +0.99%` |
| `run2` | `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1` | `+7.38%` | `+10.97% / +3.90%` |
| `run3` | **`CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1 RADAR_OPT=1`** | **`+8.66%`** | **`+12.83% / +4.64%`** |

  - Incremental gain over `run2` (`stack_cb2`): **AMD `+1.19%`**.
- **Decision:** Clear universal win on both AMD and Intel (far exceeds `+0.6%` standalone branch bar). Cut standalone `RADAR_OPT` branch off `RC`.

---

### Exp 17 — `FA_PHASE_OPT`: Dedicated 704-byte phased Inserter arena
- **Commit:** `c99079c` (`src/fa_phase.c`, `tests/cases/phase_opt.c`, `src/fa_types.h`, `src/fa_pool.c`, `src/fa_factorio.c`, `src/fa_eol.c`, `src/fa_alloc.c`).
- **Goal:** Isolate 704 B (`0x2c0`) Inserter allocations from `InstanceLoader<Inserter>` (`0x34579f0`) and `InserterPrototype::createInternal` (`0x1c44ac0`) into a dedicated arena with a selectable intra-cache-line phase shift (`0`, `16`, `32`, or `48` B) to eliminate the split store at `+0x1bc..+0x1c3` and pack movement fields (`+0x228..+0x25f`) into one line. Also added `FA_PHASE_EOL_PF=1` (optional `+0x2a0` prefetch in `eol_inserter_impl`) and `FA_PHASE_DIAG=1` (layout/distance sampler).
- **Unit tests:** `PASS phase_opt` (`FA_SYM=1` and `FA_SYM=0`), offline decoder verified against exact Factorio 2.1.28 `InstanceLoader` and `createInternal` bytes; `check_prologue.sh` `ok` on both `.so`.
- **Stage A — Intel diagnostic & phase sweep (`20261226T180205Z-91c1b60783e8`, `1×300`, `clux` + `8M-prom`, `FA_STATS=2`, stacked on `HT=2 CB=1 EN=1 EOL=2 EN_SPARSE=1 RADAR_OPT=1`):**
  - `phase:v=1(on=1,sz=704,aid=59,cr=1)` — **100% arena coverage** (`clux`: `2,494,034/2,494,034`, `loader=69,763`, `create=0`; `8M-prom`: `3,114,407/3,114,407`, `loader=162,936`, `create=0`) and **100% exact `mod64`** placement across all phases.
  - **Electric & moving fraction:** 100% electric (`es=[0, all, 0, 0, 0, 0]`); active moving flag `61.7%` (`clux`), `57.4%` (`8M-prom`).
  - **Successor distances:** `clux` `str(704B)=8.1%`, `<=64KiB=33.5%`, `<=2MiB=28.2%`, `>2MiB=30.0%`; `8M-prom` `str(704B)=9.4%`, `<=64KiB=31.2%`, `<=2MiB=30.5%`, `>2MiB=28.8%`.
  - Geomean vs `run0` (`diag_off`): `phase0` `-0.09%`, **`phase16` `+0.32%`** (`+0.36% / +0.27%`), `phase32` `-0.35%`, `phase48` `+0.02%`, `phase32_2a0` `-0.08%`.
- **Stage B — `CB_OPT=1` two-host screen (`20261226T180618Z-c1d00a126235`, `2×1500`, `clux` + `8M-prom`, `FA_STATS=0`, `amd` + `intel`):**

| Run | Config | AMD Geomean | AMD `clux` / `8M-prom` | Intel Geomean | Intel `clux` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run0` | `CB_OPT=1 HT=2` | `+0.00%` | `62.45 / 40.57` | `+0.00%` | `96.81 / 62.08` |
| `run1` | `CB_OPT=1 HT=2 PHASE_OPT=16` | `-0.19%` | `-0.45% / +0.08%` | `-0.03%` | `-0.13% / +0.07%` |
| `run2` | `stack_cb1` (`EN=1 EOL=2 ENSP=1 RADAR=1`) | `+3.75%` | `+3.15% / +4.35%` | `+3.17%` | `+2.73% / +3.60%` |
| `run3` | `stack_cb1 + PHASE_OPT=16` | `+3.67%` | `+3.15% / +4.20%` | `+3.18%` | `+2.70% / +3.66%` |
| `run4` | `stack_cb1 + PHASE_OPT=1` (phase +0) | `+3.76%` | `+3.11% / +4.42%` | `+3.27%` | `+2.85% / +3.70%` |

  - Incremental `phase16` over `stack_cb1`: **AMD `-0.08%`**, **Intel `+0.01%`**.
  - Incremental `phase0` (arena specialization only) over `stack_cb1`: **AMD `+0.01%`**, **Intel `+0.10%`**.
- **Decision:** Flat / null result — does not qualify for AMD `CB_OPT=2` confirmation or a standalone branch off `RC`. Real-game Inserter traversal is far more scattered than the sequential/grouped-64 synthetic harness (~58% of hops exceed 64 KiB, only 8–9% are stride-adjacent). Kept opt-in behind `FA_PHASE_OPT=0` on `2.1.28-experiemental`.

---

## Best-Stack Full-Save Profile (`2×1500`, All 4 Saves, Differential Mode)

- **Config:** `FA_HUGE_TEXT=2 FA_EN_OPT=1 FA_EOL_OPT=2 FA_EN_SPARSE=1 FA_RADAR_OPT=1 FA_STATS=2`, with `FA_CB_OPT=2` on AMD and `FA_CB_OPT=1` on Intel. `--perf basic,cache,tlb,huge-pages --perf-mode differential --short-ticks 500 --ticks 1500 --repetitions 2 --timings all --tests none`.
- **Sessions:**
  - **AMD (`CB_OPT=2`):** `20261226T183831Z-004230480946` (`16/16`, `checksum=match`, `0` failures; `whole` reference: `20261226T182455Z-a4a3013a2821`).
  - **Intel (`CB_OPT=1`):** `20261226T184842Z-e7a950f8d53f` (`16/16`, `checksum=match`, `0` failures; `whole` reference: `20261226T183116Z-858ced310569`).

| Save | AMD UPS (CV) | AMD `wholeUpdate` mean / p50 / p95 / p99 (ms) | Intel UPS (CV) | Intel `wholeUpdate` mean / p50 / p95 / p99 (ms) |
|---|---:|---:|---:|---:|
| `clux-5M-prom-106` | `63.99` (`0.22%`) | `15.62 / 14.53 / 20.31 / 23.70` | `98.10` (`0.07%`) | `10.19 / 9.36 / 13.59 / 15.83` |
| `dmb_abucnasty_2026_08_28` | `98.75` (`0.57%`) | `10.12 / 9.97 / 10.94 / 11.75` | `142.15` (`0.05%`) | `7.03 / 6.94 / 7.44 / 7.79` |
| `mrx8024-8M-ammo` | `114.74` (`0.46%`) | `8.71 / 8.46 / 9.83 / 10.85` | `167.73` (`0.16%`) | `5.96 / 5.79 / 6.60 / 7.17` |
| `mrx8024-8M-prom` | `41.92` (`0.05%`) | `23.84 / 23.15 / 27.95 / 29.60` | `63.54` (`0.21%`) | `15.73 / 15.23 / 18.62 / 19.83` |

### Differential Perf Counters (`(1500 - 500) / 1000` per tick)

| Save | Host | `cyc/t` | `ins/t` | IPC | BrMiss | CacheMiss | L1dMiss | `dTLBm/t` / `iTLBm/t` |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | AMD / Intel | 147.9M / 137.0M | 100.8M / 95.2M | **0.681 / 0.695** | 2.22% / 2.19% | 33.8% / 66.2% | 8.79% / n/a | 2.3k/1.5k / n/a |
| `dmb_abucnasty_2026_08_28` | AMD / Intel | 142.4M / 153.7M | 68.0M / 72.8M | **0.477 / 0.474** | 2.73% / 2.78% | 45.1% / 75.1% | 8.14% / n/a | 1.8k/1.1k / n/a |
| `mrx8024-8M-ammo` | AMD / Intel | 111.0M / 114.8M | 55.4M / 51.8M | **0.499 / 0.451** | 2.50% / 2.75% | 47.6% / 73.3% | 8.34% / n/a | 2.0k/1.1k / n/a |
| `mrx8024-8M-prom` | AMD / Intel | 221.3M / 212.8M | 148.8M / 148.3M | **0.672 / 0.697** | 2.09% / 2.06% | 34.9% / 71.0% | 8.29% / n/a | 2.6k/1.5k / n/a |

### Top Phase & Entity Share (% of `wholeUpdate`, `ticks=1500`)
- **`clux-5M-prom-106`:** `entityUpdate` 61.9% AMD / 61.8% Intel (`Inserter` 18.8%/18.9%, `AsteroidCollector` 10.6%/11.2%, `Asteroid` 6.8%/5.6%, `AssemblingMachine` 6.7%/6.7%, `Projectile` 5.2%/5.5%), `controlBehavior` 7.6%/6.9%, `transportLines` 6.3%/6.5%, `spacePlatforms` 4.7%/5.2%, `electricNetwork` 4.2%/5.3%.
- **`dmb_abucnasty_2026_08_28`:** `entityUpdate` 46.8%/43.8% (`Inserter` 15.8%/14.8%, `AssemblingMachine` 8.9%/8.2%, `Furnace` 7.8%/7.8%), `controlBehavior` 18.4%/20.3%, `electricNetwork` 11.0%/12.2%, `transportLines` 7.6%/7.4%, `fluidFlow` 5.3%/4.7%.
- **`mrx8024-8M-ammo`:** `entityUpdate` 46.1%/44.8% (`Inserter` 12.8%/11.5%, `Radar` 9.4%/10.8%, `chartUpdate` 7.9%/7.3%, `AssemblingMachine` 6.9%/6.4%, `Furnace` 4.1%/3.8%), `controlBehavior` 15.8%/17.1%, `electricNetwork` 9.1%/9.9%, `transportLines` 7.1%/6.9%.
- **`mrx8024-8M-prom`:** `entityUpdate` 62.0%/61.9% (`Inserter` 14.6%/14.2%, `AsteroidCollector` 10.4%/10.8%, `Asteroid` 6.9%/5.6%, `AssemblingMachine` 6.3%/6.3%, `Projectile` 5.0%/5.2%, `Furnace` 4.2%/4.7%, `Radar` 3.2%/4.0%), `controlBehavior` 8.3%/8.0%, `transportLines` 5.4%/5.9%, `spacePlatforms` 4.8%/5.3%.

- **Notes:** Differential mode strips loading overhead and shows true steady-state memory boundedness (`IPC` drops from ~1.0–1.3 whole-run to **`0.45–0.70`**, AMD `L1dMiss` rises to **`8.1–8.8%`**). All 4 perf profiles were collected together, so counters were still multiplexed (`minRun%` 19.0% AMD / 8.0% Intel); AMD also flagged `LLC-load-misses:u` unavailable.

---

### Exp 18 — `FA_EOL_TRACE`: Predictive Inserter visit-order prefetching
- **Source idea:** `~/tmp/IDEAS.md` §14 (`FA_EOL_TRACE`).
- **Design:** Default-off variant of the `FA_EOL_OPT` Inserter bridge (`src/fa_eol_trace.c`) that records the live visit order (`Inserter` body + `energySource` pool offsets) into a fixed pre-allocated 16 MiB double-buffer pool and issues validated read prefetches `lead` visits ahead (`8` or `4`) while keeping the live intrusive-list iterator as the sole authority on simulation.
  - Hard safety invariants: never dereferences or chases recorded addresses; validates `off <= pool_size - span` and `slice_state[s] == 2` across start/end 1 GiB slices before every prefetch; never wraps at list boundaries; invalidates on `Surface::load` generation bump, `iter_ptr` identity change, skipped epoch, overflow, or reentrancy.
  - Modes: `0`=off, `1`=guarded lead 8, `2`=record-only + EOL2 hints, `3`=guarded lead 4, `4`=unguarded lead 8, `5`=guarded lead 8 + adaptive cooldown (skip 32 passes after 2 consecutive reverts).
- **Unit tests:** `PASS eol_trace` (`FA_SYM=1` and `FA_SYM=0`), `check_prologue.sh` `ok` on both `libfactorio_alloc.so` and `libfactorio_alloc_portable.so`.
- **Stage A1 — Intel diagnostic telemetry (`20261226T193000Z-6a81d2519d06`, `1×300`, all 4 saves, `FA_STATS=2`, stacked on `HT=2 CB=1 EN=1 EOL=2 EN_SPARSE=1 RADAR_OPT=1`):**
  - Clean activation on all 4 saves: `eol_tr:on=1,ld=1`, `ext=[0,0]`, `full=0`, `pf_skip=0`, `inval_ident=0`, `reentrant=0`, `es_chg=0`.

| Save | Lists | `max_len` | Pool used / 1M | Exact % | `±1` % | `±4` % | `miss>4` % | Reverted passes (mode 1) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 25 | 27,980 | 184,320 | 1.1% | 2.0% | 5.5% | **89.4%** | `2,510 / 3,005` (`83.5%`) |
| `dmb_abucnasty_2026_08_28` | 22 | 73,897 | 401,408 | 2.7% | 1.8% | 3.9% | **85.3%** | `1,407 / 2,099` (`67.0%`) |
| `mrx8024-8M-ammo` | 20 | 49,166 | 270,336 | 2.2% | 3.0% | 5.7% | **83.2%** | `1,474 / 2,375` (`62.1%`) |
| `mrx8024-8M-prom` | 28 | 49,576 | 303,104 | 1.8% | 2.5% | 5.9% | **87.0%** | `3,020 / 4,122` (`73.3%`) |

- **Stage A2 — Intel mode ablation (`20261226T193316Z-6e2d7f9734b1`, `1×600`, `clux` + `8M-prom`, `FA_STATS=0`, `--timings all`):**

| Run | Mode | `clux` UPS (Delta) | `8M-prom` UPS (Delta) | Intel Geomean | `Inserter` ms/t (`clux` / `8M-prom`) |
|---|---|---:|---:|---:|---|
| `run0` | `ctrl_eol2` (`FA_EOL_TRACE=0`) | `97.74` (`+0.00%`) | `62.97` (`+0.00%`) | **`+0.00%`** | `1.9490 (+0.00%)` / `2.2769 (+0.00%)` |
| `run1` | `trace2_record_only` (`FA_EOL_TRACE=2`) | `97.71` (`-0.03%`) | `62.71` (`-0.41%`) | **`-0.22%`** | `1.9632 (+0.73%)` / `2.3093 (+1.42%)` |
| `run2` | `trace1_guard8` (`FA_EOL_TRACE=1`) | `97.42` (`-0.32%`) | `62.71` (`-0.40%`) | **`-0.36%`** | `1.9913 (+2.17%)` / `2.3362 (+2.60%)` |
| `run3` | `trace3_guard4` (`FA_EOL_TRACE=3`) | `97.42` (`-0.33%`) | `62.80` (`-0.27%`) | **`-0.30%`** | `1.9891 (+2.06%)` / `2.3372 (+2.65%)` |
| `run4` | `trace4_unguard8` (`FA_EOL_TRACE=4`) | `95.75` (`-2.03%`) | `62.07` (`-1.42%`) | **`-1.73%`** | `2.1489 (+10.25%)` / `2.4672 (+8.36%)` |
| `run5` | `trace5_cool8` (`FA_EOL_TRACE=5`) | `97.82` (`+0.09%`) | `62.86` (`-0.17%`) | **`-0.04%`** | `1.9551 (+0.31%)` / `2.2913 (+0.63%)` |

- **Decision:** Negative / null — **do not enable, skip Stage B/C, no standalone branch.** Real-world Inserter lists shift constantly from tick-to-tick activation/deactivation (`83–89%` of visits miss the `±4` index window). Unguarded lead-8 regresses `-1.73%`; guarded lead-8 reverts `62–84%` of passes (`-0.36%`); adaptive cooldown (`mode 5`) recovers back to pure EOL2 (`-0.04%`). Kept opt-in (`FA_EOL_TRACE=0`) on `2.1.28-experiemental`.

---

### Exp 19 — `FA_CB_INS`: Evaluate simple `InserterControlBehavior` controls once in `fa_cb.c`
- **Commits:** `cb7e381` (initial §15 v1/diag/ext), `3543e6b` (fix Factorio 2.1 wire-flag default + dual-wire/`nocirc`/`stk` extension).
- **Files:** `src/fa_cb.c`, `src/fa_factorio.c`, `src/fa_sym.c`, `src/fa_types.h`, `src/fa_alloc.c`, `tests/cases/cb_ins.c`, `tests/lib/fa_test_cb.c`.
- **Goal:** Inside `ControlBehaviorManager::update` (`src/fa_cb.c` dispatch + drain loop), evaluate simple `InserterControlBehavior` controls once instead of running the repeated checks in `InserterControlBehavior::update` + `GenericOnOffControlBehavior::computeOnOffState`. All addresses, vtable identity (`_ZTV23InserterControlBehavior` secondary slot `-512`), thunk adjustment, comparator jump table, and struct offsets are dynamically discovered and machine-code verified.
- **Modes (`FA_CB_INS`):** `0`=off, `1`=strict §15 v1 (red-only active net, `cmp==0`, `vlen<=9`, no stack/filter/hand/logistics), `2`=diagnostic telemetry + 568-byte shadow exactness verifier, `3`=extended (dual-wire wrapping sum, all 6 comparators, arbitrary vector length with binary search for `n>=10`, `nocirc`, quiet `filt`/`stk`, active unchanged `stk`), `4`=extended + per-batch heterogeneity bypass (after 2 consecutive rejections in a batch).
- **Unit tests:** `detours_cb: ok`, `cb_ins: ok` under `libfa_test.so` (`FA_SYM=1` and `FA_SYM=0`); `make`, `make portable`, and `check_prologue.sh` passed cleanly with `-Wall -Wextra -Werror`.
- **Stage A1a — Initial Intel diag (`20261226T201026Z-ffa38d1dacce`, `1×300`, all 4 saves, `FA_STATS=2`):**
  - Clean discovery (`cb_ins:req=2,v=1,on=1`) and `shadow_mismatch=0` across `10,666` checked items, but **0.0% eligible** because Factorio 2.1 sets both `readFromRed` (`+0x29`) and `readFromGreen` (`+0x2a`) to `1` even with only one wire connected (`wboth` rejected `92.6%` `clux`, `76.1%` `abucnasty`, `39.1%` `ammo`, `41.2%` `8M-prom`). Also revealed `stk` (`+0x228==1`: `46.6%` `ammo`, `44.8%` `8M-prom`, `10.4%` `abucnasty`) and `nocirc` (`+0x1b8==0`: `6.3–11.8%`).
- **Stage A1b — Updated Intel diag + 568-byte shadow verifier (`20261226T201540Z-4903bdd20bbf`, `1×300`, all 4 saves, `FA_STATS=2`, stacked on `HT=2 CB=1 EN=1 EOL=2 EN_SPARSE=1 RADAR_OPT=1`):**

| Save | `ins` / CB items | `v1_elig` | `ext_elig` | `sum_ins` / `maxw_ext` CB cyc | `100%`-elig batches | `shadow` / `mm` |
|---|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | `76.0%` | `64.4%` | **`96.6%`** | `65.5% / 63.1%` | `121,387 / 185,100` (`65.6%`) | `8,698,100 / 0` |
| `dmb_abucnasty_2026_08_28` | `79.0%` | `40.0%` | **`96.5%`** | `66.6% / 64.6%` | `231,587 / 404,100` (`57.3%`) | `20,139,070 / 0` |
| `mrx8024-8M-ammo` | `79.3%` | `11.8%` | **`98.9%`** | `74.6% / 73.6%` | `259,010 / 325,200` (`79.6%`) | `16,323,955 / 0` |
| `mrx8024-8M-prom` | `77.5%` | `12.1%` | **`98.3%`** | `68.2% / 67.3%` | `228,384 / 345,900` (`66.0%`) | `16,871,534 / 0` |

  - **Total verified:** `62,032,659` live `InserterControlBehavior::update` calls with **`0` byte or `mt_out` mismatches**.
- **Stage A2 — Intel mode ablation (`20261226T201744Z-3f7814608768`, `1×600`, `abucnasty` + `ammo`, `FA_STATS=0`, `--timings all`):**

| Run | Mode | `abucnasty` UPS (Delta) | `ammo` UPS (Delta) | Intel Geomean | `controlBehaviorUpdate` ms/t (`abucnasty` / `ammo`) |
|---|---|---:|---:|---:|---|
| `run0` | `ctrl_ins0` (`FA_CB_INS=0`) | `141.20` (`+0.00%`) | `163.94` (`+0.00%`) | **`+0.00%`** | `1.4041 (+0.00%)` / `1.0004 (+0.00%)` |
| `run1` | `cb_ins1_v1` (`FA_CB_INS=1`) | `141.34` (`+0.10%`) | `163.55` (`-0.24%`) | **`-0.07%`** | `1.4004 (-0.27%)` / `1.0069 (+0.65%)` |
| `run2` | `cb_ins3_ext` (`FA_CB_INS=3`) | `141.17` (`-0.02%`) | `163.91` (`-0.02%`) | **`-0.02%`** | `1.4033 (-0.06%)` / `1.0008 (+0.04%)` |
| `run3` | `cb_ins4_ext_bypass` (`FA_CB_INS=4`) | `141.25` (`+0.04%`) | `164.01` (`+0.05%`) | **`+0.04%`** | `1.4034 (-0.05%)` / `0.9980 (-0.24%)` |

- **Decision:** Flat / null — **skip Stage B/C, no standalone branch.** Even with `96.5–98.9%` live eligibility and `62M` exact shadow matches, `controlBehaviorUpdate` on Intel 12700KF with `FA_CB_OPT=1` is already dominated by memory latency hidden by the AMAC prefetch pipeline; eliminating repeated branch/guard instructions yields no measurable wall-time gain (`-0.07%` to `+0.04%` geomean UPS, `±0.003 ms/tick`). Kept opt-in behind `FA_CB_INS=0` on `2.1.28-experiemental`.

---

### Exp 20 — `FA_EN_WINDOW`: Mode B parallel LPT electric demand window bridge
- **Source idea:** `~/tmp/IDEAS.md` §16 (`FA_EN_WINDOW`).
- **Design:** Dynamically decodes `ElectricNetworkManager::update` (`mgr_busy_off=0x90`, intrusive list offsets `0x28`/`0x10`, node delta `-24`, subnetwork group vector `0x38/0x40`, membership dedup offsets, priority jump table `0xee4d70` with `prio_gd_mask=0x3` and `prio_nocall_mask=0xec`) with zero hardcoded VAs or offsets.
  - Only the single worker thread winning Factorio's `xchg [mgr+0x90], 1` claim runs the window logic.
  - **Mode B** groups eligible `prio 0/1` `ElectricSourceGroup::getDemand` scans across subnetworks and `prio_nocall` entries within a single network (stopping at any call/unknown priority, duplicate group pointer, overlapping `[beg, end)` interval, or network end).
  - Schedules qualifying windows (`k >= 2`, `total_srcs >= FA_EN_WINDOW_MIN`, default `4096`) with **LPT** across the owner + persistent futex-parked helper thread(s) using a Dekker `SEQ_CST` wakeup/park protocol (`phase_active=0` parks helpers immediately at manager exit).
  - Pure stateless AVX2 scan kernel preserves exact IEEE-754 accumulation order, MXCSR, and sparse change-log format; owner commits `demandTotal` and sparse logs in native order after joining all helpers.
  - Modes: `0`=off, `1`=2-way LPT (1 helper), `2`=read-only diagnostic probe, `3`=2-way LPT + bitwise shadow verifier, `4`=3-way LPT (2 helpers), `5`=4-way LPT (3 helpers).
- **Stage A1b — Race-free Intel 4-save probe (`20261226T203657Z-b97e76dccc3b`, `1×300`, `FA_EN_WINDOW=2`, `FA_STATS=2`):**
  - Clean across all 4 saves (`547,500` live `getDemand` calls): `ticks=300`, `seq_mismatch=0`, `seq_len_mismatch=0`, `abort=0`, `dupa=0`, `ova=0`, `dupb=0`, `ovb=0`, `prio_cnt[4]=0`, `prio_cnt[8]=0`.
  - `getDemand` is **54.4%–68.3%** of `ElectricNetworkManager::update`; Mode B puts **97.0%–98.3%** of sources into `5–11` windows/tick (`S >= 1024`) with **49.8%–50.0% 2-way LPT** balance (`wimb=50.0%–51.7%`).
- **Stage A2a — Intel 4-save bitwise shadow verify (`20261226T204218Z-62a73621db19`, `1×300`, `FA_EN_WINDOW=3`, `FA_STATS=2`):**
  - **`181,200` groups / `183.5M` sources verified bitwise with `0` mismatches, `0` desyncs, `0` misses** (`clux` `30,000/0`, `abucnasty` `52,800/0`, `ammo` `49,200/0`, `8M-prom` `49,200/0`).
- **Stage A2b — Intel mode ablation (`20261226T204417Z-a15056e0aaad`, `1×600`, `abucnasty` + `ammo`, `FA_STATS=0`, `--timings all`):**
  - `enw1_2way_2k` `+0.49%` (`+0.86% / +0.12%`), **`enw1_2way_4k` `+0.69%`** (`+1.00% / +0.37%`), `enw4_3way_2k` `-0.74%`, `enw5_4way_2k` `-1.52%`.
- **Stage B — Two-host `CB_OPT=1` screen (`20261226T205117Z-c20ba50cb885`, `2×1500`, `abucnasty` + `ammo`, `FA_STATS=0`, `32/32 complete`):**

| Run | Config | AMD `abucnasty` / `ammo` | AMD Geomean | Intel `abucnasty` / `ammo` | Intel Geomean |
|---|---|---:|---:|---:|---:|
| `run0` | `HT=2 CB=1 EN=1` | `93.51 / 104.68` | `+0.00%` | `137.39 / 160.17` | `+0.00%` |
| `run1` | `HT=2 CB=1 EN=1 EN_WINDOW=1` | `93.67 / 105.35` | `+0.41%` | `137.41 / 160.09` | `-0.02%` |
| `run2` | `stack_cb1` (`EOL=2 ENSP=1 RADAR=1`) | `97.83 / 113.32` | `+6.42%` | `144.96 / 171.15` | `+6.18%` |
| `run3` | **`stack_cb1 + EN_WINDOW=1`** | **`98.09 / 114.74`** | **`+7.23%`** | **`146.06 / 172.12`** | **`+6.88%`** |

  - Incremental over `stack_cb1`: **AMD `+0.76%`** (`+0.27% / +1.25%`), **Intel `+0.66%`** (`+0.76% / +0.57%`).
- **Stage C — AMD `CB_OPT=2` confirmation (`20261226T210417Z-fc08bf26553b`, `2×1500`, `abucnasty` + `ammo`, `FA_STATS=0`, `16/16 complete`):**

| Run | Config | AMD `abucnasty` / `ammo` | AMD Geomean |
|---|---|---:|---:|
| `run0` | `HT=2 CB=2 EN=1` | `93.28 / 105.00` | `+0.00%` |
| `run1` | `HT=2 CB=2 EN=1 EN_WINDOW=1` | `93.88 / 104.78` | `+0.21%` |
| `run2` | `stack_cb2` (`EOL=2 ENSP=1 RADAR=1`) | `97.57 / 114.73` | `+6.90%` |
| `run3` | **`stack_cb2 + EN_WINDOW=1`** | **`98.54 / 116.23`** | **`+8.13%`** |

  - Incremental over `stack_cb2`: **AMD `+1.15%`** (`+0.99% / +1.31%`).
- **Decision:** Clear universal win on both AMD and Intel exceeding the `+0.6%` standalone branch bar stacked on the full stack. Cut standalone `EN_WINDOW` branch off `RC`.

---

### Exp 21 — `FA_CRAFT_OPT`: Share repeated crafting setup across identical machines (Idea #18)
- **Commits:** `034caee` (initial `FA_CRAFT_OPT` implementation + `craft_opt` tests), `bef7d12` (capture CraftingMachine vtable `STT_OBJECT` symbols in `src/fa_sym.c` + harden decoder).
- **Files:** `src/fa_craft.c`, `src/fa_factorio.c`, `src/fa_sym.c`, `src/fa_types.h`, `src/fa_alloc.c`, `factorio_alloc.c`, `tests/cases/craft_opt.c`.
- **Goal:** Patch the 4-byte `int32_t` jump-table entry `jt[1]` of `CraftingMachine::craftWithCurrentRecipe()`'s electric energy-source case (in `.rodata`, before `remap_exe_huge_segments()`) to jump to a W^X 2-page near-`mmap` stub (Page 0 RX, Page 1 RW 64 B cache). All addresses, offsets, constants (`10000.0`, `1.0`, `60.0`), and vtables (`AssemblingMachine`, `Furnace`, `RocketSilo`) are dynamically discovered and verified.
- **Modes (`FA_CRAFT_OPT`, default `0`):** `0`=off, `1`=live full (uncached SSE2 `cvtdq2pd/divpd/addpd/mulpd`, Exit 1), `2`=read-only diagnostic telemetry + bitwise shadow verifier, `3`=live full fused (adds fused `{prod, step}` `divpd` on Exit 2 when `craftingProgress != 0`), `4`=checked full (1-entry 64 B cache in Page 1 RW, 0 divisions on hit, cleared on `fork()`).
- **Verification:** `make` + `make portable` clean with `-Wall -Wextra -Werror`, `check_prologue.sh` `ok` on both `.so` files, `PASS craft_opt` across modes 1–4 (`FA_SYM=1` and `FA_SYM=0`), and local ELF decode test `PASS test_craft_elf_decode` (`decode=1 valid=1 fail_step=0 has_zero_emiss=1 silo=1`).
- **Stage A1 — Intel 4-save diagnostic (`20261226T233309Z-c108af85b298`, `1×300`, `FA_CRAFT_OPT=2`, `FA_STATS=2`):**
  - Clean activation on all 4 saves: `craft:v=1(on=1,mode=2,err=0,em0=1,silo=1)`, **`shadow_mismatch=0`**, **`other_tid=0`**, **`bad=0/0`**, **`v_other=0`** across **4,968,917** live visits, and **99.998% full power** (`part_pow = 41 / 3 / 0 / 65`).

| Save | Total visits (`/t`) | `poll0` | `poll_em0` | `poll_act` (%) | `qual_live` (`/t`) | `qual_full` (`/t`) | `hit1_full` | `hit4_full` | `rec_chg` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | `1,175,587` (`3,919`) | `366,760` | `3,480` | `805,347` (`68.5%`) | `370,199` (`1,234`) | `360,412` (`1,201`) | `58.2%` | `70.9%` | `10,217` |
| `dmb_abucnasty_2026_08_28` | `967,858` (`3,226`) | `339,612` | `8,309` | `619,937` (`64.1%`) | `347,918` (`1,160`) | `337,028` (`1,123`) | `59.5%` | `73.0%` | `3,925` |
| `mrx8024-8M-ammo` | `913,201` (`3,044`) | `116,542` | `11,083` | `785,576` (`86.0%`) | `127,625` (`425`) | `125,575` (`419`) | `78.3%` | `84.9%` | `4,043` |
| `mrx8024-8M-prom` | `1,912,271` (`6,374`) | `667,234` | `35,766` | `1,209,271` (`63.2%`) | `702,935` (`2,343`) | `681,198` (`2,271`) | `64.6%` | `77.2%` | `21,331` |

- **Stage A2 — Intel 2-save live ablation (`20261226T233610Z-1a111375f1fb`, `1×600`, `--timings all`, `FA_STATS=0`, `8/8 complete`):**

| Run | Mode | `abucnasty` UPS (Delta) | `8M-prom` UPS (Delta) | Intel Geomean | `Asm+Fur` ms/t (`abucnasty` / `8M-prom`, ticks 100–599) |
|---|---|---:|---:|---:|---|
| `run0` | `ctrl_craft0` (`FA_CRAFT_OPT=0`) | `141.62` (`+0.00%`) | `62.71` (`+0.00%`) | **`+0.00%`** | `1.1234 (+0.00%)` / `1.7090 (+0.00%)` |
| `run1` | `craft1_live` (`FA_CRAFT_OPT=1`) | `141.69` (`+0.05%`) | `62.78` (`+0.10%`) | **`+0.08%`** | `1.1271 (+0.33%)` / `1.7054 (-0.21%)` |
| `run2` | `craft3_fused` (`FA_CRAFT_OPT=3`) | `141.84` (`+0.16%`) | `62.77` (`+0.08%`) | **`+0.12%`** | `1.1231 (-0.03%)` / `1.7039 (-0.30%)` |
| `run3` | `craft4_cache1` (`FA_CRAFT_OPT=4`) | `141.73` (`+0.08%`) | `62.79` (`+0.13%`) | **`+0.11%`** | `1.1273 (+0.34%)` / `1.7071 (-0.11%)` |

- **Decision:** Null / below budget — **do not enable, skip Stage B/C, no standalone branch.** Three empirical blockers cap the opportunity far below the `+0.6%` bar: (1) only **3,044–6,374** total active electric visits/tick (6×–10× below §18's 14k–57k visits/tick target), (2) **63–86%** of visits have active pollution (`poll_act`), and (3) **29–33%** finish a craft every tick, plus 1-entry cache hit rates are only **58.2%–78.3%**. Kept opt-in (`FA_CRAFT_OPT=0`) on `2.1.28-experiemental`.

### Exp 22 — `FA_RADAR_SCAN`: Reuse Radar Sector Search Geometry (Idea #19) — **WON (+7.00%–+8.67% ammo, +1.96%–+2.82% prom)**
- **Implementation:** Self-contained `src/fa_radar_scan.c` + dynamic zero-hardcoded-offset decoder `fa_decode_radar_scan()` in `src/fa_factorio.c` hooking `_ZN5Radar6updateEv` at `0x295b619` (with verified missing exit `0x295b87f` and selected exit `0x295b8f3`). Replaces the ring-order per-point Morton lookup loop with precomputed ring-order / rank tables and stack-built live column slices + BMI2 PDEP axis arrays (`58`/`78` PDEPs instead of `1,682`/`3,042`).
  - Modes: `0`=off, `1`=ordered axes, `2`=shadow diagnostic + live bitwise verifier, `3`=ordered axes + `prefetchnta`, `4`=columns-first (contiguous `SubChart**` scan, `radar_rank` tie-break, ordered-axes fallback on unqueued hole), `5`=columns-first + `prefetchnta`.
- **Stage A1 — 4-save shadow diag (`20261226T235044Z-50299b04e5b5`, Intel, `1×300`, `FA_RADAR_SCAN=2`, `FA_STATS=2`, stacked on `stack_cb1 + EN_WINDOW=1`):**
  - Clean on all 4 saves: `rscan:v=1(on=1,mode=2,err=0)`, **`mism=(ord=0,col=0) tid=0 unp=0`** across **39,044** scans, **100.0% eligible** (`rej=0`), **0 holes**.
  - `8M-ammo`: `20,400` scans (`15,300` r14 + `5,100` r19), `rep128=20,333` (`99.7%`, dist=67.0), `cyc=(nat=14462.8, ord=13106.7, col=4215.9)`.
  - `8M-prom`: `18,600` scans (`13,200` r14 + `5,400` r19), `rep128=18,540` (`99.7%`, dist=60.0), `cyc=(nat=15087.9, ord=14643.7, col=4688.7)`.
- **Stage A2 — Intel live ablation (`20261226T235254Z-ef1a6df2995d`, `1×600`, `--timings all`, `FA_STATS=0`, `8M-ammo` + `8M-prom`, ticks 100–599):**

| Run | Mode | `8M-ammo` UPS | `8M-ammo` `Radar` µs/t | `8M-prom` UPS | `8M-prom` `Radar` µs/t | Geomean |
|---|---|---:|---:|---:|---:|---:|
| `run0` | `0` (ctrl) | `163.54` (`+0.00%`) | `630.8` | `62.68` (`+0.00%`) | `631.9` | `+0.00%` |
| `run1` | `1` (ordered) | `174.15` (`+6.49%`) | `268.8` (`-57.4%`) | `64.16` (`+2.36%`) | `280.4` (`-55.6%`) | `+4.40%` |
| `run2` | `3` (ordered+pf) | `168.65` (`+3.13%`) | `450.2` (`-28.6%`) | `63.42` (`+1.19%`) | `435.5` (`-31.1%`) | `+2.15%` |
| **`run3`** | **`4` (columns)** | **`174.37` (`+6.63%`)** | **`245.9` (`-61.0%`)** | **`64.20` (`+2.43%`)** | **`256.7` (`-59.4%`)** | **`+4.51%`** |
| `run4` | `5` (columns+pf) | `171.11` (`+4.63%`) | `362.6` (`-42.5%`) | `63.76` (`+1.72%`) | `356.9` (`-43.5%`) | `+3.17%` |

- **Stage B — 2-host confirmation (`20261226T235801Z-3feddb39689a`, `2×1500`, `CB_OPT=1`, `FA_STATS=0`, `8M-ammo` + `8M-prom`):**

| Host | Config | `8M-ammo` UPS | `8M-prom` UPS | Geomean vs `run0` |
|---|---|---:|---:|---:|
| AMD | `run0` (`HT=2 CB=1`) | `100.84` (`+0.00%`) | `40.24` (`+0.00%`) | `+0.00%` |
| AMD | `run1` (`+ RADAR_SCAN=4`) | `108.73` (`+7.83%`) | `41.54` (`+3.22%`) | `+5.50%` |
| AMD | `run2` (`stack_cb1 + EN_WINDOW=1`) | `112.88` (`+11.94%`) | `41.82` (`+3.93%`) | `+7.86%` |
| **AMD** | **`run3` (`stack + RADAR_SCAN=4`)** | **`122.67` (`+21.65%` / `+8.67%` vs `run2`)** | **`42.64` (`+5.96%` / `+1.96%` vs `run2`)** | **`+13.54%`** |
| Intel | `run0` (`HT=2 CB=1`) | `159.00` (`+0.00%`) | `61.91` (`+0.00%`) | `+0.00%` |
| Intel | `run1` (`+ RADAR_SCAN=4`) | `173.63` (`+9.20%`) | `63.80` (`+3.06%`) | `+6.09%` |
| Intel | `run2` (`stack_cb1 + EN_WINDOW=1`) | `170.79` (`+7.41%`) | `64.23` (`+3.75%`) | `+5.57%` |
| **Intel** | **`run3` (`stack + RADAR_SCAN=4`)** | **`182.75` (`+14.94%` / `+7.00%` vs `run2`)** | **`65.80` (`+6.30%` / `+2.44%` vs `run2`)** | **`+10.53%`** |

- **Stage C — AMD `CB_OPT=2` confirmation (`20261227T001216Z-824b23894080`, AMD, `2×1500`, `FA_STATS=0`, `8M-ammo` + `8M-prom`):**

| Run | Config | `8M-ammo` UPS | `8M-prom` UPS | Geomean |
|---|---|---:|---:|---:|
| `run0` | `stack_cb2 + EN_WINDOW=1` | `113.23` (`+0.00%`) | `41.89` (`+0.00%`) | `+0.00%` |
| **`run1`** | **`stack_cb2 + EN_WINDOW=1 + RADAR_SCAN=4`** | **`121.41` (`+7.22%`)** | **`43.08` (`+2.82%`)** | **`+5.00%`** |

- **Decision:** **BIG WIN** — far exceeds the `+0.6%` bar on both AMD and Intel on both `8M-ammo` and `8M-prom` (both standalone on RC and stacked over `FA_RADAR_OPT=1` + `EN_WINDOW=1`). Standalone branch `RADAR_SCAN` cut off `main` (`b3f606b`).

---

### Exp 23 — Full 4-save benchmark: `glibc` vs `main` vs `full_stack` (`+ FA_RADAR_SCAN=4`)
- **Snapshot:** `b29e9e677787` (`2×2000`, all 4 saves, `FA_STATS=0`, `--perf none --timings none`, `tests=skipped`, builds passed, **100% checksum match** across all runs).
- **Flags:**
  - `glibc`: unmodified Factorio (Intel only; `FA_*` omitted).
  - `main`: `FA_HUGE_TEXT=2 FA_CB_OPT={1 Intel, 2 AMD}`.
  - `full_stack`: `FA_HUGE_TEXT=2 FA_CB_OPT={1 Intel, 2 AMD} FA_EN_OPT=1 FA_EOL_OPT=2 FA_EN_SPARSE=1 FA_RADAR_OPT=1 FA_EN_WINDOW=1 FA_RADAR_SCAN=4`.
- **Intel (i7-12700KF, `CB_OPT=1`, session `20261227T002641Z-303138374099`, `24/24 complete`, 15m34s):**

| Save | `glibc` (CV) | `main_cb1_ht2` (CV) | `full_stack` (CV) | `main` vs `glibc` | `full_stack` vs `main` | `full_stack` vs `glibc` |
|---|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | `75.19` (`0.06%`) | `96.82` (`0.02%`) | `99.39` (`0.02%`) | `+28.77%` | `+2.65%` | `+32.19%` |
| `dmb_abucnasty_2026_08_28` | `111.99` (`0.09%`) | `136.42` (`0.06%`) | `146.30` (`0.13%`) | `+21.81%` | `+7.24%` | `+30.64%` |
| `mrx8024-8M-ammo` | `126.26` (`0.17%`) | `160.41` (`0.07%`) | `184.63` (`0.01%`) | `+27.05%` | `+15.09%` | `+46.23%` |
| `mrx8024-8M-prom` | `47.23` (`0.05%`) | `61.80` (`0.07%`) | `65.69` (`0.04%`) | `+30.83%` | `+6.29%` | `+39.06%` |
| **Geomean** | — | — | — | **`+27.07%`** | **`+7.73%`** | **`+36.89%`** |

- **AMD (Ryzen 5 5500, `CB_OPT=2`, no glibc, session `20261227T005239Z-846ebbdd1508`, `16/16 complete`, 13m33s):**

| Save | `main_cb2_ht2` (CV) | `full_stack` (CV) | `full_stack` vs `main` |
|---|---:|---:|---:|
| `clux-5M-prom-106` | `62.27` (`0.13%`) | `64.16` (`0.09%`) | `+3.04%` |
| `dmb_abucnasty_2026_08_28` | `90.14` (`0.41%`) | `98.43` (`0.47%`) | `+9.20%` |
| `mrx8024-8M-ammo` | `102.55` (`1.04%`) | `125.04` (`0.33%`) | `+21.93%` |
| `mrx8024-8M-prom` | `40.42` (`0.20%`) | `43.11` (`0.13%`) | `+6.64%` |
| **Geomean** | — | — | **`+9.98%`** |

---

### Exp 24 — `FA_EOL_DYN`: Dynamic Lazy-Scout Prefetch Table + `FA_EOL_OPT` Hook
- **Commits:** `286a9e0` (initial `FA_EOL_DYN` implementation + `eol_dyn` unit test), `19b5871` (fix horizontal `node->next` line target + `fast`/`stats`/`diag` wrappers).
- **Idea:** Combine PGSP's dynamic object-graph stability with `FA_SCOUT`'s off-thread discovery and `FA_EOL_OPT`'s main-thread `PREFETCHT0` delivery. A lazy background thread (`fa-eol-dyn`, pinned off the main core, waking every `FA_EOL_DYN_PERIOD` ticks) builds a double-buffered 2-way set-associative side table (`4 MiB`/buf for modes 1–4, `8 MiB`/buf for mode 5; 16 B entries storing `tag + pf[3]` 32-bit cache-line pool offsets) via zero-hardcoded-offset decoders (`TransportBeltConnectable::getTransportLine`, `ContainerEntity::getInventory`, `CraftingMachine::getInventory`, plus runtime `belt_tl_off` discovery). The main-thread `FA_EOL_OPT` bridge pipelines table prefetch at `n3` and lookup + target prefetch at `n2`.
- **Modes:** `0`=off, `1`=telemetry/survival diag, `2`=vertical 2-hop (`Inserter`), `3`=horizontal `n4..n6` (`Inserter`), `4`=hybrid vertical+horizontal (`Inserter`), `5`=multi-entity vertical (`Inserter`, `AssemblingMachine`, `Furnace`, `AsteroidCollector`).
- **Unit tests:** `PASS eol_dyn` (`FA_SYM=1` and `FA_SYM=0`), `libfactorio_alloc.so` & `libfactorio_alloc_portable.so` clean (`-Wall -Wextra -Werror`), `check_prologue.sh` `ok`.
- **Stage A1 — Intel diagnostic & telemetry (`20261228T091822Z-85f2df7ce74d`, `1×300`, all 4 saves, `FA_STATS=2`, `--tests none`, `16/16` complete, exit `0`):**
  - Clean discovery on all 4 saves: `dyn:v=1(err=0,bl=0xd8/0x100,tl=0x10,ci=0xe8,cm=0x148/0x170)`.
  - Geomean vs `ctrl` (with `FA_STATS=2`): `dyn1_diag` `-1.48%`, `dyn2_vert` `-0.74%`, `dyn5_multi` `-1.89%`.

| Save | `dyn1_diag` rebuild mean/max | `h_n1` / `h_any4` (`T+1`) | `h_n1` / `h_any4` (`T+10`) | `h_n1` / `h_any4` (`T+128`) | `v_match` (`T+128`) | `hit/lookup` |
|---|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | `1.80 / 1.86 ms` | `85.7% / 84.6%` | `70.8% / 67.2%` | `39.8% / 36.1%` | **`99.7%`** | `51.9%` |
| `dmb_abucnasty_2026_08_28` | `1.81 / 2.00 ms` | `95.0% / 94.3%` | `72.6% / 69.6%` | `49.7% / 43.8%` | **`99.9%`** | `54.1%` |
| `mrx8024-8M-ammo` | `1.16 / 1.30 ms` | `83.6% / 83.0%` | `73.5% / 70.4%` | `59.5% / 51.8%` | **`99.7%`** | `49.5%` |
| `mrx8024-8M-prom` | `8.80 / 21.71 ms` | `94.5% / 94.0%` | `71.2% / 68.0%` | `54.2% / 49.6%` | **`99.7%`** | `54.2%` |

- **Stage A2 — Intel clean mode ablation (`20261228T092408Z-4bcd34a0845b`, `1×600`, `clux` + `8M-prom`, `FA_STATS=0`, `--timings all --perf none --tests none`, `10/10` complete, exit `0`):**

| Run | Mode | `clux` UPS (Delta) | `8M-prom` UPS (Delta) | Intel Geomean | `Inserter` ms/t (`clux` / `8M-prom`) | `AssemblingMachine` ms/t |
|---|---|---:|---:|---:|---:|---:|
| `run0` | `ctrl` (`FA_EOL_DYN=0`) | `97.60` (`+0.00%`) | `64.37` (`+0.00%`) | **`+0.00%`** | `1.947 / 2.279` | `0.677 / 0.990` |
| `run1` | `dyn2_vert` (`m=2, p=128`) | `96.56` (`-1.07%`) | `63.88` (`-0.77%`) | **`-0.92%`** | `2.032 / 2.393` | `0.680 / 0.991` |
| `run2` | `dyn3_horiz` (`m=3, p=16`) | `96.74` (`-0.88%`) | `63.89` (`-0.75%`) | **`-0.82%`** | `2.035 / 2.386` | `0.680 / 0.994` |
| `run3` | `dyn4_hybrid` (`m=4, p=128`) | `96.63` (`-1.00%`) | `63.90` (`-0.73%`) | **`-0.87%`** | `2.028 / 2.393` | `0.679 / 0.992` |
| `run4` | `dyn5_multi` (`m=5, p=128`) | `95.80` (`-1.85%`) | `63.27` (`-1.71%`) | **`-1.78%`** | `2.035 / 2.396` | `0.740 / 1.087` |

- **Decision:** Negative / **skip Stage B, do not enable, no standalone branch.** While the hypothesis about pointer stability was confirmed (**99.7%–99.9%** vertical target survival at `T+128`, vs **36%–52%** horizontal `h_any4`), probing a 4–8 MiB side table on the main thread costs more (`+4.2%–5.0%` `Inserter` ms/t, `+9.3%–9.8%` `AssemblingMachine` ms/t) than the extra 2-hop prefetches recover on Intel (`-0.82%` to `-1.78%`). Kept opt-in (`FA_EOL_DYN=0`) on `2.1.28-experiemental`.

---

### Exp 25 — `FA_EOL_WIN`: Sliding-Window Inline Pipeline + State-Gated 2-Hop Prefetching — **WON (+1.17%–+1.60% AMD, +0.89% Intel)**
- **Commit:** `6114701` (`src/fa_eol_win.c`, `src/fa_factorio.c`, `src/fa_eol.c`, `src/fa_alloc.c`, `src/fa_types.h`, `factorio_alloc.c`, `tests/cases/eol_win.c`).
- **Idea:** Zero-table, zero-thread replacement for Exp 24 (`FA_EOL_DYN`). Keeps a register-resident sliding window (`w1..w4` for `K=4`, `w1..w6` for `K=6`) over Factorio's live intrusive entity list while always loading `n1 = *(void *const *)cur` fresh and writing `*iter_ptr = n1` (re-priming only when `n1 != w1`). Adds state-gated `Inserter` 1-hop prefetching (dynamically decoded `fa_ins_st`: `flags_off=0x1c4`, `held_cnt_off=0x150`, `live_sz_off=0x21a`, `pickup_off=0x198`, `drop_off=0x1d0`, `es_off=0x258`, `cb_off=0x260`), missing hot body lines (`+0x0c0`, `+0x200`), and a 3-stage inline 2-hop pipeline (`w3` body → `w2` active 1-hop target → `w1` fresh vtable-dispatched `TransportLine + 0x40`, `Container::inventory`, or `CraftingMachine` `Inventory::data`).
- **Modes (`FA_EOL_WIN`, default `0`):** `0`=off, `1`=Inserter `K=4`, `2`=Inserter `K=6`, `3`=Inserter `K=4` + state-gated 1-hop + `+0x0c0/+0x200`, `4`=Inserter `K=4` + state-gated 3-stage 2-hop, `5`=all-8 `K=4` + Inserter mode 4, `6`=all-8 `K=4` (no 2-hop), `7`=diag (mode 4 + counters).
- **Unit tests:** `make && make portable` (`-Wall -Wextra -Werror`) clean, `check_prologue.sh` `ok`, `PASS eol_win` (`FA_SYM=1` and `FA_SYM=0`).
- **Stage A1 — Intel diagnostic (`20261228T095714Z-a23545ca5292`, `1×300`, all 4 saves, `FA_STATS=2`, `--tests none`, `8/8` complete):**
  - Clean decode on all 4 saves: `win:v=1(on=1,m=7,err=0,flg=0x1c4,cnt=0x150,lsz=0x21a,dv=1,bl=0xd8/0x100,tl=0x10)`.
  - **`rp=0` reprimes across all `8,487,846` live Inserter visits**; 100% checksum match.
  - Even with `FA_STATS=2` diag counters: **`+0.64%` geomean** (`clux +1.08%`, `abucnasty +0.44%`, `ammo +0.62%`, `8M-prom +0.44%`).
- **Stage A2 — Intel clean mode ablation (`20261228T100025Z-211067e01869`, `1×600`, `clux` + `8M-prom`, `FA_STATS=0`, `--timings all --perf none --tests none`, `14/14` complete, 100% checksum match):**

| Run | Mode | `clux` UPS (Delta) | `8M-prom` UPS (Delta) | Intel Geomean |
|---|---|---:|---:|---:|
| `run0` | `ctrl` (`FA_EOL_WIN=0`) | `97.62` (`+0.00%`) | `64.49` (`+0.00%`) | `+0.00%` |
| `run1` | `win1_k4` (`K=4` pure) | `97.70` (`+0.08%`) | `64.47` (`-0.02%`) | `+0.03%` |
| `run2` | `win2_k6` (`K=6` pure) | `97.63` (`+0.01%`) | `64.41` (`-0.12%`) | `-0.05%` |
| `run3` | `win3_state` (`+state +0x0c0/0x200`) | `98.10` (`+0.49%`) | `64.79` (`+0.46%`) | `+0.48%` |
| **`run4`** | **`win4_2hop` (`+3-stage 2-hop`)** | **`98.94` (`+1.35%`)** | **`64.76` (`+0.42%`)** | **`+0.89%`** |
| `run5` | `win5_all8_2hop` (`all8 + 2-hop`) | `98.78` (`+1.19%`) | `64.84` (`+0.54%`) | `+0.86%` |
| `run6` | `win6_all8` (`all8`, no 2-hop) | `97.83` (`+0.21%`) | `64.52` (`+0.06%`) | `+0.13%` |

- **Stage B — 2-host `CB_OPT=1` confirmation (`20261228T100603Z-54036ce8f578`, `2×1500`, `clux` + `8M-prom`, `FA_STATS=0`, `40/40` complete, 100% checksum match):**

| Host | Config | `clux` UPS | `8M-prom` UPS | Geomean vs `run0` | Incremental |
|---|---|---:|---:|---:|---:|
| AMD | `run0` (`rc_cb1_eol2`) | `63.73` | `41.58` | `+0.00%` | — |
| AMD | `run1` (`rc_cb1_eol2 + WIN=4`) | `64.89` (`+1.82%`) | `41.85` (`+0.65%`) | `+1.24%` | **`+1.24%`** |
| AMD | `run2` (`full_stack_cb1`) | `64.08` (`+0.55%`) | `42.86` (`+3.06%`) | `+1.80%` | — |
| **AMD** | **`run3` (`full_stack_cb1 + WIN=4`)** | **`65.27` (`+2.41%`)** | **`43.44` (`+4.46%`)** | **`+3.43%`** | **`+1.60%`** |
| AMD | `run4` (`full_stack_cb1 + WIN=5`) | `64.79` (`+1.66%`) | `43.27` (`+4.05%`) | `+2.85%` | `+1.03%` |
| Intel | `run0` (`rc_cb1_eol2`) | `99.47` | `63.32` | `+0.00%` | — |
| Intel | `run1` (`rc_cb1_eol2 + WIN=4`) | `100.79` (`+1.32%`) | `63.59` (`+0.43%`) | `+0.87%` | **`+0.87%`** |
| Intel | `run2` (`full_stack_cb1`) | `99.40` (`-0.08%`) | `66.01` (`+4.25%`) | `+2.06%` | — |
| **Intel** | **`run3` (`full_stack_cb1 + WIN=4`)** | **`100.62` (`+1.15%`)** | **`66.37` (`+4.82%`)** | **`+2.97%`** | **`+0.89%`** |
| Intel | `run4` (`full_stack_cb1 + WIN=5`) | `100.67` (`+1.21%`) | `66.39` (`+4.84%`) | `+3.01%` | `+0.93%` |

- **Stage C — AMD `CB_OPT=2` confirmation (`20261228T102207Z-3732281c9d20`, AMD, `2×1500`, `clux` + `8M-prom`, `FA_STATS=0`, `16/16` complete):**

| Run | Config | `clux` UPS | `8M-prom` UPS | Geomean vs `run0` | Incremental |
|---|---|---:|---:|---:|---:|
| `run0` | `rc_cb2_eol2` | `63.74` | `41.46` | `+0.00%` | — |
| `run1` | `rc_cb2_eol2 + WIN=4` | `64.65` (`+1.44%`) | `41.96` (`+1.21%`) | `+1.32%` | **`+1.32%`** |
| `run2` | `full_stack_cb2` | `64.25` (`+0.81%`) | `43.12` (`+4.00%`) | `+2.39%` | — |
| **`run3`** | **`full_stack_cb2 + WIN=4`** | **`65.31` (`+2.46%`)** | **`43.43` (`+4.74%`)** | **`+3.59%`** | **`+1.17%`** |

- **Decision:** **BIG UNIVERSAL WIN** — **`FA_EOL_WIN=4`** exceeds the `+0.6%` standalone branch bar on both AMD (`+1.24%` / `+1.32%` over `rc`, **`+1.60%` / `+1.17%`** stacked) and Intel (`+0.87%` over `rc`, **`+0.89%`** stacked), with 0 reprimes and 100% deterministic checksums. Ready for standalone branch promotion when requested.

---

### Exp 26 — `FA_EOL_SORT`: Periodic Self-Deterministic `EntityOrderList` Re-Linking — **WON (+1.54%–+1.71% addr, +1.00% address-independent)**
- **Commit:** `bca9c19` (`src/fa_eol_sort.c`, `fa_decode_entity_pos()`, `fa_decode_unit_num_off()`, `tests/cases/eol_sort.c`).
- **Idea:** Relax *vanilla* checksum compatibility while keeping *run-to-run self-determinism* (zero entity moves, zero gameplay/visual changes, 60 FPS unchanged). Periodically re-links hot intrusive `EntityOrderList` rings in-place (staggered across surfaces, persistent `mmap` double buffer, adaptive-byte 8-bit LSD radix sort, strict `prev`-pointer/length abort safeguard).
- **Zero-hardcoded-offset decoders:**
  - `fa_decode_entity_pos()` on `_ZN15UpdatableEntity20updatableUpdateChunkER6Entity` → `pos_x_off=0x50`, `pos_y_off=0x54`, `hook_chunk_off=0x10`.
  - `fa_decode_unit_num_off()` on `_ZNK15CraftingMachine13getUnitNumberEv` → `unit_num_off=0xa0`.
- **Modes (`FA_EOL_SORT`, default `0`; `FA_EOL_SORT_PERIOD`, default `64`):** `0`=off, `1`=Inserter addr, `2`=all-8 addr, `3`=Inserter target+addr & other-7 addr, `4`=all-8 2D Morton `(x,y)`, `5`=all-8 Chunk Morton+addr, `6`=diag (mode 2 + `CLOCK_MONOTONIC` & inversion stats), `7`=address-independent row-major `(cx,cy)+unitNumber` (skips `Projectile` & `Radar`, uses `pos` tie-break on `Asteroid`), `8`=address-independent `unitNumber` only (skips `Projectile` & `Radar`), `9`=address-independent `(cy,cx)+unitNumber`.
- **Stage A1 — Intel diagnostic (`20261228T131748Z-5d1c8fe9e9d4`, `1×300`, `clux` + `8M-prom`, `FA_STATS=2`, `--allow-checksum-mismatch`):**
  - `clux`: `sort:m=6(on=1,p=64,pos:v=1,err=0,px=0x50,py=0x54,chk=0x10,sorts=191,nodes=161005,skips=331,alr=20,aborts=0,inv=56.5%,us=7338)` (`+1.48%`).
  - `8M-prom`: `sort:m=6(on=1,p=64,pos:v=1,err=0,px=0x50,py=0x54,chk=0x10,sorts=220,nodes=258263,skips=367,alr=33,aborts=0,inv=58.7%,us=11791)` (`+1.67%`).
- **Stage A2 — Intel clean mode ablation (`20261228T131945Z-de663cf1bf64`, `2×600`, `clux` + `8M-prom`, stacked on full stack `+ FA_EOL_WIN=4`, `--timings all --allow-checksum-mismatch`):**

| Run | Mode | `clux` UPS (Delta) | `8M-prom` UPS (Delta) | Geomean | Self-Det (2/2) |
|---|---|---:|---:|---:|---|
| `run0` | `ctrl` (`FA_EOL_SORT=0`) | `98.86` (`+0.00%`) | `64.85` (`+0.00%`) | `+0.00%` | Yes |
| `run1` | `sort1_ins_addr` | `98.99` (`+0.14%`) | `64.68` (`-0.26%`) | `-0.06%` | Yes |
| **`run2`** | **`sort2_all8_addr`** | **`100.25` (`+1.40%`)** | **`65.95` (`+1.69%`)** | **`+1.54%`** | Yes |
| `run3` | `sort3_ins_tgt` | `100.19` (`+1.34%`) | `65.89` (`+1.59%`) | `+1.47%` | **No** (`clux`) |
| `run4` | `sort4_morton` | `99.68` (`+0.83%`) | `65.31` (`+0.71%`) | `+0.77%` | Yes |
| `run5` | `sort5_chunk_addr` | `99.87` (`+1.03%`) | `65.53` (`+1.04%`) | `+1.03%` | **No** (`clux`) |

  - **Per-entity `timings.csv` delta for `run2` (`FA_EOL_SORT=2`, `mean ms/t`, `tick>=100`):** `Lab` **`-14.1%` / `-18.0%`**, `AssemblingMachine` **`-6.5%` / `-7.2%`**, `Asteroid` **`-3.9%` / `-5.7%`**, `Furnace` **`-1.4%` / `-2.1%`**, `AsteroidCollector` **`-2.0%` / `-1.9%`**, `Inserter` `-0.4%` / `-0.6%` (already heavily prefetched by `FA_EOL_WIN=4`), `Projectile` `+0.0%` / `+0.3%`, `Radar` `+4.4%` / `-0.3%`, **`entityUpdate` total `-2.3%` / `-2.7%`**.
- **Stage B — Intel period sweep (`20261228T132941Z-5845c670aed7`, `2×600`) & AMD confirmation (`20261228T133604Z-87e6b2aea714`, `2×1500`, `CB_OPT=2`):**
  - Intel: `P=64` **`+1.62%`** (2/2 self-det), `P=16` **`+1.70%`** (drift on `8M-prom`!), `P=256` **`+1.36%`** (2/2 self-det).
  - **AMD (`CB_OPT=2`, `P=64`): `+1.71%` geomean** (`clux 64.83 -> 65.76 +1.44%`, `8M-prom 43.06 -> 43.92 +1.99%`), 2/2 self-det.
- **Stage C — Intel strictly address-independent modes (`20261228T134420Z-2c58b373685b`, `2×600`, `clux` + `8M-prom`, `--allow-checksum-mismatch`):**

| Run | Mode | `clux` UPS (Delta) | `8M-prom` UPS (Delta) | Geomean | Self-Det (2/2) |
|---|---|---:|---:|---:|---|
| `run0` | `ctrl` (`FA_EOL_SORT=0`) | `98.84` (`+0.00%`) | `64.90` (`+0.00%`) | `+0.00%` | Yes |
| **`run1`** | **`sort7_xy_unit` (`P=64`)** | **`99.76` (`+0.93%`)** | **`65.59` (`+1.06%`)** | **`+1.00%`** | **Yes (100%)** |
| `run2` | `sort8_unit` (`P=64`) | `99.22` (`+0.38%`) | `65.11` (`+0.33%`) | `+0.35%` | Yes |
| `run3` | `sort9_yx_unit` (`P=64`) | `99.35` (`+0.52%`) | `65.18` (`+0.43%`) | `+0.47%` | Yes |
| `run4` | `sort8_unit` (`P=16`) | `98.87` (`+0.02%`) | `64.80` (`-0.15%`) | `-0.06%` | Yes |

- **Key finding & decision:** **HUGE WIN.** Address-based `FA_EOL_SORT=2` gives the highest raw gain (**`+1.54%–+1.62%` Intel, `+1.71%` AMD** stacked on top of `FA_EOL_WIN=4`), but occasional slab-allocation jitter under multithreaded loading can cause rare cross-run checksum drift (`run3`/`run5` in A2, `P=16` in B). **`FA_EOL_SORT=7` (row-major `(cx,cy)+unitNumber`)** is mathematically address-independent, achieved **10/10** intra-config self-determinism across Stage C, and still captures **`+1.00%` geomean on Intel**.

---

### Exp 27 — `FA_CB_SKIP`: Event-Driven / Dirty-Network `ControlBehavior` Dispatch & `FA_RELAXED` — **HUGE WIN (`+7.56%–+7.75%` standalone, `+6.70%–+6.86%` vanilla-exact, `+8.47%–+8.99%` with `FA_RELAXED=1`)**
- **Files:** `src/fa_cb_skip.c`, `src/fa_cb.c`, `src/fa_factorio.c`, `src/fa_types.h`, `src/fa_alloc.c`, `factorio_alloc.c`, `tests/cases/cb_skip.c`.
- **Idea:** `controlBehaviorUpdate` is the #1 non-entity critical-path phase (`17%–21%` of tick on `abucnasty`/`8M-ammo`, `7%–8%` on `clux`/`8M-prom`). `FA_CB_SKIP` groups quiet-eligible `InserterControlBehavior` objects by their connected `CircuitNetwork*` pointer(s) in a CSR wake table built from raw anonymous `mmap` slabs. When a network's changed-bitmask (`net[0x28]`) is zero, all quiet behaviors on that network are skipped entirely.
  - All addresses, `ControlBehaviorManager::prepare`, and 28 topology/mutation invalidation hooks (`21/28` installed, all 5 required topology hooks present) are dynamically discovered and patched with W^X ABI-preserving stubs (touching only `%r11`).
  - Modes: `0`=off, `1`=relaxed two-segment (`always_items` + `woken_items`, zero merge copy), `2`=diagnostic + 568-byte shadow exactness verifier, `3`=vanilla-exact merge (sorts `woken_orig_idx` ascending and merges with `always_orig_idx`).
  - Umbrella flag: **`FA_RELAXED=1`** enables **`FA_EOL_SORT=7`** + **`FA_CB_SKIP=1`** by default (individual `FA_EOL_SORT`/`FA_CB_SKIP` overrides supported).
- **Unit tests & builds:** `make` + `make portable` clean (`-Wall -Wextra -Werror`), `check_prologue.sh` `ok` on both `.so` files, `PASS cb_skip` (including `nocirc` `0x1d9==1` and `nowire` `0x20c==1` eligibility, same-net dual-wire dedup, Mode 3 ordering, dirty invalidation).
- **Stage A1 — Intel 4-save shadow verification (`20261228T234452Z-fa222d1405d3`, `1×300`, `FA_CB_SKIP=2 FA_STATS=2`, stacked on `HT=2 CB=1 EN=1 EOL=2 ENSP=1 RADAR=1 ENW=1 RSCAN=4 EOL_WIN=4`):**
  - **`61,509,560`** live `InserterControlBehavior::update` calls verified byte-for-byte with **`mm=0`**, `rebuilds=2` on all 4 saves, `last=0`.

| Save | `rebuilds` | `nets/t` | `act_nets/t` | `always/t` | `woken/t` | `skip%` | `shadow` / `mm` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | `2` | `1,833.7` | `220.27` | `9,709.0` | `1,331.5` | **`72.1%`** | `8,538,473 / 0` |
| `dmb_abucnasty_2026_08_28` | `2` | `8,341.0` | `244.37` | `20,468.5` | `886.0` | **`75.7%`** | `20,005,649 / 0` |
| `mrx8024-8M-ammo` | `2` | `3,089.3` | `76.56` | `14,870.9` | `380.2` | **`78.0%`** | `16,242,267 / 0` |
| `mrx8024-8M-prom` | `2` | `3,251.2` | `235.31` | `17,072.5` | `950.6` | **`75.6%`** | `16,723,171 / 0` |

- **Stage A2 / B — Intel (`CB_OPT=1`, `20261228T233005Z-04e0f11452bb`) & AMD (`CB_OPT=2`, `20261228T234656Z-a3e243a96a5e`) 4-save confirmation (`2×1000`, `--timings all`, `32/32` complete each, `0` failures, `16/16` intra-config `rep 0 == rep 1` checksum equality on both hosts, `run2` **4/4 exact vanilla checksum match** on both hosts):**

| Host | Run | Config | `clux` UPS (Δ) | `abucnasty` UPS (Δ) | `8M-ammo` UPS (Δ) | `8M-prom` UPS (Δ) | Geomean |
|---|---|---|---:|---:|---:|---:|---:|
| Intel | `run0` | `ctrl_strict` (`CB=1`) | `100.01` (`+0.00%`) | `145.00` (`+0.00%`) | `183.63` (`+0.00%`) | `65.87` (`+0.00%`) | `+0.00%` |
| Intel | `run1` | `+ FA_CB_SKIP=1` | `103.67` (`+3.66%`) | `162.27` (`+11.91%`) | `205.13` (`+11.71%`) | `68.51` (`+4.00%`) | **`+7.75%`** |
| Intel | `run2` | `+ FA_CB_SKIP=3` (vanilla-exact) | `102.72` (`+2.71%`) | `160.73` (`+10.84%`) | `203.09` (`+10.60%`) | `68.21` (`+3.56%`) | **`+6.86%`** |
| **Intel** | **`run3`** | **`+ FA_EOL_SORT=7 FA_CB_SKIP=1`** | **`104.38` (`+4.37%`)** | **`165.41` (`+14.07%`)** | **`206.61` (`+12.52%`)** | **`69.38` (`+5.32%`)** | **`+8.99%`** |
| AMD | `run0` | `ctrl_cb2` (`CB=2`) | `65.03` (`+0.00%`) | `98.37` (`+0.00%`) | `125.21` (`+0.00%`) | `43.24` (`+0.00%`) | `+0.00%` |
| AMD | `run1` | `+ FA_CB_SKIP=1` | `66.78` (`+2.68%`) | `109.10` (`+10.91%`) | `140.84` (`+12.48%`) | `45.18` (`+4.47%`) | **`+7.56%`** |
| AMD | `run2` | `+ FA_CB_SKIP=3` (vanilla-exact) | `66.64` (`+2.46%`) | `108.69` (`+10.49%`) | `138.66` (`+10.74%`) | `44.71` (`+3.38%`) | **`+6.70%`** |
| **AMD** | **`run3`** | **`+ FA_RELAXED=1`** | **`67.42` (`+3.66%`)** | **`112.08` (`+13.94%`)** | **`140.94` (`+12.57%`)** | **`45.02` (`+4.11%`)** | **`+8.47%`** |

- **`controlBehaviorUpdate` reduction (`tick >= 100`, `run0 -> run1`):**
  - **Intel:** `clux` `0.680 -> 0.352 ms` (`-48.2%`), `abucnasty` `1.401 -> 0.687 ms` (`-51.0%`), `8M-ammo` `0.993 -> 0.439 ms` (`-55.8%`), `8M-prom` `1.230 -> 0.622 ms` (`-49.4%`).
  - **AMD:** `clux` `1.229 -> 0.686 ms` (`-44.2%`), `abucnasty` `1.943 -> 0.928 ms` (`-52.2%`), `8M-ammo` `1.320 -> 0.517 ms` (`-60.8%`), `8M-prom` `1.978 -> 1.073 ms` (`-45.8%`).
- **Decision:** **Massive universal win on both Intel and AMD.** `FA_CB_SKIP=3` is even **100% vanilla checksum exact** across all 4 saves on both hosts (`+6.70%–+6.86%` geomean). `FA_RELAXED=1` enables `FA_EOL_SORT=7` + `FA_CB_SKIP=1` (`+8.47%–+8.99%` geomean, 100% self-deterministic).

---

### Exp 28 — `FA_CB_SKIP` v2: Extend to 12 `ControlBehavior` Classes + Parallel Combinator Fast-Drain — **MASSIVE WIN (`+8.22%–+9.20%` standalone, `+6.83%–+7.72%` vanilla-exact, `+9.58%–+10.53%` with `FA_RELAXED=1`)**
- **Files:** `src/fa_types.h`, `src/fa_sym.c`, `src/fa_factorio.c`, `src/fa_cb_skip.c`, `src/fa_cb.c`, `src/fa_alloc.c`, `tests/cases/cb_skip.c`.
- **Stage A0 profiling (`20261229T003454Z-8f24f0906eed`, Intel, `1×300`, `FA_CB_SKIP=2 FA_STATS=2`):**
  - After Exp 27 (`InserterControlBehavior` only), remaining `always_items` consumed `28.5%–36.5%` of total CB cycles (`clux 36.5%`, `abucnasty 36.4%`, `8M-ammo 28.5%`, `8M-prom 34.6%`).
  - Top 3 classes alone (`DeciderCombinator` + `AssemblingMachine` + `AgriculturalTower`/`TransportBelt`) accounted for `66%–70%` of remaining `always_items` cycles.
- **Design:**
  - Extended `FA_CB_SKIP` from 1 class (`Inserter`) to **12 dynamically verified classes**: `Inserter`, `DeciderCombinator`, `ArithmeticCombinator`, `AssemblingMachine`, `AgriculturalTower`, `TransportBelt`, `Furnace`, `AsteroidCollector`, `Lamp`, `MiningDrill`, `DisplayPanel`, `LogisticContainer` (`cls=12/12`, `es=1`, `inv=44/68(fail=24)`).
  - Captured all `_ZTV*` vtables plus `ElectricEnergySource`/`VoidEnergySource` vtables in `src/fa_sym.c` and verified offsets via `fa_decode_cb_skip_classes()` + `fa_decode_es_extract()` in `src/fa_factorio.c`.
  - Idle combinators (`DeciderCombinator`, `ArithmeticCombinator`) are drained in parallel 256-item chunks (`cb_skip_drain_combinators()`) subtracting `proto[0x718]` from `es[0x20]` only when `energy >= usage`, with ping-pong settle carryover (`comb_settle_a`/`comb_settle_b`) for combinators still settling on tick `T+1`.
  - Fixed mode-2 `skip_flags` reset bug on rebuild ticks (`!need_rebuild` guard so stale `n_woken` does not index into temporary `cid_plus1` values in `woken_orig_idx[]`).
- **Unit tests & builds:** `make` + `make portable` clean (`-Wall -Wextra -Werror`), `check_prologue.sh` `ok` on both `.so` files, `PASS cb_skip` (covering all 12 classes, combinator powered/unpowered/void drain, and settle carryover).
- **Stage A1 — Intel 4-save shadow verification (`20261229T004955Z-811cccc92009`, `1×300`, `FA_CB_SKIP=2 FA_STATS=2`):**
  - **`71,298,429`** live `ControlBehavior::update` calls verified byte-for-byte (including `es->energy` for combinators) with **`mm=0`** on all 4 saves, `rebuilds=3`, `cls=12/12`, `es=1`.

| Save | `nets/t` | `act_nets/t` | `always/t` | `woken/t` | `comb_drain/t` | `skip%` | `shadow` / `mm` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | `2,847.8` | `623.84` | `2,399.7` | `2,952.2` | `997.6` | **`86.5%`** | `10,245,048 / 0` |
| `dmb_abucnasty_2026_08_28` | `10,879.1` | `836.48` | `10,227.4` | `3,860.6` | `3,763.5` | **`84.0%`** | `22,185,615 / 0` |
| `mrx8024-8M-ammo` | `4,605.4` | `466.32` | `4,053.9` | `1,553.5` | `2,924.9` | **`91.9%`** | `19,135,372 / 0` |
| `mrx8024-8M-prom` | `4,900.5` | `820.42` | `4,468.6` | `3,523.8` | `2,005.6` | **`89.2%`** | `19,732,394 / 0` |

- **Stage A2 / B — Intel (`CB_OPT=1`, `20261229T005222Z-b744fc153235`) & AMD (`CB_OPT=2`, `20261229T010646Z-dbbdfd7c0e67`) 4-save confirmation (`2×1000`, `--timings all`, `32/32` complete each, `0` failures, no glibc on AMD):**

| Host | Run | Config | `clux` UPS (Δ) | `abucnasty` UPS (Δ) | `8M-ammo` UPS (Δ) | `8M-prom` UPS (Δ) | Geomean |
|---|---|---|---:|---:|---:|---:|---:|
| Intel | `run0` | `ctrl_strict` (`CB=1`) | `99.54` (`+0.00%`) | `144.36` (`+0.00%`) | `181.94` (`+0.00%`) | `65.65` (`+0.00%`) | `+0.00%` |
| Intel | `run1` | `+ FA_CB_SKIP=1` | `103.88` (`+4.36%`) | `162.65` (`+12.67%`) | `209.87` (`+15.35%`) | `68.83` (`+4.84%`) | **`+9.20%`** |
| Intel | `run2` | `+ FA_CB_SKIP=3` (vanilla-exact) | `102.49` (`+2.96%`) | `159.19` (`+10.28%`) | `207.33` (`+13.96%`) | `68.32` (`+4.06%`) | **`+7.72%`** |
| **Intel** | **`run3`** | **`+ FA_RELAXED=1`** | **`104.73` (`+5.21%`)** | **`165.90` (`+14.92%`)** | **`211.73` (`+16.37%`)** | **`69.63` (`+6.07%`)** | **`+10.53%`** |
| AMD | `run0` | `ctrl_cb2` (`CB=2`) | `64.48` (`+0.00%`) | `97.20` (`+0.00%`) | `123.13` (`+0.00%`) | `42.76` (`+0.00%`) | `+0.00%` |
| AMD | `run1` | `+ FA_CB_SKIP=1` | `66.77` (`+3.55%`) | `108.17` (`+11.28%`) | `139.54` (`+13.33%`) | `44.91` (`+5.01%`) | **`+8.22%`** |
| AMD | `run2` | `+ FA_CB_SKIP=3` (vanilla-exact) | `66.16` (`+2.60%`) | `106.71` (`+9.79%`) | `137.38` (`+11.57%`) | `44.32` (`+3.65%`) | **`+6.83%`** |
| **AMD** | **`run3`** | **`+ FA_RELAXED=1`** | **`67.17` (`+4.16%`)** | **`111.56` (`+14.77%`)** | **`140.69` (`+14.26%`)** | **`45.14` (`+5.55%`)** | **`+9.58%`** |

- **Determinism:** **16/16** intra-config `rep 0 == rep 1` checksum equality on both hosts; **`run2` (`FA_CB_SKIP=3`) matched `run0` vanilla checksums 4/4 identically on both hosts** (`clux 3977785850`, `abucnasty 1434922569`, `8M-ammo 946855692`, `8M-prom 2076321789`); and cross-CPU Intel vs AMD checksums matched identically for **every** run (`run0`, `run1`, `run2`, `run3`) across all 4 saves.
- **Decision:** **Keep & promote.** Massive improvement over Exp 27 (`+1.45 pp` Intel / `+0.66 pp` AMD for `FA_CB_SKIP=1`, **`+10.53%` Intel / `+9.58%` AMD** with `FA_RELAXED=1`, and **`+7.72%` Intel / `+6.83%` AMD 100% vanilla-exact** with `FA_CB_SKIP=3`).

---

### Exp 29 — `FA_EN_LAZY`: Vanilla-Exact Beacon Steady Fast-Path & Surplus-Power Multi-Tick Lazy `ElectricSourceGroup` — **WIN (`+0.61%` Intel / `+0.41%` AMD vanilla-exact, `+0.70 pp` Intel / `+0.67 pp` AMD on `FA_RELAXED=1`)**
- **Files:** `src/fa_en_lazy.c`, `src/fa_factorio.c`, `src/fa_sym.c`, `src/fa_types.h`, `src/fa_en.c`, `src/fa_alloc.c`, `factorio_alloc.c`, `tests/cases/en_lazy.c`.
- **Idea:** With `FA_RELAXED=1` (`FA_CB_SKIP=1` + `FA_EOL_SORT=7`) enabled, `electricNetworkUpdate` became the #1 non-entity critical-path bottleneck inside the 4-way `electricHeatFluidCircuitUpdate` wave (`0.53–0.78 ms` Intel / `0.76–1.07 ms` AMD).
  - Binary verification showed `Beacon::update()` (`0x270e360`) never modifies `es->energy` (only reads `availableEnergy()` at vtable `+0x28`; its draw is 100% `ElectricSourceGroup::drain`). Thus Beacon groups at steady `energy == bufferSize` can be skipped **100% vanilla-exact** (`FA_EN_LAZY=3`).
  - `FA_EN_LAZY=1` also implements a surplus-power multi-tick pre-funded `PREFUNDED` path (`M = K + 1`, period `K = FA_EN_LAZY_PERIOD`), and `FA_EN_LAZY=2` runs diagnostic telemetry + bitwise Beacon shadow verification.
  - All offsets (`mgr_tick_off`, `es_grp_off`, `net_input_off`, `net_usage_off`, `ElectricNetworkInputValues`/`UsageValues`, `PrototypeList<EntityPrototype>::indexToPrototype`, `_ZTV15BeaconPrototype`) and 11 invalidation hooks (`enm_load`, `esg_insert`, `esg_remove`, `esg_rem_net`, `esg_dtor`, `es_set_bsz`, `es_set_avail`, `enet_merge`, `esub_add_conn`, `esub_rem_conn`, `map_save`) are dynamically decoded with zero hardcoded VAs/offsets.
- **Unit tests & builds:** `make` + `make portable` clean (`-Wall -Wextra -Werror`), `check_prologue.sh` `ok` on both `.so` files, `PASS en_lazy` (including `BEACON_STEADY`, `PREFUNDED` conservation/flush, multi-network exclusion, total-blackout `factor == 0.0` flush, and mid-tick surplus-loss flush), `PASS en_sparse`.
- **Stage A1 — Intel 4-save shadow verification (`20261229T015750Z-6fe6c744590e`, `1×300`, `FA_EN_LAZY=2 FA_STATS=2`):**
  - `v=1 bcn_v=1 on=1 hk=11(fail=0)` on all 4 saves; **`8,972 / 8,972`** live Beacon calls verified bitwise with **`mm=0 ud_mm=0`** (`clux 2236/0`, `abucnasty 2366/0`, `8M-ammo 1640/0`, `8M-prom 2730/0`).
  - `hk_cnt=[ld=1, bsz=34..1103, sv=1]` confirmed all invalidation hooks fire cleanly.
- **Stage A2a — Intel mode & period ablation (`20261229T020214Z-66682cd36c9b`, `1×600`, `abucnasty` + `8M-ammo`, `--timings all`):**
  - `run1` (`FA_EN_LAZY=3`, vanilla-exact): **`+0.69%` geomean** (`abucnasty +0.97%`, `8M-ammo +0.41%`), **2/2 exact vanilla checksum match**, `electricNetworkUpdate` `0.799 -> 0.743 ms` (`-7.0%`) / `0.559 -> 0.530 ms` (`-5.2%`).
  - `run2` (`ctrl_relaxed`): `+14.61%`. `run3` (`lazy1_p8`): `+15.76%`. `run4` (`lazy1_p16`): `+15.56%`. `run5` (`lazy1_p32`): `+15.72%`. `run6` (`lazy1_p16_m16`): `+15.59%`. (Checksums for `run3–run6` matched `run2` identically — gain came from `BEACON_STEADY`.)
- **Stage A2b / B — Intel (`CB_OPT=1`, `20261229T020840Z-faafcd5d3c8c`) & AMD (`CB_OPT=2`, `20261229T022307Z-cc76a65d7e0d`) 4-save confirmation (`2×1000`, `--timings all`, `32/32` complete each, `0` failures, no glibc on AMD):**

| Host | Run | Config | `clux` UPS (Δ) | `abucnasty` UPS (Δ) | `8M-ammo` UPS (Δ) | `8M-prom` UPS (Δ) | Geomean |
|---|---|---|---:|---:|---:|---:|---:|
| Intel | `run0` | `ctrl_strict` (`CB=1`) | `99.61` (`+0.00%`) | `144.28` (`+0.00%`) | `182.07` (`+0.00%`) | `65.62` (`+0.00%`) | `+0.00%` |
| Intel | `run1` | `+ FA_EN_LAZY=3` (vanilla-exact) | `99.86` (`+0.25%`) | `146.01` (`+1.19%`) | `183.51` (`+0.79%`) | `65.76` (`+0.21%`) | **`+0.61%`** |
| Intel | `run2` | `prev_relaxed` (`FA_RELAXED=1`) | `104.67` (`+5.08%`) | `166.08` (`+15.11%`) | `211.81` (`+16.33%`) | `69.63` (`+6.12%`) | `+10.54%` |
| **Intel** | **`run3`** | **`FA_RELAXED=1 + FA_EN_LAZY=3`** | **`105.02` (`+5.43%`)** | **`167.75` (`+16.27%`)** | **`213.88` (`+17.47%`)** | **`69.77` (`+6.32%`)** | **`+11.24%`** |
| AMD | `run0` | `ctrl_cb2` (`CB=2`) | `64.38` (`+0.00%`) | `97.55` (`+0.00%`) | `122.55` (`+0.00%`) | `42.84` (`+0.00%`) | `+0.00%` |
| AMD | `run1` | `+ FA_EN_LAZY=3` (vanilla-exact) | `64.61` (`+0.35%`) | `98.07` (`+0.54%`) | `122.81` (`+0.21%`) | `43.07` (`+0.54%`) | **`+0.41%`** |
| AMD | `run2` | `prev_relaxed` (`FA_RELAXED=1`) | `67.14` (`+4.28%`) | `110.35` (`+13.13%`) | `140.93` (`+15.00%`) | `44.89` (`+4.79%`) | `+9.19%` |
| **AMD** | **`run3`** | **`FA_RELAXED=1 + FA_EN_LAZY=3`** | **`67.37` (`+4.63%`)** | **`112.51` (`+15.34%`)** | **`139.85` (`+14.12%`)** | **`45.30` (`+5.76%`)** | **`+9.86%`** |

- **Determinism:** **16/16** intra-config `rep 1 == rep 2` on Intel and **16/16** on AMD; **16/16** cross-CPU Intel == AMD checksum equality across all 4 runs × 4 saves; **`run1 == run0`** (vanilla-exact) **4/4** on both hosts; **`run3 == run2`** (`relaxed_bcn == prev_relaxed`) **4/4** on both hosts.
- **Decision:** **Keep.** `FA_EN_LAZY=3` is a clean, **100% vanilla-exact** win (`+0.61%` Intel / `+0.41%` AMD, `+0.70 pp` / `+0.67 pp` stacked on `FA_RELAXED=1`, up to **`+1.19%` `abucnasty`** / **`+0.79%` `8M-ammo`**).

---

## Abandoned R&D Branches (Tested & Removed)

### Virtual Page Meshing (`heuristic` branch) — **Removed**
- **Idea:** Zero-move physical heap compaction via virtual page meshing (`FA_MESH=1/2/3/4`, `FA_MESH_PERIOD=300`, `FA_STATS=2`), from `~/tmp/pdb_enhanced_heretical_r_d_design.md`.
- **Session:** `20261226T063405Z-6a41854f783c` (`9a2fc91`, `incomplete` — aborted after severe regressions; AMD swap `pswpout: 3072`, Intel `pswpout: 122`).

| Run | Flag | AMD `clux` (vs `diag_zone0`) | Intel `clux` | Intel `8M-prom` | Intel Geomean |
|---|---|---:|---:|---:|---:|
| `run0` | `FA_MESH=4` (`diag_zone0`) | `61.29` (`+0.00%`) | `95.43` (`+0.00%`) | `61.21` (`+0.00%`) | `+0.00%` |
| `run1` | `FA_MESH=1` (`mesh1_pure`) | `58.73` (`-4.18%`) | `91.77` (`-3.83%`) | `58.31` (`-4.74%`) | **`-4.28%`** |
| `run2` | `FA_MESH=2` (`mesh2_broad`) | `54.81` (`-10.57%`) | `87.75` (`-8.04%`) | `56.18` (`-8.21%`) | **`-8.13%`** |
| `run3` | `FA_MESH=3` (`mesh3_all`) | incomplete | `52.10` (`-45.41%`) | `13.09` (`-78.62%`) | **`-65.84%`** |

- **Decision:** Scrapped and branch deleted. Page-remapping / TLB overhead far exceeded any physical locality benefit.

### Deterministic Speculative Multi-Surface Execution (`heretic` branch) — **Removed**
- **Do not try again without a new idea for the join.** The owner reports that the join took too long. The sessions below hold no join times. There was already only one join per tick. See Exp 57.
- **Idea:** Parallel multi-surface execution via copy-on-write page-diffing (`FA_HERETIC=1/2`), Intel-only, from `~/tmp/pdb_enhanced_heretical_r_d_design.md`.
- **Gate session:** `20261226T065843Z-ed0138f3cf81` (`953b184`, Intel, 4 saves, `1×`, `complete`):
  - `baseline` (`FA_HERETIC=0`): `clux` `94.95`, `abucnasty` `129.80`, `ammo` `152.66`, `8M-prom` `60.90`.
  - `heretic_gate` (`FA_HERETIC=1 FA_HERETIC_DETAIL=1`): `clux` `93.03` (`-2.02%`), `abucnasty` `127.47` (`-1.80%`), `ammo` `149.23` (`-2.25%`), `8M-prom` `60.22` (`-1.11%`) — Intel geomean **`-1.80%`**.
- **Parallel CoW fork attempts (Intel):**
  - `20261226T071707Z-7bd904cba4ae` (`8fe2a11`, `FA_HERETIC=2`, 6 threads guard/fast): `incomplete` (only `run0` `clux` `94.97` completed).
  - `20261226T072732Z-fb319edfe9d0` (`688f6a8`, `FA_HERETIC=2`, 6t/4t fast): `incomplete` — manually killed after stalling indefinitely at 200% CPU during loading.
- **Decision:** Stopped and branch deleted.

---

## Exp 29 — `FA_AC_RELAXED=3` (Idea #3 Phase 1: `AsteroidCollector::update` Discovery & Counter Probe)

- **Date:** 2026-12-29 · **Branch:** `2.1.28-experiemental` (uncommitted on top of `96da217`)
- **Session:** `20261229T054524Z-b9422778cbd2` (Intel, `1×1000` ticks, all 4 saves, `--timings all --perf none --tests none`)
- **Config:** `run0` = `FA_ALL_OPT=1 FA_RELAXED=1` vs `run1` = `FA_ALL_OPT=1 FA_RELAXED=1 FA_AC_RELAXED=3 FA_STATS=2`
- **Discovery & correctness:**
  - `ac_rel:req=3,on=1(reason=0,v=1,err=0,bv=1,berr=0)` on all 4 saves (note: `AsteroidCollector::update()` has **6** direct calls to `moveToValidEv`, not 4 — 2 early cleanup calls before the arm loop + 4 in selection/cleanup).
  - **8/8 complete, 0 failed, `Checksum: match`** (`run1 == run0`) on all 4 saves.
  - **0 self-consistency errors across all 12,749,811 candidate visits:** `unexp_act=0`, `early_exit=0`, `bad_idx=0`, `unexp_er=0`, `reent=0`, `other_tid=0`, `own=0`, `fp=0`, `flong=0`, `cbwe=0`.
- **Whole-tick / `AsteroidCollector` share (`timings.csv`, `tick >= 100`, `run0` unprobed):**

| Save | `wholeUpdate` (ms) | `AsteroidCollector` (ms) | AC Share |
|---|---:|---:|---:|
| `clux-5M-prom-106` | 9.3393 | 1.1195 | **11.99%** |
| `mrx8024-8M-prom` | 14.0064 | 1.6641 | **11.88%** |
| `dmb_abucnasty_2026_08_28` | 5.8377 | 0.0816 | 1.40% |
| `mrx8024-8M-ammo` | 4.4157 | 0.0369 | 0.84% |

- **`[FA AC_SCAN]` cycle breakdown inside `AsteroidCollector::update()` (note: includes probe overhead on hot `visits`):**

| Save | `scans` | `visits` | `scan` % | `mtv_loop` % | `mtv_init`+`clean` % | `harv` % | `settgt` % | `blend` % |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 74,603 | 5,437,894 | **34.3%** | 5.5% | 1.7% | 0.1% | **39.0%** | 1.4% |
| `mrx8024-8M-prom` | 107,149 | 7,289,487 | **32.6%** | 5.3% | 1.2% | 0.1% | **40.5%** | 1.5% |
| `dmb_abucnasty` | 11,889 | 18,173 | 3.7% | 0.4% | 1.4% | 0.3% | 15.8% | 0.4% |
| `mrx8024-8M-ammo` | 1,722 | 4,257 | 2.3% | 0.2% | 0.7% | 0.3% | 53.8% | 1.1% |

- **Scan-length histograms (`init_len` / `visit_len`):**
  - `clux`: `32+` = **48,425 / 74,603 (64.9%)** of scans, **3,820,375 / 5,437,894 (70.3%)** of visits; `< 4` = only 12,543 scans (16.8%).
  - `8M-prom`: `32+` = **64,124 / 107,149 (59.8%)** of scans, **5,051,483 / 7,289,487 (69.3%)** of visits; `< 4` = only 12,004 scans (11.2%).
- **Simulated 4-wide prefix skip rates (non-overlapping cursor, live-verified against native Factorio):**

| Save | `sim1` exact consumed | `sim1` `mtv_skip` | `sim4` same-ID consumed | `sim4` `mtv_skip` | Top `sim1` rejections |
|---|---:|---:|---:|---:|---|
| `clux-5M-prom-106` | **4,651,315 (85.5%)** | 4,249,470 | **4,848,728 (89.2%)** | 4,568,891 | `res=488,859`, `nul=15,401`, `fmiss=2` |
| `mrx8024-8M-prom` | **6,119,357 (83.9%)** | 5,607,570 | **6,389,456 (87.7%)** | 6,044,669 | `res=731,295`, `nul=22,601`, `fmiss=2` |
| `dmb_abucnasty` | 1,827 (10.1%) | 1,401 | 1,927 (10.6%) | 1,520 | `res=33` |
| `mrx8024-8M-ammo` | 803 (18.9%) | 497 | 1,027 (24.1%) | 691 | `res=372`, `nul=13`, `fmiss=2` |

- **`AUSLBlendData::applyBlend` stats:**
  - Only **1.4%–1.5%** of `AsteroidCollector::update()` cycles on `clux`/`8M-prom` (`55,355` / `85,260` calls, all `p2`, 90%+ in `32+` segment bucket; 0 calls from `srch`/`foc`/`set`/`oth`).
- **Go / No-Go Verdict:**
  - **Candidate selection AVX2 kernel (Modes 1 & 4): STRONG GO.** Scans are overwhelmingly long (`32+` = ~60–65% of scans, ~70% of visits), **`sim1` exact skips 83.9%–85.5%** of all candidate visits (and `4.25M–5.61M` `moveToValid` calls per 1,000 ticks) with **0 errors**, and `sim4` (same-ID) adds another ~3.7% (`87.7%–89.2%`). With `scan` accounting for ~33–34% of `AsteroidCollector::update()` (even before separating out probe overhead, likely ~20–25%+ real time on ~12% whole-game share), a 4-wide AVX2 no-FMA kernel has clear headroom to clear the +0.6% whole-game UPS bar.
  - **`AUSLBlendData::applyBlend` (§9): SKIP.** Only ~1.4–1.5% of collector time (~0.17% of `wholeUpdate`).
  - **Bonus finding:** `setAsteroidChunkTarget` is **39.0%–40.5%** of `AsteroidCollector::update()` on the space saves — worth keeping in mind if we want a follow-up target after the scan kernel.


---

## Exp 30: `FA_AC_RELAXED` Phase 2 — Live 4-Wide AVX2 Candidate-Selection Kernel (Modes 1, 2, 4)

- **Date:** 2026-12-29
- **Branch:** `2.1.28-experiemental` (uncommitted on top of `96da217`)
- **Implementation:**
  - Hardened `fa_decode_ac_relaxed()` in `src/fa_factorio.c` (contiguous 32B chunk geometry check, exact 4-instruction Mode 4 winner-store sequence, FP comparison opcode checks).
  - Implemented baseline-safe runtime CPUID/OSXSAVE/XCR0/AVX2 gating (`fa_acr_has_avx2_os`), exact binary64 non-contracting 4-wide AVX2 no-FMA kernel (`fa_acr_avx2_prefix`), Mode 2 shadow verifier, and single-site live RX bridge (`acr_emit_live_stub` at `0x29466d5` -> `0x2946690`).
  - **Codegen audit:** `matched=1 fma=0 zmm=0 vzeroupper>=1` on `libfactorio_alloc.so`, `libfactorio_alloc_portable.so` (`x86-64`), `libfa_v3.so`, and `libfa_clang.so`.
  - **Local tests:** `check_prologue.sh` passed on all 7 `.so`s; `tests/cases/ac_relaxed.c` (ISA matrix, exact-vs-FMA boundary case, 16 masks, Mode 4 stale-mask, 10,000 randomized differential seeds, guard pages, and `test_live_bridge` on aligned/misaligned RSP) passed on `test` (`FA_SYM=1/0`), `ubsan`, and `clang`.
  - **Bug fixed between Stage A and Stage B:** `acr_emit_live_stub()` initially emitted `\x4b\x8d\x7c\x07\xff` (`lea rdi, [r15+r8-1]`) instead of `\x4d\x8d\x7c\x07\xff` (`lea r15, [r15+rax-1]`), causing $O(N^2)$ re-scans, and used `rel8` instead of `rel32` for stub bypass jumps. Both were fixed and covered by `test_live_bridge`.

### Stage A — Intel Shadow & Correctness (`20261229T060215Z-efa0a3dfe84b`, `1×1000` ticks, all 4 saves)

- **Result:** 16/16 complete, **100% checksum match** across `base`, `shadow_m2` (`FA_AC_RELAXED=2`), `live_m1` (`=1`), and `live_m4` (`=4`).
- **Shadow verification (`FA_AC_RELAXED=2`):** **0 errors** across all 4 saves (`avx_diff=0`, `bad_state=0`, `bad_win=0`, `unexp_act=0`, `unexp_harv=0`, `unexp_er=0`, `early_exit=0`, `bad_idx=0`):
  - `clux-5M-prom-106`: `m1` `calls=1,072,983 k0=671,138 cons=4,651,315(85.5%) mtv_skip=4,249,470 verified=401,845`; `m4` `calls=756,632 k0=476,795 cons=4,848,728(89.2%) mtv_skip=4,568,891 verified=279,837`.
  - `mrx8024-8M-prom`: `m1` `calls=1,513,418 k0=1,001,631 cons=6,119,357(83.9%) mtv_skip=5,607,570 verified=511,787`; `m4` `calls=1,082,224 k0=737,437 cons=6,389,456(87.7%) mtv_skip=6,044,669 verified=344,787`.

### Stage B — Intel & AMD Live Performance (`20261229T061608Z-d10c2c28a7e8`, `2×1500` ticks, `FA_STATS=0`, `tick >= 100`)

Configs: `run0` = `FA_ALL_OPT=1 FA_RELAXED=1`, `run1` = `+ FA_AC_RELAXED=1`, `run2` = `+ FA_AC_RELAXED=4`. Checksums: **24/24 complete, 100% match** (`rep 1 == rep 2`, `run1 == run2 == run0`, `Intel == AMD`).

| Host | Save | `run0` wu (ms) | `run1` m1 (ms / UPS %) | `run2` m4 (ms / UPS %) | `run0` AC (ms) | `run1` AC (%) | `run2` AC (%) |
|---|---|---:|---:|---:|---:|---:|---:|
| Intel | `clux-5M-prom-106` | 9.3830 | 9.4773 / -0.99% | 9.4793 / -1.02% | 1.1138 | 1.2175 (+9.31%) | 1.2087 (+8.52%) |
| Intel | `mrx8024-8M-prom` | 14.0362 | 14.1967 / -1.09% | 14.1946 / -1.08% | 1.6536 | 1.8108 (+9.51%) | 1.7985 (+8.77%) |
| AMD | `clux-5M-prom-106` | 14.6894 | 14.7125 / -0.15% | 14.7071 / -0.13% | 1.6137 | 1.6414 (+1.72%) | 1.6242 (+0.65%) |
| AMD | `mrx8024-8M-prom` | 21.9837 | 21.9184 / +0.29% | 21.9099 / +0.34% | 2.4277 | 2.4616 (+1.39%) | 2.4493 (+0.89%) |

- **Geomean UPS:** Intel `m1` **-1.04%**, `m4` **-1.05%** | AMD `m1` **+0.07%**, `m4` **+0.10%**.
- **Verdict: NO-GO / DO NOT ENABLE.** Despite exact correctness and 84–89% visit consumption, `AsteroidCollector` time increased on both Intel (+8.5% to +9.5%) and AMD (+0.65% to +1.72%). Stage C skipped. Likely culprit: high `k0` rate (62–68% of helper calls return `k=0`), stub save/restore + indirect call overhead, and AVX-SSE transition cost on Intel P-cores (even with `vzeroupper`).


---

## Exp 31: `FA_CRAFT_MID` Stage 1 — Discovery & Shadow Verification (Idea #4)

- **Date:** 2026-12-29
- **Branch:** `2.1.28-experiemental` (uncommitted on top of `0002ae9`)
- **Implementation:**
  - Zero-hardcoded-VA decoder `fa_decode_craft_mid()` in `src/fa_factorio.c` (validating `CraftingMachine::update`, `AssemblingMachine`/`Furnace` `useRecipeOnSource`, `craftWithCurrentRecipe`, `tryToProduceAndEject` with exact `1e-6` epsilon, `ElectricEnergySource::extractEnergyAndPollute`, `updateAnimationState`, `Chunk::pollute`, exact vtables excluding `RocketSilo`, and `PrototypeList<RecipePrototype>::indexToPrototype`).
  - Exact scalar SSE2 binary64 kernel `src/fa_craft_mid.c` (`fp-contract=off`), hooked at the depth-2 `EntityOrderList` call sites (`FA_EOL_OPT=2`, `FA_EOL_WIN=0/4`, `FA_EOL_DYN=0`), opt-in (`cfg_craft_mid = 0` by default, NOT in `FA_ALL_OPT` or `FA_RELAXED`).
  - **Local tests & audit:** Full build matrix passed (`native`, `x86-64` portable, `libfa_test.so`, `libfa_ubsan.so`, `libfa_clang.so`, `libfa_v3.so`, `libfa_v4.so`), `check_prologue.sh` ok on all 6 `.so`s, `tests/cases/craft_mid.c` passed under `FA_SYM=1/0`, `ubsan`, `clang`; `craft_opt` and `eol_opt` passed; FMA audit `matched=13, fmas=0` on all 4 audited `.so`s.
- **Session:** Intel `20261229T065042Z-be712e46b442` (`1×1000` ticks, all 4 saves, `FA_STATS=2`, 16/16 complete).
- **Activation:** `cmid:req=2/3,mask=0x3,on=0x3(reason=0,v=1,err=0)` on every run.
- **Shadow correctness (`FA_CRAFT_MID=2`, vanilla + relaxed):** **0 mismatches, 0 unverified, 0 other_tid, 0 reentry, 0 unexpected returns** across **~18.56M verified visits**; exact invariant `accepted + sum(first_miss) == visits` held everywhere.

| Save | Class | Visits | Accepted | Quiet acc / Active-poll acc | Top rejection reasons |
|---|---|---:|---:|---:|---|
| `dmb_abucnasty` | `asm` | 5,587,474 | 1,529,413 (27.4%) | 332,014 / 1,197,399 | `health=2,608,000`, `ord_due=349,474`, `bonus_due=318,828`, `finishing=312,617`, `mixed=298,047` |
| `dmb_abucnasty` | `fur` | 956,411 | 280,666 (29.3%) | 24,660 / 256,006 | `dropTarget=512,886` (`dsup=422,107`), `finishing=151,533` |
| `mrx8024-8M-ammo` | `asm` | 3,890,228 | 1,550,606 (39.9%) | 272,013 / 1,278,593 | `health=1,642,000`, `finishing=347,242`, `bonus_due=153,355` |
| `mrx8024-8M-ammo` | `fur` | 988,957 | 380,282 (38.5%) | 152 / 380,130 | `finishing=340,623`, `dropTarget=243,704` (`dsup=189,043`) |
| `clux-5M-prom-106` | `asm` | 4,794,796 | 1,988,972 (41.5%) | 485,295 / 1,503,677 | `health=1,120,000`, `finishing=547,574`, `bonus_due=423,141`, `mixed=299,162` |
| `clux-5M-prom-106` | `fur` | 598,343 | 215,879 (36.1%) | 27 / 215,852* | `finishing=198,276`, `dropTarget=174,070` (`dsup=153,593`) |
| `mrx8024-8M-prom` | `asm` | 7,017,775 | 2,777,423 (39.6%) | 899,078 / 1,878,345 | `health=1,642,000`, `finishing=882,231`, `bonus_due=606,851`, `mixed=467,139` |
| `mrx8024-8M-prom` | `fur` | 1,515,931 | 552,037 (36.4%) | 40,252 / 511,785 | `dropTarget=478,974` (`dsup=414,480`), `finishing=462,669` |

*(Note: `clux` `fur` `ptab` exact active-poll accepted = `194,515`, quiet accepted = `21,364`.)*

- **Key Stage 1 finding:** In addition to active pollution (~78% of accepted visits), two conservative v1 guards excluded large fractions of mid-recipe visits: `rej[9]` (`proto.producing != 0.0f`, **23–47%** of `asm` visits) and `rej[2]` (`dropTarget != NULL` with native suppression bit `0x40`, **44–54%** of `fur` visits).


---

## Exp 32: `FA_CRAFT_MID` Stage 2 — Intel & AMD Live Performance (`2×1500`, `FA_STATS=0`)

- **Date:** 2026-12-29
- **Sessions:** Intel `20261229T065844Z-7d9b3e1df06d` (20/20 complete), AMD `20261229T071048Z-c31a66d7b13a` (20/20 complete).
- **Configs:** `run0` = `FA_ALL_OPT=1 FA_RELAXED=1`, `run1` = `wrap` (`=4`), `run2` = `asm` (`=1 MASK=1`), `run3` = `fur` (`=1 MASK=2`), `run4` = `both` (`=1 MASK=3`).
- **Checksums:** **100% match** on both Intel (20/20) and AMD (20/20) (`rep 1 == rep 2`, `variant == base`).

| Host | Save | `base` wu (ms) | `wrap` (UPS %) | `asm` (UPS %) | `fur` (UPS %) | `both` (UPS %) | `base` asm/fur (ms) | `both` asm/fur (ms) |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| Intel | `dmb_abucnasty` | 5.8405 | -0.09% | -0.37% | -0.04% | -0.41% | 0.4972 / 0.5439 | 0.5190 / 0.5491 |
| Intel | `mrx8024-8M-prom` | 14.0538 | -0.09% | -0.32% | -0.09% | -0.42% | 0.9435 / 0.7357 | 0.9798 / 0.7437 |
| AMD | `dmb_abucnasty` | 8.6089 | -0.69% | -1.17% | -1.29% | -0.97% | 0.8343 / 0.7717 | 0.8817 / 0.7778 |
| AMD | `mrx8024-8M-prom` | 21.8874 | -0.01% | -0.16% | -0.32% | -0.79% | 1.5059 / 1.0042 | 1.5739 / 1.0183 |

- **Geomean UPS vs `base`:**
  - **Intel:** `wrap` **-0.09%**, `asm` **-0.34%**, `fur` **-0.06%**, `both` **-0.41%**.
  - **AMD:** `wrap` **-0.35%**, `asm` **-0.67%**, `fur` **-0.81%**, `both` **-0.88%**.
- **Verdict: NO-GO / DO NOT ENABLE.** Despite exact correctness (0 shadow mismatches across 18.56M visits, 100% checksum match on both hosts), `FA_CRAFT_MID` regressed both `AssemblingMachine` (+4.0–4.5% on Intel, +4.5–5.7% on AMD) and `Furnace` (+1.0–1.1% on Intel, +0.8–1.4% on AMD). Likely root cause: per-visit proof overhead on the 60–73% rejected visits (including `memset`, `stmxcsr`, vector bounds checks) plus calling `ElectricEnergySource::extractEnergyAndPollute` out-of-line instead of vanilla's inlined electric arm. Kept strictly opt-in (`cfg_craft_mid = 0`, NOT in `FA_ALL_OPT` or `FA_RELAXED`).


## Exp 33 — `FA_TL_SCHEDULE` Stage 1: Discovery, Pass A Census, Pass B Shadow/Audit/Replay (Intel `20261229T074319Z-1fe06763a79d`)

Implemented opt-in `FA_TL_SCHEDULE` (`0`=off, `1`=live bounded suffix promotion, `2`=shadow/audit/replay, `3`=Pass A boundary census, `4`=two-bank identity control; NOT in `FA_ALL_OPT` or `FA_RELAXED`) in `src/fa_tl_schedule.c` with zero-hardcoded-VA decoder `fa_decode_tl_schedule_buf()` in `src/fa_factorio.c` and unit tests in `tests/cases/tl_schedule.c`.

- **Local verification:** `make`, `make PORTABLE_ARCH=x86-64 portable`, and all 6 test `.so`s (`libfa_release.so`, `libfa_test.so`, `libfa_ubsan.so`, `libfa_clang.so`, `libfa_v3.so`, `libfa_v4.so`) built cleanly with `-Wall -Wextra -Werror`. All 8 `.so`s passed `tests/check_prologue.sh`. `tests/build/tl_schedule` passed under `libfa_test.so` (`FA_SYM=1` and `FA_SYM=0`), `libfa_ubsan.so`, and `libfa_clang.so`.
- **Stage 1 Intel (`1×1000`, all 4 saves, `FA_ALL_OPT=1 FA_RELAXED=1 FA_STATS=2`, `--timings all`):** 8/8 complete, 100% checksum match. Decoder passed on Factorio 2.1.28: `tl_sched:on=1(reason=0,v=1,bid=1,err=0)`.
- **Independence & Output Audit (Pass B, mode 2):** **0 errors** across all 4 saves (`out_ph=1000`, `bad_tkt=0`, `bad_ord=0`, `bad_act=0`, `cross_dir=0`, `cross_side=0`, `cross_spl=0`, `drop_tr=0`):
  - `abucnasty`: `lines=353,935`, `links=739,607`
  - `8M-ammo`: `lines=668,866`, `links=1,150,309`
  - `clux`: `lines=486,058`, `links=1,148,142`
  - `8M-prom`: `lines=850,957`, `links=1,451,155`

| Save | `avg_N` | `promoted/1000` | `avg_H` | `avg_plan` | `span` | `exit_spr` | `idle/W` | `obs` (n=16) | `nat_sim` | `b256_64` (hits) | `part64` | `lpt/floor` | `last_h2` | `last_s256` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| abucnasty | 1098.7 | 982 | 1.96 | 4.77 us | 448.4 us | 124.8 us | 108.4 us | 438.6 us | 383.6 us | **345.1 us** (16) | 289.9 us | 268.5 us | 16/16 | 9/16 |
| 8M-ammo | 548.9 | 817 | 10.66 | 3.86 us | 318.6 us | 55.8 us | 40.8 us | 361.7 us | 324.7 us | 325.5 us (12) | 331.5 us | 267.3 us | 16/16 | 16/16 |
| clux | 1191.0 | 964 | 6.20 | 5.23 us | 606.1 us | 27.6 us | 20.2 us | 563.3 us | 499.0 us | 488.0 us (16) | 483.8 us | 475.1 us | 16/16 | 14/16 |
| 8M-prom | 1230.9 | 622 | 4.75 | 5.01 us | 876.4 us | 173.3 us | 146.6 us | 839.9 us | 794.5 us | 798.1 us (9) | 872.9 us | 654.2 us | 0/16 | 0/16 |

## Exp 34 — `FA_TL_SCHEDULE` Stage 2: Live Benchmarks (Intel `20261229T074755Z-d6c69731c8a3`, AMD `20261229T080038Z-ecde03c0b9cc`)

`2×1500` ticks, `FA_STATS=0`, `--timings all`, all 4 saves, `FA_ALL_OPT=1 FA_RELAXED=1` + `FA_TL_SCHEDULE=0` (`base`), `4` (`id`, two-bank identity control), `1` (`live`, bounded suffix promotion `S=min(256, N/2), thresh=64, H<=W`).

- **Determinism:** **100% checksum match** — 24/24 Intel (`rep 1 == rep 2`, `variant == base`), 24/24 AMD (`rep 1 == rep 2`, `variant == base`), **12/12 cross-host (`Intel == AMD`)**.

| Save | Intel `id` UPS | Intel `live` UPS | Intel `live` `TL` ms (delta) | AMD `id` UPS | AMD `live` UPS | AMD `live` `TL` ms (delta) |
|---|---:|---:|---:|---:|---:|---:|
| abucnasty | +0.01% | **+0.44%** | **0.4469 (-7.06%, -34.0 us)** | -2.14% | **+0.83%** | **0.6786 (-8.95%, -66.7 us)** |
| 8M-ammo | -0.04% | -0.04% | 0.3497 (-0.68%, -2.4 us) | -1.36% | **+0.65%** | 0.5757 (-0.26%, -1.5 us) |
| clux | +0.02% | +0.02% | 0.6456 (+0.34%, +2.2 us) | +0.13% | -0.19% | 1.0032 (+0.93%, +9.3 us) |
| 8M-prom | -0.08% | -0.10% | 0.8942 (+0.97%, +8.6 us) | +0.20% | +0.43% | 1.2728 (+0.46%, +5.9 us) |
| **Geomean** | **-0.02%** | **+0.08%** | — | **-0.80%** | **+0.43%** | — |

- **Verdict: PROMISING (keep opt-in for now, strong candidate for `FA_TL_SCHED_WIN`/`THRESH` tuning or `part64`).** Deterministic and cross-host identical (12/12 `Intel == AMD`). Matches the Stage 1 offline prediction closely on `abucnasty` (`-34.0 us` actual vs `-38.5 us` predicted on Intel; `-66.7 us` / `-8.95%` TL and `+0.83%` UPS on AMD). Overall geomean is `+0.08%` Intel / `+0.43%` AMD. Kept strictly opt-in (`cfg_tl_schedule = 0`, NOT in `FA_ALL_OPT` or `FA_RELAXED`) pending user decision on committing, tuning, or widening to `part64`.

## Exp 35 — `FA_AGT_IDLE` Stage 1: Census & Shadow (Intel `20261229T091333Z-706899d4ec03`)

Implemented opt-in `FA_AGT_IDLE` (`0=off`, `1=live`, `2=shadow`, `3=census`, `4=identity`; NOT in `FA_ALL_OPT` or `FA_RELAXED`) with zero-hardcoded-VA decoder (`fa_agt_decode_buf` / `fa_decode_agt_idle`), pure IEEE-754 integer radius decode, exact collision mask matcher, bounded spatial probe (`Plant` & `Tree` vtables only, `max_cells=9`, `max_conns=4`), and preheader stub at `0x296a5c5..0x296a5cc` in `AgriculturalTower::tryObtainingTask`.

- **Local verification:** `make`, `make PORTABLE_ARCH=x86-64 portable`, and all 6 test `.so`s (`libfa_release.so`, `libfa_test.so`, `libfa_ubsan.so`, `libfa_clang.so`, `libfa_v3.so`, `libfa_v4.so`) + `tests/build/agt_idle` built cleanly with `-Wall -Wextra -Werror`. All 8 `.so`s passed `tests/check_prologue.sh`. `tests/build/agt_idle` passed under `libfa_test.so` (`FA_SYM=1` and `FA_SYM=0`), `libfa_ubsan.so`, and `libfa_clang.so`.
- **Stage 1 Intel (`1×1000`, all 4 saves, `FA_ALL_OPT=1 FA_RELAXED=1 FA_STATS=2`, `--timings all`):** 8/8 complete, 100% checksum match. Decoder passed on Factorio 2.1.28: `agt_idle:on=1(reason=0,v=1,bid=1,err=0)`.
- **Shadow verification (mode 2):** **0 mismatches** across all 4 saves (`ver_rej` = 100% of predicted rejections, `ver_cont` = 100% of non-empty continuations).

| Save | `seeds` | `sum_N` | `sum_k` | `cand` | `sum_k/cand` | `first_coll_hit` | `probe_cyc` | `cand_cyc` | `ver_rej` | `mismatch` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| clux | 10,519 | 504,912 | 165,322 | 459,490 | **36.0%** | 93.5% | 27.7M | 91.4M | 165,322 | **0** |
| abucnasty | 12,421 | 596,208 | 226,989 | 554,370 | **40.9%** | 95.1% | 34.7M | 106.9M | 226,989 | **0** |
| 8M-ammo | 17,277 | 829,296 | 305,037 | 723,224 | **42.2%** | 99.1% | 48.2M | 131.7M | 305,037 | **0** |
| 8M-prom | 19,740 | 947,520 | 332,334 | 836,417 | **39.7%** | 97.0% | 54.2M | 156.9M | 332,334 | **0** |

- **Top `unknown_vptr` early stops (preventing longer prefixes):** `UndergroundBelt` (`0x3f2b780`, #1 on all 4 saves), `ElectricPole` (`0x3e83130`), `Inserter` (`0x3eb20c8`), `AgriculturalTower` (`0x3e46448`), `TransportBelt` (`0x3f248d0`), `ResourceEntity` (`0x3ef7ef8`).

## Exp 36 — `FA_AGT_IDLE` Stage 2: Live Benchmarks (Intel `20261229T091802Z-8b4853692e47`)

`2×1500` ticks, `FA_STATS=0`, `--timings all`, all 4 saves, `FA_ALL_OPT=1 FA_RELAXED=1` + `FA_AGT_IDLE=0` (`base`), `4` (`id`), `1` (`live`, v1 `Plant` + `Tree` only).

- **Determinism:** **100% checksum match** — 24/24 Intel (`rep 1 == rep 2`, `live == id == base`).

| Save | `base` UPS | `id` UPS delta | `live` UPS delta | `base` AGT (µs) | `id` AGT (µs) | `live` AGT (µs) | AGT delta | AGT share |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| clux | 105.21 | +0.03% | +0.02% | 110.40 | 111.44 | 110.22 | -0.16% | 1.18% |
| abucnasty | 168.00 | +0.15% | +0.07% | 87.98 | 88.11 | **86.57** | **-1.60%** | 1.51% |
| 8M-ammo | 214.76 | -0.00% | +0.02% | 188.59 | 190.00 | **185.67** | **-1.54%** | 4.21% |
| 8M-prom | 70.15 | +0.02% | +0.01% | 222.05 | 222.50 | **219.84** | **-1.00%** | 1.58% |
| **Geomean** | — | **+0.05%** | **+0.03%** | — | — | — | — | — |

- **Verdict: CORRECT & CLEAN (keep opt-in, NOT committed).** `FA_AGT_IDLE` v1 (`Plant` + `Tree` only) is 100% deterministic (0 shadow mismatches, 24/24 Intel checksum match) and trims `AgriculturalTower` by `-1.0%` to `-1.6%` (`-1.4` to `-2.9 us/tick`), but whole-game UPS impact is within noise (`+0.03%` geomean) because `unknown_vptr` (`UndergroundBelt`, `ElectricPole`, `Inserter`, `AgriculturalTower`, `TransportBelt`, `ResourceEntity`) stops prefixes early on 70–80% of seeds. Next step (if pursuing further): whitelist verified pure vtables and/or measure AMD.


## Exp 37 — `FA_SURFACE_PHASE` (Stage A) & `FA_SURFACE_AC` (Stage B): SpacePlatform Deferred Tail & Parallel AsteroidCollector Phase 1

Implemented strictly opt-in `FA_SURFACE_PHASE` (`0..3`, default `0`) and `FA_SURFACE_AC` (`0..1`, default `0`, with `FA_SURFACE_THREADS=0..8` and `FA_SURFACE_AC_MIN_ENTS=32`; NOT in `FA_ALL_OPT` or `FA_RELAXED`) in `src/fa_surface_phase.c`, with zero-hardcoded-VA decoder `fa_decode_surface_phase()` in `src/fa_factorio.c` and unit tests in `tests/cases/surface_phase.c`.

- **Stage A (`FA_SURFACE_PHASE`):** Lifts SpacePlatform slots 63–65 (`AsteroidCollector`, `Asteroid`, `Thruster`) out of `Surface::update()` to run after the `Map::surfaces` loop, and splits `AsteroidCollector::update()` at `0x2946d5d` (Phase 1 vs Phase 2).
- **Stage B (`FA_SURFACE_AC`):** Adds a persistent futex/spin worker pool (`FaSphPool`), topology-aware CPU pinning excluding `main_cpu` and its HT siblings, worker-safe local list walking (zero `Map+0x80` writes), depth-2 prefetching without `eol_sort_maybe`, deterministic energy-source pre-scan guard, heaviest-first task ordering with `surf_idx` tie-breaking, MXCSR sync, clean shutdown in `on_exit_stats()`, and fork-safe `atfork_child()`.
- **Local verification:** All 8 `.so`s (`libfactorio_alloc.so`, `libfactorio_alloc_portable.so`, `libfa_release.so`, `libfa_test.so`, `libfa_ubsan.so`, `libfa_clang.so`, `libfa_v3.so`, `libfa_v4.so`) built cleanly with `-Wall -Wextra -Werror` and passed `tests/check_prologue.sh`. `tests/build/surface_phase` passed (`surface_phase: OK`) under `libfa_test.so` (`FA_SYM=1` & `0`), `libfa_ubsan.so`, and `libfa_clang.so`.
- **Stage A (`1×1000`, `FA_ALL_OPT=1 FA_RELAXED=1 FA_STATS=2`, Intel `20261229T095526Z-108571fee65a`, AMD `20261229T100349Z-420c5e07b66e`):**
  - `sphase:on=1(reason=0,v=1,bid=1,err=0)`; 100.0% `ElectricEnergySource` (`2,629,000` elec, `0` void, `0` other).
  - `AC_P1` share: `clux` `76.9%` Intel / `76.5%` AMD; `8M-prom` `76.3%` Intel / `75.8%` AMD; `abucnasty` `41.0%` Intel; `8M-ammo` `68.0%` Intel.
  - Bit-identical `Intel == AMD` 4/4 on `m1_split`: `clux=550106895`, `abucnasty=874102477`, `8M-ammo=139757524`, `8M-prom=3571982342`.
- **Stage B1 Determinism Gate (`1×1000`, `FA_ALL_OPT=1 FA_RELAXED=1 FA_STATS=2`, Intel `20261229T102357Z-c70adb6ec368`, AMD `20261229T103146Z-8735c56b503b`):**
  - 16/16 Intel (`ac_t1`, `ac_t2`, `ac_t4`, `ac_t8`) and 8/8 AMD (`ac_t1`, `ac_t4`) — **24/24 bit-identical** to Stage A `m1_split` reference checksums.
- **Stage B2 Live Benchmarks (`2×1500`, `FA_ALL_OPT=1 FA_RELAXED=1 FA_STATS=0`, Intel `20261229T103725Z-ecf0d6f83dd6`, AMD `20261229T105423Z-c8abbd2479da`):**
  - **Determinism:** **64/64 complete**, `rep 1 == rep 2`, `ac_t1 == ac_t2 == ac_t4`, **`Intel == AMD` 4/4**.

| Server | Save | `base` UPS | `ac_t1` | `ac_t2` | `ac_t4` |
|---|---|---:|---:|---:|---:|
| Intel | `clux-5M-prom-106` | 105.29 | 104.37 (`-0.88%`) | 103.94 (`-1.28%`) | 102.23 (`-2.91%`) |
| Intel | `dmb_abucnasty` | 168.20 | 167.70 (`-0.30%`) | 165.89 (`-1.38%`) | 162.86 (`-3.17%`) |
| Intel | `mrx8024-8M-ammo` | 214.89 | 214.50 (`-0.18%`) | 211.04 (`-1.79%`) | 205.81 (`-4.23%`) |
| Intel | `mrx8024-8M-prom` | 70.21 | 69.80 (`-0.58%`) | 70.31 (`+0.15%`) | 69.75 (`-0.66%`) |
| **Intel** | **Geomean** | — | **`-0.49%`** | **`-1.08%`** | **`-2.75%`** |
| AMD | `clux-5M-prom-106` | 67.30 | 66.93 (`-0.56%`) | 67.41 (`+0.16%`) | 66.95 (`-0.53%`) |
| AMD | `dmb_abucnasty` | 113.13 | 111.33 (`-1.59%`) | 108.65 (`-3.96%`) | 108.37 (`-4.21%`) |
| AMD | `mrx8024-8M-ammo` | 142.31 | 141.32 (`-0.69%`) | 139.65 (`-1.87%`) | 139.05 (`-2.29%`) |
| AMD | `mrx8024-8M-prom` | 45.12 | 45.18 (`+0.14%`) | 45.35 (`+0.53%`) | 45.45 (`+0.74%`) |
| **AMD** | **Geomean** | — | **`-0.68%`** | **`-1.30%`** | **`-1.59%`** |

- **Verdict: DETERMINISM PROVEN / KEEP OPT-IN (disabled by default).** Cross-host and thread-count (`1/2/4/8`) determinism is 100% verified, establishing the scheduler foundation. Parallelizing `AsteroidCollector` Phase 1 alone only yields `+0.15%` to `+0.74%` on space-heavy saves (`8M-prom`, `clux`) while regressing on low-platform saves (`abucnasty`, `8M-ammo`).

---

## Exp 38 — `FA_RADAR_QUEUE=0/1/2`: Radar Sector Priority Queues (Shadow & Live Verification)

Benchmarked the opt-in radar sector priority queue (`src/fa_radar_queue.c`, commits `15838cb`–`5cd1fe8`) on top of `FA_ALL_OPT=1` (which enables `FA_RADAR_SCAN=4`) across all 4 saves on both Intel and AMD in parallel (`--server intel --server amd`).

- **Stage A — Diagnostics & Shadow Verification (`1×1000`, `FA_ALL_OPT=1 FA_STATS=2`, `20261229T122002Z-8f2e8b3e0bf3`, 24/24 complete, exit 0):**
  - `on=1 disabled=0 evict=0 holes=0 mism=0 unexpected=0 busy=0 reject=0` on all 4 saves and both CPUs (identical counters on Intel and AMD).
  - Checksums: **24/24 bit-identical** (`rq0 == rq1_live == rq2_shadow`, `Intel == AMD`).
  - Preliminary deltas (`FA_STATS=2`): Intel `rq1_live` **`+0.59%`** (`rq2_shadow` `-0.98%`); AMD `rq1_live` **`+0.05%`** (`rq2_shadow` `-1.20%`).

| Save | `gen` | `builds` | `hits` | `checks` (`mode=2`) | `refresh` | `parked` / `restored` |
|---|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 75 | 30 | 2 | 32 | 3 | 1 / 0 |
| `dmb_abucnasty` | 66 | 77 | 3 | 80 | 5 | 3 / 0 |
| `mrx8024-8M-ammo` | 63 | 67 | 67,933 (99.90%) | 68,000 | 692,330 | 356,056 / 354,937 |
| `mrx8024-8M-prom` | 90 | 60 | 61,940 (99.90%) | 62,000 | 594,817 | 346,216 / 343,836 |

- **Stage B — Performance & Determinism (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261229T122834Z-d34f3d93bdde`, 48/48 complete, exit 0; AMD minor swap `pswpin=177, pswpout=0`):**
  - **Determinism (`details.json`):** **48/48 bit-identical (100% vanilla-deterministic, `rq0 == rq1 == rq2`, `Intel == AMD`):** `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196`.

| Server | Save | `rq0` UPS | `rq1` live (UPS / Δ%) | `rq2` shadow (UPS / Δ%) | `rq0` / `rq1` / `rq2` reps |
|---|---|---:|---:|---:|---|
| Intel | `clux-5M-prom-106` | 100.15 | 100.13 (`-0.01%`) | 100.07 (`-0.08%`) | `[100.07, 100.22]` / `[100.12, 100.15]` / `[100.06, 100.07]` |
| Intel | `dmb_abucnasty` | 145.93 | 145.80 (`-0.08%`) | 145.75 (`-0.12%`) | `[145.84, 146.02]` / `[145.55, 146.05]` / `[145.76, 145.74]` |
| Intel | `mrx8024-8M-ammo` | 184.05 | 186.84 (**`+1.52%`**) | 179.13 (`-2.67%`) | `[184.03, 184.06]` / `[187.00, 186.68]` / `[178.91, 179.35]` |
| Intel | `mrx8024-8M-prom` | 66.10 | 66.50 (**`+0.60%`**) | 65.47 (`-0.96%`) | `[66.13, 66.07]` / `[66.49, 66.50]` / `[65.41, 65.53]` |
| **Intel** | **Geomean** | — | **`+0.50%`** | **`-0.96%`** | |
| AMD | `clux-5M-prom-106` | 64.71 | 64.87 (`+0.24%`) | 64.82 (`+0.16%`) | `[64.88, 64.55]` / `[64.84, 64.90]` / `[64.77, 64.87]` |
| AMD | `dmb_abucnasty` | 98.09 | 98.90 (`+0.83%`) | 98.23 (`+0.14%`) | `[98.14, 98.03]` / `[98.59, 99.21]` / `[98.45, 98.00]` |
| AMD | `mrx8024-8M-ammo` | 124.00 | 123.97 (`-0.02%`) | 118.45 (`-4.48%`) | `[124.14, 123.86]` / `[124.11, 123.83]` / `[118.53, 118.36]` |
| AMD | `mrx8024-8M-prom` | 43.17 | 43.02 (`-0.34%`) | 42.76 (`-0.96%`) | `[43.01, 43.33]` / `[43.04, 43.01]` / `[42.88, 42.64]` |
| **AMD** | **Geomean** | — | **`+0.18%`** | **`-1.30%`** | |

- **Verdict: CORRECT & VANILLA-DETERMINISTIC (keep opt-in).** Zero mismatches/unexpected events across **130,112 shadow checks** (Stage A) and 100% vanilla-exact checksums across all 72 runs (Stage A + B). Clean, repeatable Intel win on radar-heavy saves (`+1.52%` on `8M-ammo`, `+0.60%` on `8M-prom`, geomean `+0.50%`), while flat on AMD (`-0.02%` / `-0.34%`). `clux` and `abucnasty` have minimal radar activity in this window (`32` / `80` lookups), so the AMD `+0.83%` on `abucnasty` is likely noise/scheduling variance.

---

## Exp 39 — `FA_AC_BLEND=0/1/2/3`: Asteroid Collector Arm Blend Row Limit

Benchmarked the opt-in `AsteroidCollectorArm::setAsteroidChunkTarget` scratch-row limit (`src/fa_ac_blend.c`, commit `dbbe18b`) on top of `FA_ALL_OPT=1` across all 4 saves on both Intel and AMD in parallel (`--server intel --server amd`).

- **Shadow Verification & Diagnostics (`1×1000`, `FA_ALL_OPT=1 FA_AC_BLEND=3 FA_STATS=2`, `20261229T163144Z-001e4231b5b7`, 8/8 complete, exit 0; AMD minor swap `pswpin=14, pswpout=39`):**
  - `on=1 fallback=0 mism=0` on all 4 saves and both CPUs (**145,147 checks per host**, 290,294 total; identical counters on Intel and AMD).
  - Checksums: **8/8 bit-identical** (`Intel == AMD`): `clux=3977785850`, `abucnasty=1434922569`, `8M-ammo=946855692`, `8M-prom=2076321789`.
  - Baseline UPS (`FA_STATS=2`): Intel `clux=99.40`, `abucnasty=144.28`, `8M-ammo=181.91`, `8M-prom=65.50`; AMD `clux=64.60`, `abucnasty=97.19`, `8M-ammo=120.50`, `8M-prom=43.00`.

| Save | `calls` / `checks` | `zero` | `trimmed` (`partial`) | `saved` / `rows` | `skipped` / `terms` | `fallback` / `mism` |
|---|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 56,679 | 4,347 (7.7%) | 56,630 (99.91%) (52,283) | 1,642,928 / 3,144,849 (52.2%) | 109,152,364 / 167,411,598 (65.2%) | 0 / 0 |
| `dmb_abucnasty` | 580 | 285 (49.1%) | 580 (100.00%) (295) | 20,377 / 29,964 (68.0%) | 1,211,009 / 1,559,259 (77.7%) | 0 / 0 |
| `mrx8024-8M-ammo` | 696 | 332 (47.7%) | 695 (99.86%) (363) | 24,295 / 35,650 (68.1%) | 1,439,628 / 1,841,132 (78.2%) | 0 / 0 |
| `mrx8024-8M-prom` | 87,192 | 13,451 (15.4%) | 87,118 (99.92%) (73,667) | 2,180,320 / 4,434,576 (49.2%) | 141,654,403 / 226,364,475 (62.6%) | 0 / 0 |

- **Performance & Determinism (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261229T163525Z-ce38390b454a`, 64/64 complete, exit 0; AMD swap activity `pswpin=3156, pswpout=0`):**
  - **Determinism (`details.json`):** **64/64 bit-identical (100% vanilla-deterministic, `acb0 == acb1 == acb2 == acb3`, `Intel == AMD`):** `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196` (matches Exp 38 vanilla checksums).

| Server | Save | `acb0` UPS | `acb1` zero (UPS / Δ%) | `acb2` partial (UPS / Δ%) | `acb3` shadow (UPS / Δ%) | `acb0` / `acb1` / `acb2` / `acb3` reps |
|---|---|---:|---:|---:|---:|---|
| Intel | `clux-5M-prom-106` | 100.10 | 100.19 (`+0.09%`) | 100.83 (**`+0.73%`**) | 100.05 (`-0.05%`) | `[100.05, 100.15]` / `[100.12, 100.25]` / `[100.80, 100.85]` / `[100.09, 100.01]` |
| Intel | `dmb_abucnasty` | 145.82 | 146.00 (`+0.12%`) | 145.80 (`-0.01%`) | 145.83 (`+0.01%`) | `[145.72, 145.92]` / `[146.03, 145.98]` / `[145.97, 145.64]` / `[145.78, 145.89]` |
| Intel | `mrx8024-8M-ammo` | 183.81 | 183.84 (`+0.02%`) | 183.94 (`+0.07%`) | 183.68 (`-0.07%`) | `[183.94, 183.67]` / `[183.77, 183.91]` / `[183.94, 183.95]` / `[183.76, 183.59]` |
| Intel | `mrx8024-8M-prom` | 66.09 | 66.05 (`-0.05%`) | 66.47 (**`+0.58%`**) | 66.08 (`-0.00%`) | `[66.09, 66.08]` / `[66.05, 66.05]` / `[66.48, 66.46]` / `[66.12, 66.05]` |
| **Intel** | **Geomean** | — | **`+0.04%`** | **`+0.34%`** | **`-0.03%`** | |
| AMD | `clux-5M-prom-106` | 64.85 | 64.83 (`-0.02%`) | 65.28 (**`+0.68%`**) | 64.81 (`-0.06%`) | `[64.87, 64.82]` / `[64.94, 64.73]` / `[65.29, 65.28]` / `[64.78, 64.83]` |
| AMD | `dmb_abucnasty` | 98.46 | 97.89 (`-0.58%`) | 98.70 (`+0.25%`) | 98.26 (`-0.20%`) | `[98.30, 98.62]` / `[97.95, 97.83]` / `[97.89, 99.52]` / `[98.49, 98.03]` |
| AMD | `mrx8024-8M-ammo` | 123.57 | 122.38 (`-0.96%`) | 120.50 (`-2.48%`) | 124.70 (`+0.92%`) | `[123.68, 123.46]` / `[121.83, 122.94]` / `[123.60, 117.40]` / `[124.10, 125.31]` |
| AMD | `mrx8024-8M-prom` | 43.08 | 43.34 (`+0.60%`) | 43.30 (**`+0.51%`**) | 43.17 (`+0.21%`) | `[43.10, 43.06]` / `[43.35, 43.32]` / `[43.30, 43.30]` / `[43.28, 43.06]` |
| **AMD** | **Geomean** | — | **`-0.24%`** | **`-0.27%`** | **`+0.22%`** | |

- **Verdict: CORRECT, VANILLA-DETERMINISTIC & CLEAR WIN FOR `FA_AC_BLEND=2` ON SPACE-HEAVY SAVES (keep opt-in).** Zero fallbacks and zero mismatches across **290,294 total shadow checks** and 100% vanilla-exact checksums across all 72 runs (8 stats + 64 perf). Because `84.5%–92.2%` of calls on collector-heavy saves are partial extensions, mode `1` (zero extension only) is largely flat, while mode `2` skips `62.6%–65.2%` of weighted angle terms and delivers tight, repeatable gains on both CPUs: **`+0.73%` Intel / `+0.68%` AMD** on `clux-5M-prom-106`, **`+0.58%` Intel / `+0.51%` AMD** on `mrx8024-8M-prom`, and Intel geomean **`+0.34%`**. `dmb_abucnasty` and `mrx8024-8M-ammo` have minimal collector activity (`580` / `696` calls); AMD's `8M-ammo` `acb2` average (`-2.48%`) was skewed by a single outlier rep (`117.40` vs `123.60`) during system-wide swap activity (`pswpin=3156`). Shadow mode `3` adds virtually no overhead (`-0.03%` Intel geomean).

---

## Exp 40 — `FA_TL_SEEK=0/1/2`: Direct Inserter Belt Lookups

Benchmarked the opt-in `Inserter::update` direct belt-item seek (`src/fa_tl_seek.c`, commits `9cc9a10` / `f6a38f2` / `4ff8598`) on top of `FA_ALL_OPT=1` across all 4 saves on both Intel and AMD in parallel (`--server intel --server amd`).

- **Shadow Verification & Diagnostics (`1×1000`, `FA_ALL_OPT=1 FA_TL_SEEK=2 FA_STATS=2`, `20261229T215049Z-bb30f831ba69`, 8/8 complete, exit 0; AMD minor swap `pswpin=6, pswpout=0`):**
  - `on=1 fallback=0 mism=0` on all 4 saves and both CPUs (**4,273,401 checks per host**, 8,546,802 total; identical counters on Intel and AMD).
  - Checksums: **8/8 bit-identical** (`Intel == AMD`): `clux=3977785850`, `abucnasty=1434922569`, `8M-ammo=946855692`, `8M-prom=2076321789` (matches Exp 39 1000-tick vanilla checksums).
  - Baseline UPS (`FA_STATS=2`): Intel `clux=98.81`, `abucnasty=143.81`, `8M-ammo=181.10`, `8M-prom=65.33`; AMD `clux=64.31`, `abucnasty=97.90`, `8M-ammo=119.48`, `8M-prom=42.58`.

| Save | `pickup` (A/B) | `burner` | `position` | `packed` / `past` / `fwd` / `rev` | `reads` / `native_reads` (reduction) | `checks` | `fallback` / `mism` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 1,036,331 / 919,011 | 0 / 0 | 89,718 | 1,854,439 / 12 / 190,211 / 398 | 307,451 / 9,706,146 (`-96.8%`) | 2,045,060 | 0 / 0 |
| `dmb_abucnasty` | 233,428 / 198,470 | 0 / 0 | 72,860 | 354,450 / 704 / 147,286 / 2,318 | 270,156 / 2,700,485 (`-90.0%`) | 504,758 | 0 / 0 |
| `mrx8024-8M-ammo` | 356,772 / 277,018 | 0 / 0 | 37,082 | 519,067 / 1,562 / 142,878 / 7,365 | 451,992 / 3,602,751 (`-87.5%`) | 670,872 | 0 / 0 |
| `mrx8024-8M-prom` | 555,021 / 365,171 | 0 / 0 | 132,519 | 832,632 / 366 / 213,928 / 5,785 | 588,932 / 5,433,369 (`-89.2%`) | 1,052,711 | 0 / 0 |

- **Performance & Determinism (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261229T215433Z-ed3c9894a43f`, 32/32 complete, exit 0; AMD minor swap `pswpin=25, pswpout=0`):**
  - **Determinism (`details.json`):** **32/32 bit-identical (100% vanilla-deterministic, `tl_seek0 == tl_seek1`, `Intel == AMD`):** `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196` (matches Exp 38 / Exp 39 vanilla checksums).

| Server | Save | `tl_seek0` UPS | `tl_seek1` live (UPS / Δ%) | `tl_seek0` / `tl_seek1` reps |
|---|---|---:|---:|---|
| Intel | `clux-5M-prom-106` | 99.94 | 100.02 (`+0.08%`) | `[99.95, 99.93]` / `[99.99, 100.05]` |
| Intel | `dmb_abucnasty` | 145.88 | 145.78 (`-0.07%`) | `[145.86, 145.90]` / `[145.70, 145.86]` |
| Intel | `mrx8024-8M-ammo` | 183.79 | 183.70 (`-0.05%`) | `[183.95, 183.63]` / `[183.81, 183.59]` |
| Intel | `mrx8024-8M-prom` | 66.00 | 66.01 (`+0.03%`) | `[65.98, 66.02]` / `[65.96, 66.07]` |
| **Intel** | **Geomean** | — | **`-0.00%`** | |
| AMD | `clux-5M-prom-106` | 64.75 | 64.46 (`-0.45%`) | `[64.73, 64.77]` / `[64.46, 64.45]` |
| AMD | `dmb_abucnasty` | 99.14 | 98.35 (`-0.80%`) | `[98.97, 99.31]` / `[98.76, 97.94]` |
| AMD | `mrx8024-8M-ammo` | 123.98 | 123.20 (`-0.63%`) | `[123.76, 124.21]` / `[123.64, 122.75]` |
| AMD | `mrx8024-8M-prom` | 42.98 | 42.94 (`-0.08%`) | `[43.03, 42.92]` / `[42.88, 43.00]` |
| **AMD** | **Geomean** | — | **`-0.49%`** | |

- **Verdict: CORRECT & VANILLA-DETERMINISTIC, BUT NO NET UPS GAIN (keep opt-in / off by default).** Zero fallbacks and zero mismatches across **8,546,802 total shadow checks** and 100% vanilla-exact checksums across all 40 runs (8 stats + 32 perf). Although `FA_TL_SEEK` eliminates **87.5%–96.8%** of item-distance reads (with `70.2%–90.7%` of eligible queries hitting the direct `packed` path), end-to-end UPS is **flat on Intel (`-0.00%` geomean)** and **slightly negative on AMD (`-0.49%` geomean, `-0.08%` to `-0.80%` across saves)**. The likely reason is that the native linear walk over contiguous 32-byte deque slots fits in a couple of cache lines already prefetched by `FA_EOL_WIN=4`, so the trampoline/call/branch overhead offsets the saved arithmetic/loads on Intel and slightly regresses on AMD.

---

## Exp 41 — `FA_CHART_BATCH=1/2`: Batched Force Chart Refresh & Queue Draining

Benchmarked the opt-in `Map::runUpdateTick` chart batching hook (`src/fa_chart_batch.c`, commit `3c31056`) on top of `FA_ALL_OPT=1` across all 4 saves on both Intel and AMD in parallel (`--server intel --server amd`), alongside Exp 42 in the same Stage A/B sessions.

- **Shadow Verification (`1×1000`, `FA_ALL_OPT=1 FA_CHART_BATCH=2 FA_STATS=2`, `20261230T073558Z-bd31e73c78f5`, 8/8 runs for this mode, exit 0; AMD minor swap `pswpin=9, pswpout=158`):**
  - `on=1 mism=0 pending=0` on all 4 saves and both CPUs (**4,889,077 checks per host**, 9,778,154 total; identical counters on Intel and AMD).
  - Checksums: **8/8 bit-identical** (`Intel == AMD`): `clux=3977785850`, `abucnasty=1434922569`, `8M-ammo=946855692`, `8M-prom=2076321789` (matches Exp 39 / Exp 40 1000-tick vanilla checksums).
  - Baseline UPS (`FA_STATS=2`): Intel `clux=99.37`, `abucnasty=144.20`, `8M-ammo=180.36`, `8M-prom=65.48`; AMD `clux=64.52`, `abucnasty=96.70`, `8M-ammo=121.98`, `8M-prom=42.86`.

| Save | `requests` | `appended` | `dup` | `native` | `drained` (`batches`) | `submit_checks` | `drain_checks` | `mism` / `pending` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 89,880 | 74,464 | 19 | 15,397 | 81,093 | 74,483 | 81,093 | 0 / 0 |
| `dmb_abucnasty` | 210,240 | 185,023 | 3,732 | 21,485 | 350,187 | 188,755 | 350,187 | 0 / 0 |
| `mrx8024-8M-ammo` | 1,467,920 | 1,433,811 | 14,678 | 19,431 | 1,501,233 | 1,448,489 | 1,501,233 | 0 / 0 |
| `mrx8024-8M-prom` | 626,600 | 600,842 | 7,602 | 18,156 | 636,393 | 608,444 | 636,393 | 0 / 0 |

- **Performance & Determinism (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261230T074203Z-432b34cadffa`, 48/48 session complete, exit 0; AMD minor swap `pswpin=32, pswpout=0`):**
  - **Determinism (`details.json`):** **48/48 bit-identical (100% vanilla-deterministic, `base == chart_batch1 == poll_pf1`, `Intel == AMD`):** `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196` (matches Exp 38–40 vanilla checksums).

| Server | Save | `base` UPS | `chart_batch1` (UPS / Δ%) | `base` / `chart_batch1` reps |
|---|---|---:|---:|---|
| Intel | `clux-5M-prom-106` | 100.02 | 100.16 (`+0.14%`) | `[100.01, 100.03]` / `[100.17, 100.14]` |
| Intel | `dmb_abucnasty` | 145.91 | 146.47 (`+0.38%`) | `[145.87, 145.95]` / `[146.41, 146.52]` |
| Intel | `mrx8024-8M-ammo` | 184.04 | 188.35 (**`+2.35%`**) | `[184.17, 183.90]` / `[188.20, 188.51]` |
| Intel | `mrx8024-8M-prom` | 66.10 | 66.35 (`+0.39%`) | `[66.12, 66.08]` / `[66.34, 66.37]` |
| **Intel** | **Geomean** | — | **`+0.81%`** | |
| AMD | `clux-5M-prom-106` | 64.73 | 64.79 (`+0.09%`) | `[64.78, 64.69]` / `[64.82, 64.77]` |
| AMD | `dmb_abucnasty` | 98.20 | 99.04 (`+0.86%`) | `[97.18, 99.21]` / `[99.81, 98.27]` |
| AMD | `mrx8024-8M-ammo` | 122.53 | 127.18 (**`+3.80%`**) | `[122.88, 122.17]` / `[126.80, 127.57]` |
| AMD | `mrx8024-8M-prom` | 43.14 | 43.38 (`+0.55%`) | `[43.24, 43.05]` / `[43.52, 43.24]` |
| **AMD** | **Geomean** | — | **`+1.31%`** | |

- **Verdict: CORRECT, VANILLA-DETERMINISTIC & CLEAR WIN ON BOTH CPUs (strong candidate for `FA_ALL_OPT`).** Zero mismatches and zero pending leftovers across **9,778,154 total shadow checks** and 100% vanilla-exact checksums across all runs. Delivers repeatable gains on all 4 saves scaling directly with chart volume: **`+0.81%` Intel / `+1.31%` AMD geomean**, peaking at **`+2.35%` Intel / `+3.80%` AMD** on chart-heavy `mrx8024-8M-ammo` (`1.47M` requests in 1000 ticks).

---

## Exp 42 — `FA_POLLUTION_PREFETCH=1`: Pollution Diffusion Neighbor Prefetch

Benchmarked the opt-in `Surface::update` pollution diffusion lookahead prefetch (`src/fa_pollution_prefetch.c`, commit `535be66`) on top of `FA_ALL_OPT=1` across all 4 saves on both Intel and AMD in parallel (`--server intel --server amd`), sharing the Stage A (`20261230T073558Z-bd31e73c78f5`) and Stage B (`20261230T074203Z-432b34cadffa`) sessions with Exp 41.

- **Diagnostics (`1×1000`, `FA_ALL_OPT=1 FA_POLLUTION_PREFETCH=1 FA_STATS=2`, 8/8 runs for this mode):**
  - `on=1 capped=0 evictions=0` on all 4 saves and both CPUs (identical counters on Intel and AMD).
  - Checksums: **8/8 bit-identical** (`Intel == AMD`): `clux=3977785850`, `abucnasty=1434922569`, `8M-ammo=946855692`, `8M-prom=2076321789`.
  - Baseline UPS (`FA_STATS=2`): Intel `clux=99.22`, `abucnasty=144.03`, `8M-ammo=180.95`, `8M-prom=65.43`; AMD `clux=64.06`, `abucnasty=98.02`, `8M-ammo=124.49`, `8M-prom=43.03`.

| Save | `visits` | `matched` (`%`) | `issued` | `capped` / `evictions` |
|---|---:|---:|---:|---:|
| `clux-5M-prom-106` | 533,895 | 172,515 (`32.3%`) | 477,244 | 0 / 0 |
| `dmb_abucnasty` | 254,374 | 174,392 (`68.6%`) | 215,611 | 0 / 0 |
| `mrx8024-8M-ammo` | 1,240,766 | 608,514 (`49.0%`) | 1,138,852 | 0 / 0 |
| `mrx8024-8M-prom` | 884,046 | 503,569 (`57.0%`) | 804,970 | 0 / 0 |

- **Performance & Determinism (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261230T074203Z-432b34cadffa`):**
  - **Determinism:** 100% vanilla-exact checksums (same 48/48 session pool as Exp 41).

| Server | Save | `base` UPS | `poll_pf1` (UPS / Δ%) | `base` / `poll_pf1` reps |
|---|---|---:|---:|---|
| Intel | `clux-5M-prom-106` | 100.02 | 99.95 (`-0.07%`) | `[100.01, 100.03]` / `[99.98, 99.93]` |
| Intel | `dmb_abucnasty` | 145.91 | 145.86 (`-0.03%`) | `[145.87, 145.95]` / `[145.81, 145.90]` |
| Intel | `mrx8024-8M-ammo` | 184.04 | 183.18 (`-0.46%`) | `[184.17, 183.90]` / `[183.11, 183.26]` |
| Intel | `mrx8024-8M-prom` | 66.10 | 66.00 (`-0.15%`) | `[66.12, 66.08]` / `[66.06, 65.94]` |
| **Intel** | **Geomean** | — | **`-0.18%`** | |
| AMD | `clux-5M-prom-106` | 64.73 | 64.91 (`+0.27%`) | `[64.78, 64.69]` / `[64.90, 64.92]` |
| AMD | `dmb_abucnasty` | 98.20 | 98.62 (`+0.43%`) | `[97.18, 99.21]` / `[98.05, 99.19]` |
| AMD | `mrx8024-8M-ammo` | 122.53 | 124.01 (`+1.21%`) | `[122.88, 122.17]` / `[124.43, 123.59]` |
| AMD | `mrx8024-8M-prom` | 43.14 | 43.11 (`-0.08%`) | `[43.24, 43.05]` / `[43.07, 43.15]` |
| **AMD** | **Geomean** | — | **`+0.46%`** | |

- **Verdict: CORRECT & VANILLA-DETERMINISTIC, MIXED UPS EFFECT (keep opt-in).** Slightly regresses all 4 saves on Intel (**`-0.18%` geomean**, `-0.46%` on `8M-ammo`), while modestly positive on AMD (**`+0.46%` geomean**). Note that AMD's `8M-ammo` `base` in this session (`122.53`) was lower than Exp 40 (`123.98`), so the reported `+1.21%` likely overstates the true AMD effect (`124.01` is effectively flat vs `123.98`).

---

## Exp 43 — `FA_AC_NURBS=1/2` + `FA_AC_BLEND=2`: Fused Quadratic Arm Spline Evaluation

Benchmarked the opt-in `AngularUniformSegmentedLine::fromNURBS` single-pass evaluator (`src/fa_ac_nurbs.c`, commit `c34edc6`) standalone and stacked with `FA_AC_BLEND=2` on top of the updated `FA_ALL_OPT=1` preset (commit `8f36d3c`, which now enables `FA_CB_SKIP=3` and `FA_CHART_BATCH=1`) across all 4 saves on both Intel and AMD in parallel (`--server intel --server amd`).

- **Shadow Verification (`1×1000`, `FA_ALL_OPT=1 FA_AC_NURBS=2 FA_AC_BLEND=2 FA_STATS=2`, `20261230T084319Z-181e3e4cd077`, 8/8 complete, exit 0; AMD minor swap `pswpin=956, pswpout=0`):**
  - `FA_AC_NURBS`: `on=1 rejected=0 fallback=0 mism=0` on all 4 saves and both CPUs (**11,425,182 bit-exact checks per host**, 22,850,364 total; identical counters on Intel and AMD).
  - `FA_AC_BLEND`: `on=1 fallback=0` with counters matching Exp 39 identically on both CPUs.
  - Checksums: **8/8 bit-identical** (`Intel == AMD`): `clux=3977785850`, `abucnasty=1434922569`, `8M-ammo=946855692`, `8M-prom=2076321789` (matches Exp 39–42 1000-tick vanilla checksums).
  - Baseline UPS (`FA_STATS=2`): Intel `clux=102.71`, `abucnasty=159.33`, `8M-ammo=212.36`, `8M-prom=68.44`; AMD `clux=66.50`, `abucnasty=108.10`, `8M-ammo=141.65`, `8M-prom=44.74`.

| Save | `curves` | `rejected` | `fallback` | `checks` | `mism` |
|---|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 112,399 | 0 | 0 | 4,342,128 | 0 |
| `dmb_abucnasty` | 1,093 | 0 | 0 | 51,875 | 0 |
| `mrx8024-8M-ammo` | 1,382 | 0 | 0 | 67,904 | 0 |
| `mrx8024-8M-prom` | 172,697 | 0 | 0 | 6,963,275 | 0 |

- **Performance & Determinism (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261230T084655Z-2172469d4455`, 64/64 complete, exit 0; AMD minor swap `pswpin=264, pswpout=0`):**
  - **Determinism (`details.json`):** **64/64 bit-identical (100% vanilla-deterministic, `base == acb2 == acn1 == acn1_acb2`, `Intel == AMD`):** `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196` (matches Exp 38–42 vanilla checksums).

| Server | Save | `base` UPS | `acb2` (UPS / Δ%) | `acn1` (UPS / Δ%) | `acn1_acb2` (UPS / Δ%) | `base` / `acb2` / `acn1` / `acn1_acb2` reps |
|---|---|---:|---:|---:|---:|---|
| Intel | `clux-5M-prom-106` | 103.31 | 104.06 (`+0.72%`) | 105.37 (**`+1.99%`**) | 106.12 (**`+2.72%`**) | `[103.27, 103.36]` / `[104.15, 103.97]` / `[105.42, 105.32]` / `[106.16, 106.08]` |
| Intel | `dmb_abucnasty` | 161.83 | 161.42 (`-0.25%`) | 161.80 (`-0.01%`) | 161.78 (`-0.03%`) | `[161.72, 161.93]` / `[161.10, 161.74]` / `[161.92, 161.68]` / `[161.83, 161.73]` |
| Intel | `mrx8024-8M-ammo` | 215.50 | 216.08 (`+0.27%`) | 215.79 (`+0.14%`) | 216.29 (`+0.37%`) | `[215.81, 215.18]` / `[216.00, 216.16]` / `[215.61, 215.97]` / `[216.35, 216.24]` |
| Intel | `mrx8024-8M-prom` | 69.06 | 69.49 (`+0.62%`) | 70.47 (**`+2.04%`**) | 70.99 (**`+2.80%`**) | `[69.05, 69.07]` / `[69.49, 69.49]` / `[70.54, 70.40]` / `[71.01, 70.97]` |
| **Intel** | **Geomean** | — | **`+0.34%`** | **`+1.03%`** | **`+1.46%`** | |
| AMD | `clux-5M-prom-106` | 66.56 | 66.94 (`+0.58%`) | 67.83 (**`+1.90%`**) | 68.08 (**`+2.28%`**) | `[66.54, 66.58]` / `[66.81, 67.08]` / `[67.73, 67.92]` / `[68.31, 67.85]` |
| AMD | `dmb_abucnasty` | 109.18 | 108.76 (`-0.39%`) | 109.12 (`-0.05%`) | 109.60 (`+0.38%`) | `[110.30, 108.06]` / `[108.91, 108.61]` / `[108.01, 110.24]` / `[109.60, 109.61]` |
| AMD | `mrx8024-8M-ammo` | 144.65 | 145.16 (`+0.35%`) | 144.19 (`-0.32%`) | 144.37 (`-0.19%`) | `[145.50, 143.81]` / `[145.23, 145.08]` / `[143.00, 145.39]` / `[143.84, 144.91]` |
| AMD | `mrx8024-8M-prom` | 44.89 | 45.24 (`+0.78%`) | 45.83 (**`+2.11%`**) | 46.22 (**`+2.98%`**) | `[44.73, 45.04]` / `[45.22, 45.25]` / `[46.09, 45.57]` / `[46.28, 46.17]` |
| **AMD** | **Geomean** | — | **`+0.33%`** | **`+0.91%`** | **`+1.36%`** | |

- **Verdict: CORRECT, VANILLA-DETERMINISTIC & STRONG ADDITIVE WIN ON BOTH CPUs (strong candidates for `FA_ALL_OPT`).** Zero rejections, zero fallbacks, and zero mismatches across **22,850,364 bit-exact shadow checks**, with 100% vanilla-exact checksums across all 72 runs (8 stats + 64 perf). Because `FA_AC_NURBS=1` and `FA_AC_BLEND=2` target distinct stages of collector retargeting, their gains stack cleanly on space-heavy saves: **`+2.72%` Intel / `+2.28%` AMD** on `clux-5M-prom-106`, **`+2.80%` Intel / `+2.98%` AMD** on `mrx8024-8M-prom`, and **`+1.46%` Intel / `+1.36%` AMD geomean**. Note also the updated `FA_ALL_OPT=1` baseline from commit `8f36d3c` (`FA_CB_SKIP=3` + `FA_CHART_BATCH=1`): e.g. `8M-ammo` rose from `184.04 → 215.50` UPS (`+17.1%`) on Intel and `122.53 → 144.65` UPS (`+18.1%`) on AMD vs Exp 41.

---

## Exp 44 — Preset Sweep (`2×1500`): `glibc` vs `falloc` vs `FA_ALL_OPT=1` vs `FA_ALL_OPT=1 + FA_RELAXED=1` (5 Saves)

Benchmarked `2ad95cc` plus the `src/fa_en.c` `fp-contract=off` fix across 5 saves on both Intel and AMD in parallel (`--server intel --server amd`). The `glibc` and `falloc` baselines are reused unchanged from `2ad95cc`; `FA_ALL_OPT=1` and `FA_ALL_OPT=1 + FA_RELAXED=1` were rerun after fixing the FMA contraction bug.

- **Sessions:**
  - `glibc` / `falloc` (4 original saves): `20261230T101042Z-aeb3a2f3f8eb` (AMD swap `pswpin=4274, pswpout=27867` during glibc runs).
  - `glibc` / `falloc` (`Megabase_600_Nauvis_done.zip`): `20261230T104143Z-83db909e7747` (AMD minor swap `pswpin=122, pswpout=152`).
  - `FA_ALL_OPT=1` / `ALL_OPT + RELAXED` (all 5 saves, post-fix): `20261230T111721Z-6f8b5622f95a` (40/40 complete, exit 0; AMD minor swap `pswpin=101, pswpout=908`).
- **Checksum Verification (`details.json`, 80/80 runs):**

| Save | `glibc` | `falloc` | `FA_ALL_OPT=1` | `ALL_OPT + RELAXED` | Vanilla-exact `ALL_OPT`? |
|---|---:|---:|---:|---:|---|
| `Megabase_600_Nauvis_done` | `1148020752` | `1148020752` | `1148020752` | `2816497010` | **YES** (`Intel == AMD`) |
| `clux-5M-prom-106` | `4212373921` | `4212373921` | `4212373921` | `676772519` | **YES** (`Intel == AMD`) |
| `dmb_abucnasty` | `1560402840` | `1560402840` | `1560402840` | `737295932` | **YES** (`Intel == AMD`) |
| `mrx8024-8M-ammo` | `1524464054` | `1524464054` | `1524464054` | `3594836468` | **YES** (`Intel == AMD`) |
| `mrx8024-8M-prom` | `764029196` | `764029196` | `764029196` | `3263107642` | **YES** (`Intel == AMD`) |

- **Performance (`2×1500`, UPS & Δ% vs `glibc`):**

| Server | Save | `glibc` | `falloc` (Δ%) | `FA_ALL_OPT=1` (Δ%) | `ALL_OPT + RELAXED` (Δ% vs `glibc` / vs `ALL_OPT`) |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 121.54 | 145.88 (`+20.03%`) | 186.86 (`+53.75%`) | 191.44 (`+57.52%` / `+2.45%`) |
| Intel | `clux-5M-prom-106` | 75.13 | 94.99 (`+26.44%`) | 106.14 (`+41.29%`) | 108.17 (`+43.99%` / `+1.91%`) |
| Intel | `dmb_abucnasty` | 111.37 | 130.08 (`+16.80%`) | 161.79 (`+45.27%`) | 169.08 (`+51.81%` / `+4.50%`) |
| Intel | `mrx8024-8M-ammo` | 125.25 | 152.56 (`+21.80%`) | 216.12 (`+72.55%`) | 220.97 (`+76.42%` / `+2.25%`) |
| Intel | `mrx8024-8M-prom` | 47.44 | 60.86 (`+28.29%`) | 71.01 (`+49.70%`) | 72.28 (`+52.36%` / `+1.78%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+22.60%`** | **`+52.14%`** | **`+56.05%` (`+2.57%`)** |
| AMD | `Megabase_600_Nauvis_done` | 77.45 | 95.12 (`+22.81%`) | 120.32 (`+55.35%`) | 121.89 (`+57.37%` / `+1.30%`) |
| AMD | `clux-5M-prom-106` | 48.93 | 61.05 (`+24.77%`) | 68.50 (`+40.01%`) | 69.38 (`+41.81%` / `+1.29%`) |
| AMD | `dmb_abucnasty` | 71.24 | 86.40 (`+21.28%`) | 109.78 (`+54.10%`) | 112.18 (`+57.46%` / `+2.18%`) |
| AMD | `mrx8024-8M-ammo` | 76.59 | 98.85 (`+29.07%`) | 144.95 (`+89.25%`) | 144.46 (`+88.62%` / `-0.34%`) |
| AMD | `mrx8024-8M-prom` | 31.69 | 39.74 (`+25.37%`) | 46.16 (`+45.64%`) | 46.75 (`+47.49%` / `+1.27%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+24.63%`** | **`+56.00%`** | **`+57.77%` (`+1.14%`)** |

- **Verdict: 100% VANILLA-EXACT `FA_ALL_OPT=1` & SELF-DETERMINISTIC `FA_RELAXED=1`.** The earlier `Megabase_600_Nauvis_done.zip` divergence (`3078175541` vs vanilla `1148020752`) was caused by GCC `-O3 -march=native` contracting `mul` + `add` into FMA in `src/fa_en.c` (`fa_esg_usedemand_impl`). Adding `#pragma GCC optimize("fp-contract=off")` / `#pragma STDC FP_CONTRACT OFF` restored exact vanilla checksums across **all 5 saves and both CPUs (60/60 runs)** with zero UPS regression. `FA_ALL_OPT=1` reaches **`+52.14%` Intel / `+56.00%` AMD** vs `glibc`; adding `FA_RELAXED=1` reaches **`+56.05%` Intel / `+57.77%` AMD** (cross-CPU identical `Intel == AMD` on all 20/20 runs).

---

## Exp 45 — `FA_ORBIT_SLOTS=1/2`, `FA_AC_FANOUT=1/2`, `FA_CHART_BATCH=5` (5 Saves)

Benchmarked the three new opt-in experiments on `fc2b59d` (`a89eae3`, `f3dc42c`, `fc2b59d`) on top of `FA_ALL_OPT=1` across all 5 saves on both Intel and AMD in parallel (`--server intel --server amd`).

- **Stage A — Shadow Verification (`1×1000`, `FA_ALL_OPT=1 FA_STATS=2`, `20261231T072336Z-ac9b647fe032`, 30/30 complete, exit 0; AMD swap `pswpin=1131, pswpout=10576`):**
  - **`FA_ORBIT_SLOTS=2`:** `on=1`, `mism=0` across **3,498,412** checks/CPU (**6,996,824** total). Hit rate: `dmb_abucnasty` 99.8% (`3,078,000` hits / `6,000` misses), `Megabase_600` 98.0% (`188,541` / `3,759`), `8M-prom` 92.3% (`139,321` / `11,643`, `bypass=64,042`), `clux` 63.4% (`92,550` / `53,331`); `8M-ammo` bypassed all `708,000` calls.
  - **`FA_AC_FANOUT=2`:** `on=1`, `mism=0` across **615,572** checks/CPU (**1,231,144** total). `8M-prom`: `180,828` builds, `74,398,176` pairs, `3,856,686` offers, `bypass=1,248`; `clux`: `124,271` builds, `51,084,602` pairs, `2,645,249` offers, `bypass=1,462`.
  - **`FA_CHART_BATCH=5`:** `on=1`, `mism=0`, `pending=0`, `pipelined == requests == native` across **2,505,360** requests/CPU (**5,010,720** total).
  - **Checksums (`1000` ticks, 30/30 exact, `Intel == AMD`):** `Megabase_600=4015301344`, `clux=3977785850`, `abucnasty=1434922569`, `8M-ammo=946855692`, `8M-prom=2076321789`.

- **Stage B — Separate Performance (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261231T073341Z-98bac5be1d7e`, 80/80 complete, exit 0; AMD swap `pswpin=2, pswpout=0`):**
  - **Checksums (`1500` ticks, 80/80 vanilla-exact, `Intel == AMD`):** `Megabase_600=1148020752`, `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196`.

| Server | Save | `base` (`FA_ALL_OPT=1`) | `FA_ORBIT_SLOTS=1` (Δ%) | `FA_AC_FANOUT=1` (Δ%) | `FA_CHART_BATCH=5` (Δ%) |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 187.08 | 188.19 (`+0.59%`) | 184.45 (`-1.41%`) | 187.19 (`+0.06%`) |
| Intel | `clux-5M-prom-106` | 106.13 | 106.34 (`+0.19%`) | 104.82 (`-1.24%`) | 106.21 (`+0.07%`) |
| Intel | `dmb_abucnasty` | 161.80 | 165.29 (`+2.15%`) | 161.34 (`-0.29%`) | 161.80 (`-0.00%`) |
| Intel | `mrx8024-8M-ammo` | 216.27 | 216.24 (`-0.01%`) | 215.74 (`-0.24%`) | 212.83 (`-1.59%`) |
| Intel | `mrx8024-8M-prom` | 71.05 | 71.08 (`+0.04%`) | 70.49 (`-0.78%`) | 70.88 (`-0.23%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+0.59%`** | **`-0.79%`** | **`-0.34%`** |
| AMD | `Megabase_600_Nauvis_done` | 120.42 | 120.26 (`-0.13%`) | 119.63 (`-0.65%`) | 119.69 (`-0.60%`) |
| AMD | `clux-5M-prom-106` | 68.36 | 68.55 (`+0.27%`) | 68.54 (`+0.27%`) | 68.34 (`-0.03%`) |
| AMD | `dmb_abucnasty` | 109.97 | 109.61 (`-0.32%`) | 108.30 (`-1.52%`) | 110.04 (`+0.06%`) |
| AMD | `mrx8024-8M-ammo` | 144.98 | 145.17 (`+0.13%`) | 144.46 (`-0.36%`) | 141.48 (`-2.42%`) |
| AMD | `mrx8024-8M-prom` | 46.02 | 46.15 (`+0.28%`) | 46.38 (`+0.78%`) | 45.99 (`-0.06%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+0.04%`** | **`-0.30%`** | **`-0.61%`** |

- **Notes:** AMD rep ranges overlap for `FA_ORBIT_SLOTS=1` vs `base` on `dmb_abucnasty` (`109.46/110.48` vs `109.92/109.31`) and `Megabase_600` (`121.10/119.74` vs `120.34/120.18`).
- **Stage C:** Skipped because only `FA_ORBIT_SLOTS=1` finished positive on both CPUs.
- **Verdict: CORRECT & VANILLA-EXACT, KEEP ALL OPT-IN.** `FA_ORBIT_SLOTS=1` is the sole winner (`+0.59%` Intel / `+0.04%` AMD geomean; `+2.15%` Intel `abucnasty`), modest overall. `FA_AC_FANOUT=1` regressed overall (`-0.79%` Intel / `-0.30%` AMD) despite small AMD space-save gains (`clux +0.27%`, `8M-prom +0.78%`). `FA_CHART_BATCH=5` regressed vs `FA_ALL_OPT=1`'s `FA_CHART_BATCH=1` (`-0.34%` Intel / `-0.61%` AMD, `8M-ammo -1.59% / -2.42%`), confirming that batching/draining—not prefetching alone—drives the `FA_CHART_BATCH=1` speedup.

---

## Exp 46 — `FA_INS_LAB=1/2` (5 Saves)

Benchmarked the new opt-in inserter-to-lab rejection shortcut on `fd4a725` (`79e1925`, `a6f3cbf`, `fd4a725`) on top of `FA_ALL_OPT=1` across all 5 saves.

- **Stage A — Shadow & Counter Diagnostics (Intel, `1×500`, `FA_ALL_OPT=1 FA_STATS=2`, `20261231T193402Z-340d641d8e91`, 10/10 complete, exit 0):**
  - **`FA_INS_LAB=2` (shadow):** `valid=1 on=1`, `mism=0 bad=0x0` across **366,342** checks across all 5 saves.
  - **`FA_INS_LAB=1` (live counters):** `valid=1 on=1`, identical `visits`, `skipped == candidates`, whole-save checksums matched shadow/native on all 5 saves.

| Save | `visits` | `candidates` (%) | Shadow `checks` (`mism` / `bad`) | Live `skipped` | Live `writes` |
|---|---:|---:|---:|---:|---:|
| `clux-5M-prom-106` | 4,065,662 | 266,746 (`6.56%`) | 266,746 (`0` / `0x0`) | 266,746 | 532,797 |
| `mrx8024-8M-ammo` | 2,012,787 | 66,615 (`3.31%`) | 66,615 (`0` / `0x0`) | 66,615 | 130,720 |
| `dmb_abucnasty` | 2,637,326 | 20,752 (`0.79%`) | 20,752 (`0` / `0x0`) | 20,752 | 41,504 |
| `mrx8024-8M-prom` | 5,337,093 | 11,285 (`0.21%`) | 11,285 (`0` / `0x0`) | 11,285 | 21,431 |
| `Megabase_600_Nauvis_done` | 2,342,628 | 944 (`0.04%`) | 944 (`0` / `0x0`) | 944 | 1,888 |

- **Stage B — Live Performance (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261231T193836Z-cc199032f867`, 40/40 complete, exit 0):**
  - **Checksums (`1500` ticks, 40/40 vanilla-exact, `Intel == AMD`):** `Megabase_600=1148020752`, `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196`.

| Server | Save | `base` (`FA_ALL_OPT=1`) | `FA_INS_LAB=1` (Δ% / CV%) |
|---|---|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 188.37 | 188.61 (`+0.13%` / `0.02%`) |
| Intel | `clux-5M-prom-106` | 106.90 | 105.74 (`-1.08%` / `0.11%`) |
| Intel | `dmb_abucnasty` | 162.89 | 162.58 (`-0.19%` / `0.00%`) |
| Intel | `mrx8024-8M-ammo` | 218.16 | 217.34 (`-0.37%` / `0.04%`) |
| Intel | `mrx8024-8M-prom` | 71.41 | 71.29 (`-0.16%` / `0.10%`) |
| **Intel** | **Geomean (5 saves)** | — | **`-0.34%`** |
| AMD | `Megabase_600_Nauvis_done` | 121.87 | 121.35 (`-0.42%` / `0.01%`) |
| AMD | `clux-5M-prom-106` | 69.12 | 68.24 (`-1.27%` / `0.35%`) |
| AMD | `dmb_abucnasty` | 108.87 | 109.52 (`+0.60%` / `0.76%`) |
| AMD | `mrx8024-8M-ammo` | 147.46 | 147.10 (`-0.24%` / `0.05%`) |
| AMD | `mrx8024-8M-prom` | 46.81 | 46.54 (`-0.57%` / `0.29%`) |
| **AMD** | **Geomean (5 saves)** | — | **`-0.39%`** |

- **Verdict: CORRECT & VANILLA-EXACT, KEEP OPT-IN (OFF).** Shadow verification passed cleanly (`366,342` checks, `mism=0 bad=0x0`) and live mode matched vanilla checksums on all 40/40 runs across both CPUs. However, `FA_INS_LAB=1` regressed slightly on both CPUs (`-0.34%` Intel / `-0.39%` AMD geomean), with the largest slowdown on `clux-5M-prom-106` (`-1.08%` / `-1.27%`), the save with the highest candidate rate (`6.56%`). The per-visit guard checks and connector tick stores (~2 writes per skipped visit) cost slightly more than Factorio's native update path.

---

## Exp 47 — `FA_CRAFT_FLOW=1/2`, `FA_CRAFT_ITEMS=1/2`, `FA_CRAFT_STEP=1/2` (5 Saves)

Benchmarked the three new opt-in crafting experiments on `4436e77` (plus working-tree `citems_take`/`citems_give` live/diag split in `src/fa_craft_items.c`) on top of `FA_ALL_OPT=1` across all 5 saves.

- **Stage A — Shadow Verification (Intel, `1×500`, `FA_ALL_OPT=1 FA_CRAFT_STEP=2 FA_CRAFT_ITEMS=2 FA_CRAFT_FLOW=2 FA_STATS=2`, `20261231T201313Z-b8912d5df797`, 5/5 complete, exit 0):**
  - **`FA_CRAFT_FLOW=2`:** `on=1`, `mism=0` across **15,439,149** hits (`267,855` misses, **98.3%** hit rate).
  - **`FA_CRAFT_STEP=2`:** `on=1`, `mism=0 bad=0x0` across **9,424,464** checks (`checks == fast`).
  - **`FA_CRAFT_ITEMS=2`:** `on=1`, `mism=0` across **15,108,856** checks (`checks == take + give`).

| Save | `FLOW` hits / misses | `STEP` visits / fast (`mism`/`bad`) | `ITEMS` take / give / fallback (`mism`) |
|---|---:|---:|---:|
| `clux-5M-prom-106` | 3,191,352 / 78,097 | 2,627,309 / 1,674,678 (`0`/`0x0`) | 761,828 / 1,893,188 / 483,087 (`0`) |
| `dmb_abucnasty` | 2,317,667 / 31,002 | 3,149,574 / 1,399,703 (`0`/`0x0`) | 1,066,083 / 1,962,327 / 490,947 (`0`) |
| `mrx8024-8M-ammo` | 1,978,220 / 20,115 | 2,400,309 / 1,404,453 (`0`/`0x0`) | 914,957 / 1,397,206 / 143,777 (`0`) |
| `mrx8024-8M-prom` | 5,138,546 / 122,976 | 4,194,260 / 2,706,760 (`0`/`0x0`) | 1,610,341 / 3,297,335 / 673,315 (`0`) |
| `Megabase_600_Nauvis_done` | 2,813,364 / 15,665 | 3,009,031 / 2,238,870 (`0`/`0x0`) | 756,534 / 1,449,057 / 351,463 (`0`) |

- **Stage B — Separate Performance (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261231T201548Z-83597489dabe`, 80/80 complete, exit 0):**
  - **Checksums (`1500` ticks, 80/80 vanilla-exact, `Intel == AMD`):** `Megabase_600=1148020752`, `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196`.

| Server | Save | `base` | `FA_CRAFT_STEP=1` (Δ%) | `FA_CRAFT_ITEMS=1` (Δ%) | `FA_CRAFT_FLOW=1` (Δ%) |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 188.36 | 188.86 (`+0.26%`) | 188.79 (`+0.23%`) | 189.66 (`+0.69%`) |
| Intel | `clux-5M-prom-106` | 106.69 | 106.73 (`+0.04%`) | 106.96 (`+0.25%`) | 107.20 (`+0.48%`) |
| Intel | `dmb_abucnasty` | 162.92 | 162.83 (`-0.05%`) | 163.60 (`+0.42%`) | 163.61 (`+0.43%`) |
| Intel | `mrx8024-8M-ammo` | 217.30 | 217.82 (`+0.24%`) | 217.90 (`+0.28%`) | 218.75 (`+0.67%`) |
| Intel | `mrx8024-8M-prom` | 71.32 | 71.37 (`+0.06%`) | 71.57 (`+0.34%`) | 71.69 (`+0.52%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+0.11%`** | **`+0.30%`** | **`+0.56%`** |
| AMD | `Megabase_600_Nauvis_done` | 119.81 | 121.30 (`+1.24%`) | 120.96 (`+0.96%`) | 121.90 (`+1.74%`) |
| AMD | `clux-5M-prom-106` | 68.85 | 68.87 (`+0.03%`) | 69.17 (`+0.47%`) | 69.35 (`+0.73%`) |
| AMD | `dmb_abucnasty` | 109.53 | 109.25 (`-0.25%`) | 111.39 (`+1.70%`) | 110.16 (`+0.58%`) |
| AMD | `mrx8024-8M-ammo` | 147.27 | 146.92 (`-0.24%`) | 147.12 (`-0.10%`) | 147.83 (`+0.38%`) |
| AMD | `mrx8024-8M-prom` | 46.60 | 46.49 (`-0.24%`) | 46.80 (`+0.43%`) | 46.76 (`+0.34%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+0.11%`** | **`+0.69%`** | **`+0.75%`** |

- **Stage C — Combined Performance (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261231T204307Z-4cc9b446f813`, 60/60 complete, exit 0):**
  - **Checksums (`1500` ticks, 60/60 vanilla-exact, `Intel == AMD`):** all 5 saves match vanilla exactly.
  - **Note:** AMD `base` on `mrx8024-8M-ammo` had one noisy rep (`143.02`, CV `4.34%` vs `147.27` in Stage B), inflating AMD's `8M-ammo` delta. Intel CVs were all `<0.26%`.

| Server | Save | `base` | `FLOW + ITEMS` (Δ%) | `FLOW + ITEMS + STEP` (Δ%) |
|---|---|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 188.62 | 189.67 (`+0.56%`) | 189.86 (`+0.66%`) |
| Intel | `clux-5M-prom-106` | 106.77 | 107.47 (`+0.65%`) | 107.51 (`+0.70%`) |
| Intel | `dmb_abucnasty` | 162.80 | 164.52 (`+1.05%`) | 164.64 (`+1.13%`) |
| Intel | `mrx8024-8M-ammo` | 217.81 | 218.84 (`+0.47%`) | 218.92 (`+0.51%`) |
| Intel | `mrx8024-8M-prom` | 71.35 | 71.93 (`+0.82%`) | 71.91 (`+0.79%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+0.71%`** | **`+0.76%`** |
| AMD | `Megabase_600_Nauvis_done` | 121.05 | 122.61 (`+1.29%`) | 122.29 (`+1.02%`) |
| AMD | `clux-5M-prom-106` | 69.05 | 69.10 (`+0.08%`) | 69.39 (`+0.49%`) |
| AMD | `dmb_abucnasty` | 110.69 | 110.20 (`-0.44%`) | 111.42 (`+0.67%`) |
| AMD | `mrx8024-8M-ammo` | 143.02 | 148.77 (`+4.02%`*) | 147.81 (`+3.35%`*) |
| AMD | `mrx8024-8M-prom` | 46.45 | 46.93 (`+1.04%`) | 47.02 (`+1.22%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+1.19%`** | **`+1.34%`** |

- **Verdict: CORRECT, VANILLA-EXACT & POSITIVE.** All three crafting optimizations passed shadow verification with zero mismatches and matched vanilla checksums across **140/140** live runs (`Intel == AMD`). `FA_CRAFT_FLOW=1` (`+0.56%` Intel / `+0.75%` AMD) and `FA_CRAFT_ITEMS=1` (`+0.30%` / `+0.69%`) are clear wins; `FA_CRAFT_STEP=1` adds a small incremental lift (`+0.11%` / `+0.11%` alone). Combined, all three reach **`+0.76%` Intel / `+1.34%` AMD** geomean over `FA_ALL_OPT=1` (with `Intel` rock-solid at `<0.26%` CV).

---

## Exp 48 — `FA_INS_MOTION=1/2/3/4` (5 Saves)

Benchmarked the opt-in SSE2 inserter motion fast path (`src/fa_ins_motion.c`) on `4436e77` on top of `FA_ALL_OPT=1` across all 5 saves (`1` both legs, `2` shadow, `3` drop only, `4` pickup only).

- **Stage A — Shadow Verification (Intel, `1×500`, `FA_ALL_OPT=1 FA_INS_MOTION=2 FA_STATS=2`, `20261231T210342Z-3067b7993037`, 5/5 complete, exit 0):**
  - `on=1`, `reason=0`, `bid=1 vc=1 vd=1 vp=1 err=0 perr=0`, **`unv=0, mm=0`** across **3,951,255** drop hits and **3,358,649** pickup hits (**7,309,904** total verified checks).

| Save | `visits` | Drop `hit` / `miss` (`mm`) | Pickup `hit` / `miss` (`mm`) |
|---|---:|---:|---:|
| `clux-5M-prom-106` | 4,065,662 | 944,492 / 630,136 (`0`) | 778,054 / 1,712,980 (`0`) |
| `dmb_abucnasty` | 2,637,326 | 580,127 / 416,917 (`0`) | 494,866 / 1,145,416 (`0`) |
| `mrx8024-8M-ammo` | 2,012,787 | 461,777 / 364,251 (`0`) | 413,907 / 772,852 (`0`) |
| `mrx8024-8M-prom` | 5,337,093 | 1,387,404 / 886,448 (`0`) | 1,188,605 / 1,874,636 (`0`) |
| `Megabase_600_Nauvis_done` | 2,342,628 | 577,455 / 449,828 (`0`) | 483,217 / 832,128 (`0`) |

- **Stage B — Live Performance (`2×1500`, `FA_ALL_OPT=1 FA_STATS=0`, `20261231T210618Z-54e053da6258`, 80/80 complete, exit 0):**
  - **Checksums (`1500` ticks, 80/80 vanilla-exact, `Intel == AMD`):** `Megabase_600=1148020752`, `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196`.

| Server | Save | `base` | `1` (both, Δ%) | `3` (drop, Δ%) | `4` (pickup, Δ%) |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 188.44 | 188.47 (`+0.01%`) | 188.44 (`-0.00%`) | 188.84 (`+0.21%`) |
| Intel | `clux-5M-prom-106` | 106.65 | 106.66 (`+0.01%`) | 106.65 (`+0.01%`) | 106.52 (`-0.12%`) |
| Intel | `dmb_abucnasty` | 162.92 | 162.76 (`-0.10%`) | 162.72 (`-0.12%`) | 162.73 (`-0.12%`) |
| Intel | `mrx8024-8M-ammo` | 217.56 | 217.60 (`+0.02%`) | 217.61 (`+0.02%`) | 217.60 (`+0.02%`) |
| Intel | `mrx8024-8M-prom` | 71.35 | 71.35 (`+0.00%`) | 71.34 (`-0.01%`) | 71.34 (`-0.01%`) |
| **Intel** | **Geomean (5 saves)** | — | **`-0.01%`** | **`-0.02%`** | **`-0.00%`** |
| AMD | `Megabase_600_Nauvis_done` | 121.49 | 121.32 (`-0.14%`) | 121.00 (`-0.40%`) | 121.22 (`-0.22%`) |
| AMD | `clux-5M-prom-106` | 68.68 | 69.11 (`+0.64%`) | 69.16 (`+0.69%`) | 69.14 (`+0.67%`) |
| AMD | `dmb_abucnasty` | 109.90 | 110.48 (`+0.53%`) | 110.19 (`+0.27%`) | 110.30 (`+0.36%`) |
| AMD | `mrx8024-8M-ammo` | 147.56 | 147.11 (`-0.30%`) | 146.21 (`-0.91%`) | 147.27 (`-0.20%`) |
| AMD | `mrx8024-8M-prom` | 46.58 | 46.60 (`+0.04%`) | 46.63 (`+0.10%`) | 46.54 (`-0.08%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+0.15%`** | **`-0.05%`** | **`+0.11%`** |

- **Verdict: CORRECT & VANILLA-EXACT, NEUTRAL / KEEP OPT-IN.** Shadow verification passed (`7,309,904` verified checks, `unv=0 mm=0`) and all 80/80 live runs matched vanilla checksums (`Intel == AMD`). However, performance is flat on Intel (`-0.01%` / `-0.02%` / `-0.00%`) and within noise on AMD (`+0.15%` / `-0.05%` / `+0.11%`). Keep off in `FA_ALL_OPT`.

---

## Exp 49 — Full-Stack Sweeps: `all_opt` vs `all_opt_max` vs Relaxed Variants (5 Saves)

Benchmarked all positive opt-in gains from `RANKING.md` and Exp 47 stacked on top of `FA_ALL_OPT=1` across all 5 saves on both Intel and AMD in parallel (`2×1500`, `FA_STATS=0`).

- **Extra flags in `all_opt_max` (all 9 vanilla-exact):** `FA_CRAFT_FLOW=1 FA_CRAFT_ITEMS=1 FA_CRAFT_STEP=1 FA_EN_LAZY=3 FA_RADAR_QUEUE=1 FA_ORBIT_SLOTS=1 FA_REPACK=2 FA_TL_SCHEDULE=1 FA_PACK_21=3`.
  - Excluded: `FA_COLOC_OPT` (separate branch), `FA_POLLUTION_PREFETCH=1` (Intel `-0.18%`), `FA_CRAFT_OPT=3` (conflicts with `FA_CRAFT_STEP=1`).

- **Stage A — `all_opt` vs `all_opt_max` (`20261231T215756Z-7101ef8d9b69`, 40/40 complete, exit 0, strict checksums):**
  - **Checksums:** 40/40 **vanilla-exact** (`Intel == AMD`).

| Server | Save | `all_opt` | `all_opt_max` (Δ% / CV%) |
|---|---|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 188.78 | 193.42 (`+2.46%` / `0.07%`) |
| Intel | `clux-5M-prom-106` | 106.44 | 108.12 (`+1.58%` / `0.05%`) |
| Intel | `dmb_abucnasty` | 163.04 | 170.74 (`+4.72%` / `0.17%`) |
| Intel | `mrx8024-8M-ammo` | 217.87 | 225.70 (`+3.59%` / `0.06%`) |
| Intel | `mrx8024-8M-prom` | 71.35 | 72.69 (`+1.88%` / `0.08%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+2.84%`** |
| AMD | `Megabase_600_Nauvis_done` | 120.88 | 122.68 (`+1.48%` / `0.57%`) |
| AMD | `clux-5M-prom-106` | 68.75 | 69.39 (`+0.94%` / `0.61%`) |
| AMD | `dmb_abucnasty` | 110.19 | 114.26 (`+3.70%` / `1.11%`) |
| AMD | `mrx8024-8M-ammo` | 146.98 | 149.12 (`+1.46%` / `0.24%`) |
| AMD | `mrx8024-8M-prom` | 46.47 | 46.75 (`+0.59%` / `0.01%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+1.63%`** |

- **Stage B — `all_opt_max` vs `all_opt_max_rel` (`+ FA_RELAXED=1`) vs `all_opt_max_rel_s2` (`+ FA_RELAXED=1 FA_EOL_SORT=2`) (`20261231T222508Z-aac67f6e67ae`, 60/60 complete, exit 0, `--allow-checksum-mismatch`):**

| Server | Save | `all_opt_max` | `all_opt_max_rel` (Δ%) | `all_opt_max_rel_s2` (Δ%) |
|---|---|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 193.22 | 198.70 (`+2.84%`) | 199.73 (`+3.37%`) |
| Intel | `clux-5M-prom-106` | 108.11 | 110.26 (`+1.99%`) | 111.03 (`+2.70%`) |
| Intel | `dmb_abucnasty` | 170.98 | 178.24 (`+4.24%`) | 179.35 (`+4.89%`) |
| Intel | `mrx8024-8M-ammo` | 225.52 | 230.77 (`+2.33%`) | 232.07 (`+2.90%`) |
| Intel | `mrx8024-8M-prom` | 72.74 | 74.31 (`+2.16%`) | 74.94 (`+3.03%`) |
| **Intel** | **Geomean (vs `all_opt_max` / vs Exp 44 `glibc`)** | — / **`+57.51%`** | **`+2.71%`** / **`+61.78%`** | **`+3.38%`** / **`+62.83%`** |
| AMD | `Megabase_600_Nauvis_done` | 122.80 | 124.76 (`+1.60%`) | 126.20 (`+2.77%`) |
| AMD | `clux-5M-prom-106` | 69.23 | 70.15 (`+1.34%`) | 71.37 (`+3.10%`) |
| AMD | `dmb_abucnasty` | 115.85 | 117.74 (`+1.63%`) | 121.44 (`+4.82%`) |
| AMD | `mrx8024-8M-ammo` | 148.70 | 149.98 (`+0.86%`) | 152.36 (`+2.45%`) |
| AMD | `mrx8024-8M-prom` | 46.81 | 47.45 (`+1.36%`) | 47.88 (`+2.29%`) |
| **AMD** | **Geomean (vs `all_opt_max` / vs Exp 44 `glibc`)** | — / **`+59.93%`** | **`+1.36%`** / **`+62.10%`** | **`+3.08%`** / **`+64.86%`** |

- **Checksum Verification:**
  - `all_opt_max`: 20/20 **vanilla-exact** (`Intel == AMD`).
  - `all_opt_max_rel`: 20/20 **self-deterministic** (`Intel == AMD`), matching Exp 44 `ALL_OPT + RELAXED` checksums (`Megabase_600=2816497010`, `clux=676772519`, `abucnasty=737295932`, `8M-ammo=3594836468`, `8M-prom=3263107642`).
  - `all_opt_max_rel_s2`: matched on `Megabase_600` (`2394598511`), `abucnasty` (`1058768676`), and `8M-ammo` (`1550997685`); expected address-order drift on `clux` and `8M-prom`.
- **Verdict: STRONG STACKING GAINS.** The 9 extra vanilla-exact flags add **`+2.84%` Intel / `+1.63%` AMD** over `FA_ALL_OPT=1` (`+57.51%` / `+59.93%` vs Exp 44 `glibc`), surpassing the previous `ALL_OPT + RELAXED` preset while staying 100% vanilla-exact. Adding `FA_RELAXED=1` reaches **`+61.78%` Intel / `+62.10%` AMD** self-deterministic (`Intel == AMD`). Peak experimental (`+ FA_EOL_SORT=2`) reaches **`+62.83%` Intel / `+64.86%` AMD** vs `glibc` with address-order drift on 2/5 saves.

## Exp 50 — `FA_EOL_PRED=1`, Lab and Thruster Order From the Last Tick (5 Saves)

Entities which stay in an update list keep their order, so the order of the last tick tells which nodes come 8 to 10 visits later. The loops prefetch those instead of following one cold link at a time. All runs on top of `FA_ALL_OPT=1`, which now holds the Exp 49 flags.

- **Screen (`20270101T013658Z-5b82de51e3ed`, 2×1000), together with the rejected `FA_POOL_SYNC` of Exp 51:**

| Server | Save | base | `pred` (Δ% / CV%) | `sync1ms` (Δ% / CV%) | `sync20ms` (Δ% / CV%) | `sync_b3` (Δ% / CV%) |
|---|---|---:|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 190.47 | 192.79 (`+1.22%` / `0.19%`) | 192.09 (`+0.85%` / `0.07%`) | 192.01 (`+0.81%` / `0.33%`) | 191.37 (`+0.47%` / `0.15%`) |
| Intel | `clux-5M-prom-106` | 107.38 | 107.64 (`+0.24%` / `0.02%`) | 107.40 (`+0.02%` / `0.32%`) | 107.54 (`+0.15%` / `0.08%`) | 107.46 (`+0.08%` / `0.09%`) |
| Intel | `dmb_abucnasty` | 168.26 | 168.96 (`+0.41%` / `0.02%`) | 167.08 (`-0.70%` / `0.23%`) | 167.11 (`-0.68%` / `0.26%`) | 168.46 (`+0.12%` / `0.09%`) |
| Intel | `mrx8024-8M-ammo` | 222.07 | 222.69 (`+0.28%` / `0.05%`) | 220.25 (`-0.82%` / `0.29%`) | 221.08 (`-0.45%` / `0.11%`) | 222.86 (`+0.36%` / `0.04%`) |
| Intel | `mrx8024-8M-prom` | 72.02 | 72.23 (`+0.30%` / `0.16%`) | 71.74 (`-0.39%` / `0.21%`) | 71.77 (`-0.35%` / `0.31%`) | 72.11 (`+0.12%` / `0.05%`) |
| **Intel** | **Geomean** | — | **`+0.49%`** | **`-0.21%`** | **`-0.11%`** | **`+0.23%`** |
| AMD | `Megabase_600_Nauvis_done` | 121.99 | 123.20 (`+0.99%` / `0.20%`) | 119.60 (`-1.96%` / `0.14%`) | 119.57 (`-1.98%` / `0.63%`) | 122.79 (`+0.65%` / `0.63%`) |
| AMD | `clux-5M-prom-106` | 69.08 | 69.61 (`+0.76%` / `0.16%`) | 68.96 (`-0.18%` / `0.21%`) | 68.69 (`-0.57%` / `0.65%`) | 68.74 (`-0.50%` / `0.13%`) |
| AMD | `dmb_abucnasty` | 113.82 | 114.96 (`+1.00%` / `0.42%`) | 108.84 (`-4.38%` / `0.45%`) | 108.34 (`-4.81%` / `0.61%`) | 112.62 (`-1.05%` / `0.36%`) |
| AMD | `mrx8024-8M-ammo` | 146.33 | 146.48 (`+0.10%` / `0.84%`) | 142.76 (`-2.44%` / `0.70%`) | 143.53 (`-1.91%` / `0.86%`) | 137.17 (`-6.26%` / `3.64%`) |
| AMD | `mrx8024-8M-prom` | 46.59 | 46.98 (`+0.83%` / `0.37%`) | 46.73 (`+0.30%` / `0.69%`) | 46.53 (`-0.13%` / `0.13%`) | 46.52 (`-0.16%` / `0.15%`) |
| **AMD** | **Geomean** | — | **`+0.74%`** | **`-1.75%`** | **`-1.90%`** | **`-1.50%`** |

- **Stage A (`20270101T024210Z-b22c646a7805`, Intel, 1×500, `FA_EOL_PRED=2`):** on in all 5 saves, labs about 99% and thrusters 99.8% in step with the record, no thruster visits on `8M-ammo`. The flag only prefetches, so there is no mismatch counter. It ran after Stage B, because its first config was refused.
- **Stage B (`20270101T022200Z-f9db448260f8`, 2×1500, strict checksums, 20/20 vanilla-exact):**

| Server | Save | base | `pred` (Δ% / CV%) |
|---|---|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 193.33 | 195.47 (`+1.10%` / `0.08%`) |
| Intel | `clux-5M-prom-106` | 108.07 | 108.34 (`+0.25%` / `0.04%`) |
| Intel | `dmb_abucnasty` | 170.70 | 171.43 (`+0.42%` / `0.24%`) |
| Intel | `mrx8024-8M-ammo` | 225.58 | 226.41 (`+0.37%` / `0.04%`) |
| Intel | `mrx8024-8M-prom` | 72.78 | 73.00 (`+0.31%` / `0.00%`) |
| **Intel** | **Geomean** | — | **`+0.49%`** |
| AMD | `Megabase_600_Nauvis_done` | 122.99 | 125.90 (`+2.37%` / `1.09%`) |
| AMD | `clux-5M-prom-106` | 69.54 | 69.44 (`-0.14%` / `0.55%`) |
| AMD | `dmb_abucnasty` | 115.08 | 115.66 (`+0.50%` / `0.67%`) |
| AMD | `mrx8024-8M-ammo` | 149.35 | 145.02 (`-2.90%` / `5.41%`) |
| AMD | `mrx8024-8M-prom` | 46.89 | 47.14 (`+0.55%` / `0.06%`) |
| **AMD** | **Geomean** | — | **`+0.06%`** |

  One AMD run of `8M-ammo` was slow (CV 5.41%), so the AMD geomean of this session is not usable. Exp 52 and 53 repeat the flag.
- **Later change:** `Lab::performResearch` searches a vector of 16 bytes per science pack, and only its first cache line was prefetched. Prefetching all of it shortened the lab phase from `-12.3%` to `-20.8%` on `Megabase_600`, `-14.1%` to `-26.6%` on `abucnasty` and `-6.1%` to `-15.7%` on `8M-ammo` (5800H, 2×400). Whole-tick differences were within noise.
- **Verdict: POSITIVE.** Intel `+0.49%`, `+0.47%` and, with the later change, `+0.52%` in three sessions, every save faster each time. AMD `+0.06%` (noisy), `+1.02%`, `+0.98%`.

## Exp 51 — Rejected Candidates

All were vanilla-exact. Except for `FA_POOL_SYNC` they were only screened on the laptop (Ryzen 7 5800H, 400 ticks, noise about 0.5 to 1%). None is in the tree.

| Candidate | Idea | Result |
|---|---|---|
| `FA_POOL_SYNC` | Watch the busy worker list for a while before the main thread sleeps in `ThreadPool::synchronize` | Server screen above: AMD `-1.50%` to `-1.90%`, Intel `-0.21%` to `+0.23%` |
| `FA_INV_SUM` | AVX2 for `Inventory::sumCounts` | `-0.10%`. 0.91 to 0.86 ns per slot, memory is the limit. Shadow: 139.6M slots on `Megabase_600`, 48.4M on `8M-ammo`, 0 mismatches |
| `FA_EOL_AST` | Prefetch the chunk links of asteroids | `-0.43%` on `clux`, `8M-prom`, `abucnasty` |
| `FA_SP_TILES` | Separate prefetch pass over platform tiles | `-0.63%`, platform phase 12 to 23% longer |
| `FA_EOL_PRED` on more lists | Eight lists instead of two, rocket silos | `-1.57%` and `-0.96%` in two runs |
| `FA_FLOW_FIND` | Search production statistics forward from the last hit, or where the key was last time | Shadow: 1.39M searches on 3 saves, 0 mismatches. `+0.32%`, then `-0.23%` on `clux`, within noise. In profiles the search saves 0.05 to 0.12% of all user cycles |

The laptop is not steady enough to judge UPS differences below about 3%. What each verdict rests on:

- **Server:** `FA_POOL_SYNC`.
- **Laptop, but not on UPS:** `FA_INV_SUM` (time per slot, and `FA_HUB_COUNTS` now avoids most of those walks), `FA_SP_TILES` (platform phase 12 to 23% longer), `FA_FLOW_FIND` (at most 0.12% of user cycles to gain).
- **Laptop UPS only:** `FA_EOL_AST`, within noise. Asteroids take up to 8% of the main thread's samples on `clux` and `8M-prom`, so it got a server screen: rejected there as well (Exp 62). `FA_EOL_PRED` on more lists, also only laptop UPS, but slower than the noise in both runs and without a measured ceiling, so it stays rejected.

## Exp 52 — `FA_SP_CHUNKS=1`, Asteroid Chunk Loop in Blocks (5 Saves)

- **Stage A (`20270101T032421Z-04966e93047a`, Intel, 1×500, shadow):** on in all 5 saves, 100.7M chunks checked, 0 mismatches.
- **Stage B and stack (`20270101T032635Z-e6203014b0ea`, 2×1500, strict checksums, 40/40 vanilla-exact):**

| Server | Save | base | `pred` (Δ% / CV%) | `chunks` (Δ% / CV%) | `both` (Δ% / CV%) |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 193.41 | 195.31 (`+0.98%` / `0.25%`) | 193.06 (`-0.18%` / `0.10%`) | 195.28 (`+0.97%` / `0.09%`) |
| Intel | `clux-5M-prom-106` | 108.12 | 108.44 (`+0.30%` / `0.04%`) | 107.42 (`-0.65%` / `0.45%`) | 108.06 (`-0.06%` / `0.01%`) |
| Intel | `dmb_abucnasty` | 170.38 | 171.21 (`+0.49%` / `0.11%`) | 170.62 (`+0.14%` / `0.15%`) | 170.93 (`+0.32%` / `0.01%`) |
| Intel | `mrx8024-8M-ammo` | 225.40 | 226.22 (`+0.36%` / `0.08%`) | 224.90 (`-0.22%` / `0.02%`) | 225.03 (`-0.16%` / `0.16%`) |
| Intel | `mrx8024-8M-prom` | 72.77 | 72.92 (`+0.21%` / `0.02%`) | 72.64 (`-0.18%` / `0.05%`) | 72.89 (`+0.17%` / `0.04%`) |
| **Intel** | **Geomean** | — | **`+0.47%`** | **`-0.22%`** | **`+0.25%`** |
| AMD | `Megabase_600_Nauvis_done` | 122.72 | 124.12 (`+1.14%` / `0.45%`) | 122.61 (`-0.09%` / `0.36%`) | 125.26 (`+2.07%` / `0.44%`) |
| AMD | `clux-5M-prom-106` | 69.59 | 69.51 (`-0.11%` / `0.18%`) | 70.10 (`+0.73%` / `0.05%`) | 70.04 (`+0.64%` / `0.38%`) |
| AMD | `dmb_abucnasty` | 113.27 | 117.01 (`+3.30%` / `0.54%`) | 114.76 (`+1.32%` / `1.29%`) | 114.86 (`+1.40%` / `1.59%`) |
| AMD | `mrx8024-8M-ammo` | 147.93 | 148.82 (`+0.61%` / `0.54%`) | 148.44 (`+0.35%` / `0.11%`) | 149.39 (`+0.99%` / `0.11%`) |
| AMD | `mrx8024-8M-prom` | 46.92 | 47.01 (`+0.18%` / `0.25%`) | 47.01 (`+0.17%` / `0.20%`) | 47.46 (`+1.14%` / `0.35%`) |
| **AMD** | **Geomean** | — | **`+1.02%`** | **`+0.50%`** | **`+1.25%`** |

- **Verdict: NEUTRAL, stays opt-in.** The platform phase is about 14% shorter on the laptop, but Intel is `-0.22%` with 4 of 5 saves slower. A good part of the AMD `+0.50%` comes from `abucnasty` at a CV of 1.3%.

## Exp 53 — `FA_AC_SPAWN=1`, Collector Search for New Chunks (5 Saves)

Each chunk left by a dying asteroid is offered to all collectors of the platform: 74,232 searches and 15.1M collector tests in 300 ticks on `clux`.

- **Stage A, 256 bit version (`20270101T035320Z-0a39f96250d1`, Intel, 1×500, shadow):** 3.27M calls on 5 saves, 0 mismatches.
- **Stage B, 256 bit version (`20270101T035533Z-c9abddb1104d`, 2×1500, 30/30 vanilla-exact). `all3` adds `FA_EOL_PRED=1 FA_SP_CHUNKS=1`:**

| Server | Save | base | `spawn` (Δ% / CV%) | `all3` (Δ% / CV%) |
|---|---|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 193.73 | 190.77 (`-1.53%` / `0.05%`) | 192.72 (`-0.52%` / `0.05%`) |
| Intel | `clux-5M-prom-106` | 108.05 | 109.17 (`+1.04%` / `0.05%`) | 109.36 (`+1.21%` / `0.04%`) |
| Intel | `dmb_abucnasty` | 170.85 | 169.62 (`-0.71%` / `0.04%`) | 170.05 (`-0.47%` / `0.06%`) |
| Intel | `mrx8024-8M-ammo` | 225.42 | 224.30 (`-0.49%` / `0.02%`) | 224.80 (`-0.27%` / `0.14%`) |
| Intel | `mrx8024-8M-prom` | 72.72 | 73.54 (`+1.14%` / `0.08%`) | 73.86 (`+1.57%` / `0.01%`) |
| **Intel** | **Geomean** | — | **`-0.12%`** | **`+0.30%`** |
| AMD | `Megabase_600_Nauvis_done` | 122.56 | 122.67 (`+0.09%` / `0.38%`) | 124.58 (`+1.64%` / `0.39%`) |
| AMD | `clux-5M-prom-106` | 69.50 | 70.47 (`+1.39%` / `0.65%`) | 71.31 (`+2.61%` / `0.09%`) |
| AMD | `dmb_abucnasty` | 115.90 | 112.80 (`-2.68%` / `1.88%`) | 115.47 (`-0.37%` / `1.34%`) |
| AMD | `mrx8024-8M-ammo` | 148.71 | 148.16 (`-0.37%` / `0.18%`) | 149.85 (`+0.77%` / `0.69%`) |
| AMD | `mrx8024-8M-prom` | 47.04 | 47.44 (`+0.85%` / `0.01%`) | 48.43 (`+2.96%` / `0.26%`) |
| **AMD** | **Geomean** | — | **`-0.15%`** | **`+1.51%`** |

- **Why Intel lost on saves which hardly use it:** placebo run with counters (`20270101T041641Z-388520830a57`, Intel, 2×1500). `FA_AC_SPAWN=0` in the environment: `-0.03%` / `+0.01%` on `Megabase_600` / `abucnasty`. `FA_AC_SPAWN=1`: `-1.53%` / `-0.74%`, while user cycles (`-0.02%` / `+0.15%`) and instructions (`0.00%`) stayed the same. Same cycles and more time points to a lower clock. The search was the only new 256 bit floating point code, so it now tests two collectors at a time instead of four. On the laptop both versions are equally fast (`+1.54%` and `+1.45%` on `clux` and `8M-prom`). The clock itself was not measured.
- **Stage A, 128 bit version (`20270101T044444Z-ed359c512a4c`):** same counts, 0 mismatches.
- **Stage B and stack, 128 bit version, `pred` with the later change of Exp 50 (`20270101T044657Z-8f91ec0de97b`, 2×1500, 40/40 vanilla-exact):**

| Server | Save | base | `pred` (Δ% / CV%) | `spawn` (Δ% / CV%) | `both` (Δ% / CV%) |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 193.45 | 195.60 (`+1.11%` / `0.10%`) | 193.43 (`-0.01%` / `0.06%`) | 195.68 (`+1.15%` / `0.02%`) |
| Intel | `clux-5M-prom-106` | 108.03 | 108.41 (`+0.36%` / `0.10%`) | 109.89 (`+1.73%` / `0.04%`) | 110.20 (`+2.02%` / `0.06%`) |
| Intel | `dmb_abucnasty` | 170.41 | 171.20 (`+0.46%` / `0.00%`) | 170.39 (`-0.01%` / `0.14%`) | 171.19 (`+0.46%` / `0.04%`) |
| Intel | `mrx8024-8M-ammo` | 225.15 | 225.92 (`+0.34%` / `0.06%`) | 225.57 (`+0.18%` / `0.02%`) | 225.85 (`+0.31%` / `0.16%`) |
| Intel | `mrx8024-8M-prom` | 72.74 | 72.98 (`+0.33%` / `0.04%`) | 73.88 (`+1.57%` / `0.09%`) | 74.09 (`+1.85%` / `0.06%`) |
| **Intel** | **Geomean** | — | **`+0.52%`** | **`+0.69%`** | **`+1.16%`** |
| AMD | `Megabase_600_Nauvis_done` | 122.35 | 124.95 (`+2.13%` / `0.74%`) | 123.02 (`+0.55%` / `0.73%`) | 126.17 (`+3.12%` / `0.19%`) |
| AMD | `clux-5M-prom-106` | 69.40 | 69.98 (`+0.84%` / `0.62%`) | 70.26 (`+1.24%` / `0.65%`) | 70.61 (`+1.75%` / `0.42%`) |
| AMD | `dmb_abucnasty` | 115.22 | 114.77 (`-0.39%` / `0.97%`) | 114.53 (`-0.60%` / `0.10%`) | 116.98 (`+1.53%` / `0.17%`) |
| AMD | `mrx8024-8M-ammo` | 148.51 | 150.21 (`+1.15%` / `0.59%`) | 148.70 (`+0.13%` / `0.53%`) | 144.49 (`-2.70%` / `4.47%`) |
| AMD | `mrx8024-8M-prom` | 46.68 | 47.25 (`+1.21%` / `0.13%`) | 47.32 (`+1.37%` / `0.02%`) | 47.95 (`+2.73%` / `0.80%`) |
| **AMD** | **Geomean** | — | **`+0.98%`** | **`+0.53%`** | **`+1.26%`** |

- **Verdict: POSITIVE.** The loss on `Megabase_600` is gone and the two platform saves gain more than before. With `FA_EOL_PRED=1`: Intel `+1.16%`, all 5 saves faster. AMD `+1.26%` in spite of one slow run on `8M-ammo` (CV 4.47%).

## Exp 54 — `FA_INS_STACKS=1`, Inserters Pass Over Empty Stacks (5 Saves)

An inserter which takes from an inventory looks at its stacks one by one from the end. In 300 ticks on `Megabase_600` that were 123.7M stacks in 3.3M searches, and the loop took 6.9% of the main thread's samples.

- **Stage A (`20270101T051847Z-b7e1a9d96020`, Intel, 1×500, shadow):** on in all 5 saves, 13.0M stacks taken up by the native loop, all where predicted, 0 mismatches.
- **Stage B and stack (`20270101T052101Z-eff77de40347`, 2×1500, strict checksums, 30/30 vanilla-exact). `all3` is `FA_INS_STACKS=1 FA_EOL_PRED=1 FA_AC_SPAWN=1`:**

| Server | Save | base | `stacks` (Δ% / CV%) | `all3` (Δ% / CV%) |
|---|---|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 193.30 | 199.51 (`+3.21%` / `0.03%`) | 201.77 (`+4.38%` / `0.02%`) |
| Intel | `clux-5M-prom-106` | 108.11 | 108.05 (`-0.06%` / `0.05%`) | 110.24 (`+1.97%` / `0.06%`) |
| Intel | `dmb_abucnasty` | 170.47 | 170.43 (`-0.02%` / `0.01%`) | 171.21 (`+0.44%` / `0.05%`) |
| Intel | `mrx8024-8M-ammo` | 225.48 | 225.65 (`+0.08%` / `0.15%`) | 226.52 (`+0.46%` / `0.14%`) |
| Intel | `mrx8024-8M-prom` | 72.69 | 72.57 (`-0.17%` / `0.01%`) | 73.93 (`+1.71%` / `0.01%`) |
| **Intel** | **Geomean** | — | **`+0.60%`** | **`+1.78%`** |
| AMD | `Megabase_600_Nauvis_done` | 122.87 | 127.86 (`+4.06%` / `0.72%`) | 130.60 (`+6.29%` / `0.43%`) |
| AMD | `clux-5M-prom-106` | 69.34 | 69.26 (`-0.12%` / `0.55%`) | 70.60 (`+1.81%` / `0.90%`) |
| AMD | `dmb_abucnasty` | 115.60 | 114.38 (`-1.06%` / `0.51%`) | 114.94 (`-0.57%` / `1.82%`) |
| AMD | `mrx8024-8M-ammo` | 148.80 | 148.81 (`+0.00%` / `0.26%`) | 150.06 (`+0.85%` / `0.57%`) |
| AMD | `mrx8024-8M-prom` | 47.01 | 46.89 (`-0.26%` / `0.34%`) | 47.97 (`+2.04%` / `0.51%`) |
| **AMD** | **Geomean** | — | **`+0.51%`** | **`+2.06%`** |

- **Verdict: POSITIVE.** `+3.21%` Intel and `+4.06%` AMD on `Megabase_600`, which keeps large and mostly empty chests, and within 0.2% on the other saves on Intel. The three flags together give `+1.78%` Intel and `+2.06%` AMD. All 5 saves are faster on Intel, and AMD `abucnasty` is `-0.57%` at a CV of 1.82%.
- **Also tried, rejected on the laptop (by profile and event counts, not by UPS alone):** `FA_CHART_ORDER` (prefetch the nodes of the chart request set in last tick's order): `-0.61%` on `8M-ammo`, tree walk 0.43% to 0.35% of all user cycles. `FA_RELINK` (keep a moving entity in the map cells which it does not leave): no entity qualified in 300 ticks on `clux`, `8M-prom` and `Megabase_600`. The moves looked at on `clux` had a bounding box without extent, which covers a single cell, so there is nothing to keep.

## Exp 55 — `-DFA_EN_V128=1`, Electric Network Without 256-bit Vectors (5 Saves)

Exp 53 lost time on Intel at unchanged user cycles until its 256-bit floating point was removed. The electric network code of the preset uses 256-bit floating point as well, so this build does the same operations as two 128-bit halves. It is a build option, so each session below holds one build.

- **Clock hint (`20270101T051335Z-530f174fa301`, Intel, 2×1000, `perf` counters of the whole process):** user cycles per task-clock second were 4.477 GHz with the preset and 4.501 GHz with `FA_EN_OPT`, `FA_EN_SPARSE`, `FA_EN_WINDOW` and `FA_EN_LAZY` at 0 on `Megabase_600`, and 4.455 and 4.514 GHz on `clux`. This is indirect, the work differs between the two. The clock itself was not measured.
- **Prototype, Intel, base only, 2×1500, builds in turn** (256 bit `20270101T054115Z-0fc65a40f6f3`, `20270101T055132Z-635c454072ca`; 128 bit `20270101T054624Z-54fdca8d2954`, `20270101T055642Z-79e686d72118`): every save faster in both pairs.
- **Final build, both CPUs, 2×1500, builds in turn** (128 bit `20270101T061436Z-c6a0270ad8d6`, `20270101T064158Z-b1578d9e36d6`; 256 bit `20270101T062818Z-bc0f51d28dee`, `20270101T065540Z-49062f979d1f`), 80/80 vanilla-exact. Change of the 128-bit against the 256-bit build, mean of two sessions each. `all3` is `FA_INS_STACKS=1 FA_EOL_PRED=1 FA_AC_SPAWN=1`:

| Save | Intel `base` | Intel `all3` | AMD `base` | AMD `all3` |
|---|---:|---:|---:|---:|
| `Megabase_600_Nauvis_done` | `+1.58%` | `+1.72%` | `-0.25%` | `-0.19%` |
| `clux-5M-prom-106` | `+1.23%` | `+1.20%` | `-0.01%` | `+0.01%` |
| `dmb_abucnasty` | `+0.69%` | `+0.77%` | `-0.94%` | `-0.64%` |
| `mrx8024-8M-ammo` | `+1.69%` | `+1.68%` | `-1.85%` | `+1.71%` |
| `mrx8024-8M-prom` | `+0.58%` | `+0.53%` | `+0.05%` | `-0.43%` |
| **Geomean** | **`+1.15%`** | **`+1.18%`** | **`-0.60%`** | **`+0.09%`** |

  Intel sessions of the same build agree within 0.2%. AMD `8M-ammo` has single runs which are several percent slow (CV up to 5.1%), so its two AMD values mean little.
- **Everything together on Intel:** `all3` on the 128-bit build against the preset on the 256-bit build is `+2.94%` (`+6.17%` `Megabase_600`, `+3.25%` `clux`, `+1.11%` `abucnasty`, `+2.10%` `8M-ammo`, `+2.12%` `8M-prom`).
- **Verdict: POSITIVE on Intel, no gain on AMD.** Use it for the i7-12700KF and keep 256 bit on AMD. Other Intel CPUs were not tested.

## Exp 56 — Tick Breakdown With the Current Preset (5 Saves, Profiling Only)

Where the time of a tick goes with `FA_ALL_OPT=1`, as a budget for further work. Nothing was changed or compared here.

- Session `20270101T092553Z-8f11a7484715`, both servers, 2x1500 ticks (3,000 per save and server), `--benchmark-verbose all`, perf off.
- Configuration: `FA_ALL_OPT=1 FA_INS_STACKS=1 FA_AC_SPAWN=1 FA_EOL_PRED=1 FA_STATS=0`, commit `c92e05d`, normal (256-bit) build.
- Plain UPS without timings: mean of sessions `20270101T062818Z-bc0f51d28dee` and `20270101T065540Z-49062f979d1f` (`all3`, 2x1500 each).
- Values are averages in ms per tick and percent of `wholeUpdate`.

### How to read it

- **main**: work on the main thread. **parallel**: the main thread waits while workers run, so the row is real wall time, but the work is spread over threads.
- Nesting was checked against the timer code in the Linux binary. `entityUpdate` is the only top row with sub-rows that add up. The rows under "Overlapping or nested" are NOT added: electric, heat and fluid run side by side inside `electricHeatFluidCircuitUpdate`, the others run on workers, across ticks, or inside another row.
- The remainder is main-thread work outside every timer. In the sampled profile it is mostly `OrbitalLogistics::update` and production statistics.

### Plain speed against the timings run

| Server | Save | UPS plain | ms plain | UPS with timings | wholeUpdate ms | timings cost |
|---|---|---:|---:|---:|---:|---:|
| intel | Megabase | 201.8 | 4.955 | 201.6 | 4.956 | +0.1% |
| intel | clux | 110.2 | 9.074 | 110.2 | 9.065 | -0.0% |
| intel | abucnasty | 171.2 | 5.840 | 171.2 | 5.836 | +0.0% |
| intel | 8M-ammo | 226.4 | 4.418 | 226.1 | 4.418 | +0.1% |
| intel | 8M-prom | 73.9 | 13.536 | 74.0 | 13.512 | -0.1% |
| amd | Megabase | 130.4 | 7.669 | 130.6 | 7.652 | -0.1% |
| amd | clux | 70.9 | 14.097 | 70.9 | 14.091 | +0.0% |
| amd | abucnasty | 115.0 | 8.697 | 115.0 | 8.685 | -0.0% |
| amd | 8M-ammo | 147.2 | 6.793 | 149.6 | 6.681 | -1.6% |
| amd | 8M-prom | 48.0 | 20.812 | 48.0 | 20.830 | +0.1% |

### Intel: top rows, they add up to wholeUpdate

| Row | Thread | Megabase | clux | abucnasty | 8M-ammo | 8M-prom |
|---|---|---:|---:|---:|---:|---:|
| entityUpdate | main | 2.598 (52.4%) | 5.599 (61.8%) | 2.958 (50.7%) | 2.091 (47.3%) | 8.392 (62.1%) |
| transportLinesUpdate | parallel | 0.477 (9.6%) | 0.635 (7.0%) | 0.440 (7.5%) | 0.343 (7.8%) | 0.908 (6.7%) |
| electricHeatFluidCircuitUpdate | parallel | 0.492 (9.9%) | 0.524 (5.8%) | 0.736 (12.6%) | 0.519 (11.7%) | 0.744 (5.5%) |
| controlBehaviorUpdate | parallel | 0.314 (6.3%) | 0.404 (4.5%) | 0.756 (12.9%) | 0.361 (8.2%) | 0.638 (4.7%) |
| spacePlatforms | main | 0.114 (2.3%) | 0.518 (5.7%) | 0.111 (1.9%) | 0.074 (1.7%) | 0.811 (6.0%) |
| particleUpdate | main | 0.122 (2.5%) | 0.240 (2.7%) | 0.068 (1.2%) | 0.008 (0.2%) | 0.364 (2.7%) |
| turretTargetAcquisition | parallel | 0.077 (1.6%) | 0.225 (2.5%) | 0.066 (1.1%) | 0.063 (1.4%) | 0.318 (2.4%) |
| chartUpdate | main | 0.075 (1.5%) | 0.084 (0.9%) | 0.089 (1.5%) | 0.310 (7.0%) | 0.237 (1.8%) |
| pollutionUpdate | main | 0.075 (1.5%) | 0.100 (1.1%) | 0.055 (0.9%) | 0.226 (5.1%) | 0.171 (1.3%) |
| trains | main | 0.061 (1.2%) | 0.063 (0.7%) | 0.109 (1.9%) | 0.023 (0.5%) | 0.074 (0.5%) |
| logisticManagerUpdate | main | 0.064 (1.3%) | 0.092 (1.0%) | 0.036 (0.6%) | 0.041 (0.9%) | 0.043 (0.3%) |
| lightningUpdate | main (not confirmed) | 0.061 (1.2%) | 0.046 (0.5%) | 0.032 (0.5%) | 0.081 (1.8%) | 0.091 (0.7%) |
| constructionManagerUpdate | main | 0.027 (0.5%) | 0.014 (0.2%) | 0.021 (0.4%) | 0.018 (0.4%) | 0.024 (0.2%) |
| collectorNavMesh | main | 0.015 (0.3%) | 0.033 (0.4%) | 0.024 (0.4%) | 0.010 (0.2%) | 0.047 (0.3%) |
| tileHeatingUpdate | main | 0.007 (0.1%) | 0.011 (0.1%) | 0.018 (0.3%) | 0.017 (0.4%) | 0.018 (0.1%) |
| consistencyScraper | main | 0.012 (0.2%) | 0.015 (0.2%) | 0.009 (0.2%) | 0.007 (0.2%) | 0.023 (0.2%) |
| luaGarbageIncremental | main | 0.007 (0.1%) | 0.007 (0.1%) | 0.007 (0.1%) | 0.007 (0.2%) | 0.007 (0.1%) |
| Remainder (untimed) | main | 0.357 (7.2%) | 0.453 (5.0%) | 0.298 (5.1%) | 0.220 (5.0%) | 0.600 (4.4%) |
| **wholeUpdate** |  | 4.956 (100.0%) | 9.065 (100.0%) | 5.836 (100.0%) | 4.418 (100.0%) | 13.512 (100.0%) |

Top rows below 0.1% in every save, not shown: scriptUpdate, planetsUpdate (together at most 0.0025 ms).

#### Intel: inside entityUpdate (main thread), they add up to entityUpdate

| Row | Thread | Megabase | clux | abucnasty | 8M-ammo | 8M-prom |
|---|---|---:|---:|---:|---:|---:|
| Inserter | main | 0.895 (18.1%) | 1.786 (19.7%) | 1.013 (17.4%) | 0.640 (14.5%) | 2.169 (16.1%) |
| AssemblingMachine | main | 0.470 (9.5%) | 0.636 (7.0%) | 0.558 (9.6%) | 0.358 (8.1%) | 0.932 (6.9%) |
| Furnace | main | 0.147 (3.0%) | 0.266 (2.9%) | 0.501 (8.6%) | 0.209 (4.7%) | 0.661 (4.9%) |
| AsteroidCollector | main | 0.062 (1.3%) | 0.883 (9.7%) | 0.079 (1.4%) | 0.033 (0.8%) | 1.299 (9.6%) |
| Lab | main | 0.249 (5.0%) | 0.248 (2.7%) | 0.088 (1.5%) | 0.130 (2.9%) | 0.372 (2.8%) |
| Asteroid | main | 0.023 (0.5%) | 0.568 (6.3%) | 0.030 (0.5%) | 0.018 (0.4%) | 0.879 (6.5%) |
| AgriculturalTower | main | 0.150 (3.0%) | 0.112 (1.2%) | 0.094 (1.6%) | 0.188 (4.3%) | 0.224 (1.7%) |
| Projectile | main | 0.009 (0.2%) | 0.408 (4.5%) | 0.003 (0.1%) | 0.000 (0.0%) | 0.619 (4.6%) |
| Radar | main | 0.009 (0.2%) | 0.007 (0.1%) | 0.012 (0.2%) | 0.171 (3.9%) | 0.172 (1.3%) |
| RocketSilo | main | 0.029 (0.6%) | 0.048 (0.5%) | 0.089 (1.5%) | 0.093 (2.1%) | 0.108 (0.8%) |
| MiningDrill | main | 0.056 (1.1%) | 0.106 (1.2%) | 0.065 (1.1%) | 0.023 (0.5%) | 0.086 (0.6%) |
| SpiderVehicle | main | 0.125 (2.5%) | 0.000 (0.0%) | 0.104 (1.8%) | 0.009 (0.2%) | 0.000 (0.0%) |
| CargoPod | main | 0.039 (0.8%) | 0.085 (0.9%) | 0.011 (0.2%) | 0.017 (0.4%) | 0.181 (1.3%) |
| Turret | main | 0.014 (0.3%) | 0.130 (1.4%) | 0.013 (0.2%) | 0.006 (0.1%) | 0.190 (1.4%) |
| Thruster | main | 0.053 (1.1%) | 0.058 (0.6%) | 0.034 (0.6%) | 0.007 (0.2%) | 0.078 (0.6%) |
| FusionGenerator | main | 0.055 (1.1%) | 0.034 (0.4%) | 0.020 (0.3%) | 0.030 (0.7%) | 0.044 (0.3%) |
| RocketSiloRocket | main | 0.012 (0.2%) | 0.035 (0.4%) | 0.000 (0.0%) | 0.005 (0.1%) | 0.064 (0.5%) |
| FusionReactor | main | 0.018 (0.4%) | 0.014 (0.2%) | 0.009 (0.1%) | 0.011 (0.3%) | 0.017 (0.1%) |
| Pump | main | 0.004 (0.1%) | 0.005 (0.1%) | 0.037 (0.6%) | 0.008 (0.2%) | 0.011 (0.1%) |
| OffshorePump | main | 0.006 (0.1%) | 0.009 (0.1%) | 0.014 (0.2%) | 0.008 (0.2%) | 0.012 (0.1%) |
| Reactor | main | 0.004 (0.1%) | 0.007 (0.1%) | 0.014 (0.2%) | 0.006 (0.1%) | 0.007 (0.1%) |
| Roboport | main | 0.004 (0.1%) | 0.002 (0.0%) | 0.006 (0.1%) | 0.011 (0.2%) | 0.011 (0.1%) |
| Character | main | 0.014 (0.3%) | 0.000 (0.0%) | 0.010 (0.2%) | 0.000 (0.0%) | 0.000 (0.0%) |
| ProgrammableSpeaker | main | 0.001 (0.0%) | 0.006 (0.1%) | 0.007 (0.1%) | 0.007 (0.2%) | 0.011 (0.1%) |
| ArtilleryTurret | main | 0.006 (0.1%) | 0.004 (0.0%) | 0.002 (0.0%) | 0.000 (0.0%) | 0.000 (0.0%) |
| All other entity types | main | 0.008 (0.2%) | 0.002 (0.0%) | 0.007 (0.1%) | 0.001 (0.0%) | 0.004 (0.0%) |
| entityUpdate outside the entity types | main | 0.135 (2.7%) | 0.140 (1.5%) | 0.140 (2.4%) | 0.100 (2.3%) | 0.240 (1.8%) |
| **entityUpdate** | main | 2.598 (52.4%) | 5.599 (61.8%) | 2.958 (50.7%) | 2.091 (47.3%) | 8.392 (62.1%) |

#### Intel: overlapping or nested, NOT added above

| Row | Thread | Megabase | clux | abucnasty | 8M-ammo | 8M-prom |
|---|---|---:|---:|---:|---:|---:|
| electricNetworkUpdate | worker/nested | 0.481 (9.7%) | 0.511 (5.6%) | 0.723 (12.4%) | 0.508 (11.5%) | 0.728 (5.4%) |
| heatNetworkUpdate | worker/nested | 0.220 (4.4%) | 0.081 (0.9%) | 0.146 (2.5%) | 0.160 (3.6%) | 0.234 (1.7%) |
| fluidFlowUpdate | worker/nested | 0.165 (3.3%) | 0.182 (2.0%) | 0.353 (6.1%) | 0.201 (4.5%) | 0.316 (2.3%) |
| collectorNavMeshPathfinding | worker/nested | 0.001 (0.0%) | 0.074 (0.8%) | 0.001 (0.0%) | 0.008 (0.2%) | 0.071 (0.5%) |

### Amd: top rows, they add up to wholeUpdate

| Row | Thread | Megabase | clux | abucnasty | 8M-ammo | 8M-prom |
|---|---|---:|---:|---:|---:|---:|
| entityUpdate | main | 4.210 (55.0%) | 8.679 (61.6%) | 4.487 (51.7%) | 3.303 (49.4%) | 12.988 (62.4%) |
| transportLinesUpdate | parallel | 0.807 (10.5%) | 0.984 (7.0%) | 0.691 (8.0%) | 0.573 (8.6%) | 1.279 (6.1%) |
| electricHeatFluidCircuitUpdate | parallel | 0.634 (8.3%) | 0.717 (5.1%) | 1.043 (12.0%) | 0.721 (10.8%) | 0.960 (4.6%) |
| controlBehaviorUpdate | parallel | 0.447 (5.8%) | 0.709 (5.0%) | 1.080 (12.4%) | 0.494 (7.4%) | 1.115 (5.4%) |
| spacePlatforms | main | 0.154 (2.0%) | 0.721 (5.1%) | 0.136 (1.6%) | 0.091 (1.4%) | 1.126 (5.4%) |
| particleUpdate | main | 0.174 (2.3%) | 0.336 (2.4%) | 0.096 (1.1%) | 0.010 (0.2%) | 0.505 (2.4%) |
| turretTargetAcquisition | parallel | 0.093 (1.2%) | 0.502 (3.6%) | 0.065 (0.7%) | 0.056 (0.8%) | 0.739 (3.5%) |
| chartUpdate | main | 0.125 (1.6%) | 0.135 (1.0%) | 0.135 (1.6%) | 0.439 (6.6%) | 0.363 (1.7%) |
| pollutionUpdate | main | 0.125 (1.6%) | 0.165 (1.2%) | 0.087 (1.0%) | 0.359 (5.4%) | 0.275 (1.3%) |
| trains | main | 0.104 (1.4%) | 0.103 (0.7%) | 0.179 (2.1%) | 0.037 (0.6%) | 0.124 (0.6%) |
| logisticManagerUpdate | main | 0.113 (1.5%) | 0.170 (1.2%) | 0.060 (0.7%) | 0.061 (0.9%) | 0.068 (0.3%) |
| lightningUpdate | main (not confirmed) | 0.067 (0.9%) | 0.052 (0.4%) | 0.041 (0.5%) | 0.097 (1.4%) | 0.111 (0.5%) |
| constructionManagerUpdate | main | 0.042 (0.5%) | 0.022 (0.2%) | 0.032 (0.4%) | 0.026 (0.4%) | 0.036 (0.2%) |
| collectorNavMesh | main | 0.018 (0.2%) | 0.036 (0.3%) | 0.026 (0.3%) | 0.011 (0.2%) | 0.051 (0.2%) |
| tileHeatingUpdate | main | 0.013 (0.2%) | 0.018 (0.1%) | 0.035 (0.4%) | 0.032 (0.5%) | 0.031 (0.1%) |
| consistencyScraper | main | 0.017 (0.2%) | 0.028 (0.2%) | 0.014 (0.2%) | 0.009 (0.1%) | 0.055 (0.3%) |
| luaGarbageIncremental | main | 0.014 (0.2%) | 0.014 (0.1%) | 0.014 (0.2%) | 0.014 (0.2%) | 0.014 (0.1%) |
| Remainder (untimed) | main | 0.495 (6.5%) | 0.697 (4.9%) | 0.461 (5.3%) | 0.346 (5.2%) | 0.985 (4.7%) |
| **wholeUpdate** |  | 7.652 (100.0%) | 14.091 (100.0%) | 8.685 (100.0%) | 6.681 (100.0%) | 20.830 (100.0%) |

Top rows below 0.1% in every save, not shown: scriptUpdate, planetsUpdate (together at most 0.0028 ms).

#### Amd: inside entityUpdate (main thread), they add up to entityUpdate

| Row | Thread | Megabase | clux | abucnasty | 8M-ammo | 8M-prom |
|---|---|---:|---:|---:|---:|---:|
| Inserter | main | 1.413 (18.5%) | 2.704 (19.2%) | 1.514 (17.4%) | 1.002 (15.0%) | 3.350 (16.1%) |
| AssemblingMachine | main | 0.803 (10.5%) | 1.001 (7.1%) | 0.862 (9.9%) | 0.563 (8.4%) | 1.444 (6.9%) |
| Furnace | main | 0.249 (3.3%) | 0.357 (2.5%) | 0.703 (8.1%) | 0.330 (4.9%) | 0.909 (4.4%) |
| AsteroidCollector | main | 0.101 (1.3%) | 1.267 (9.0%) | 0.123 (1.4%) | 0.045 (0.7%) | 1.868 (9.0%) |
| Asteroid | main | 0.039 (0.5%) | 1.054 (7.5%) | 0.048 (0.6%) | 0.028 (0.4%) | 1.610 (7.7%) |
| Lab | main | 0.415 (5.4%) | 0.333 (2.4%) | 0.134 (1.5%) | 0.203 (3.0%) | 0.469 (2.3%) |
| AgriculturalTower | main | 0.231 (3.0%) | 0.169 (1.2%) | 0.145 (1.7%) | 0.275 (4.1%) | 0.336 (1.6%) |
| Projectile | main | 0.013 (0.2%) | 0.641 (4.6%) | 0.004 (0.0%) | 0.000 (0.0%) | 0.934 (4.5%) |
| Radar | main | 0.014 (0.2%) | 0.009 (0.1%) | 0.018 (0.2%) | 0.317 (4.7%) | 0.321 (1.5%) |
| RocketSilo | main | 0.053 (0.7%) | 0.084 (0.6%) | 0.163 (1.9%) | 0.156 (2.3%) | 0.182 (0.9%) |
| SpiderVehicle | main | 0.198 (2.6%) | 0.000 (0.0%) | 0.153 (1.8%) | 0.012 (0.2%) | 0.000 (0.0%) |
| MiningDrill | main | 0.074 (1.0%) | 0.150 (1.1%) | 0.089 (1.0%) | 0.030 (0.5%) | 0.108 (0.5%) |
| CargoPod | main | 0.064 (0.8%) | 0.148 (1.0%) | 0.019 (0.2%) | 0.026 (0.4%) | 0.312 (1.5%) |
| FusionGenerator | main | 0.116 (1.5%) | 0.072 (0.5%) | 0.039 (0.4%) | 0.057 (0.9%) | 0.084 (0.4%) |
| Turret | main | 0.022 (0.3%) | 0.228 (1.6%) | 0.018 (0.2%) | 0.007 (0.1%) | 0.317 (1.5%) |
| Thruster | main | 0.082 (1.1%) | 0.100 (0.7%) | 0.054 (0.6%) | 0.013 (0.2%) | 0.141 (0.7%) |
| FusionReactor | main | 0.041 (0.5%) | 0.027 (0.2%) | 0.017 (0.2%) | 0.024 (0.4%) | 0.033 (0.2%) |
| RocketSiloRocket | main | 0.020 (0.3%) | 0.064 (0.5%) | 0.000 (0.0%) | 0.007 (0.1%) | 0.116 (0.6%) |
| Pump | main | 0.007 (0.1%) | 0.011 (0.1%) | 0.080 (0.9%) | 0.013 (0.2%) | 0.019 (0.1%) |
| OffshorePump | main | 0.013 (0.2%) | 0.019 (0.1%) | 0.032 (0.4%) | 0.017 (0.3%) | 0.024 (0.1%) |
| Reactor | main | 0.006 (0.1%) | 0.014 (0.1%) | 0.027 (0.3%) | 0.011 (0.2%) | 0.013 (0.1%) |
| Roboport | main | 0.007 (0.1%) | 0.003 (0.0%) | 0.009 (0.1%) | 0.017 (0.3%) | 0.019 (0.1%) |
| ProgrammableSpeaker | main | 0.001 (0.0%) | 0.011 (0.1%) | 0.011 (0.1%) | 0.010 (0.2%) | 0.019 (0.1%) |
| Character | main | 0.022 (0.3%) | 0.000 (0.0%) | 0.014 (0.2%) | 0.000 (0.0%) | 0.000 (0.0%) |
| ArtilleryTurret | main | 0.009 (0.1%) | 0.006 (0.0%) | 0.002 (0.0%) | 0.000 (0.0%) | 0.000 (0.0%) |
| All other entity types | main | 0.013 (0.2%) | 0.004 (0.0%) | 0.010 (0.1%) | 0.001 (0.0%) | 0.007 (0.0%) |
| entityUpdate outside the entity types | main | 0.184 (2.4%) | 0.205 (1.5%) | 0.199 (2.3%) | 0.136 (2.0%) | 0.354 (1.7%) |
| **entityUpdate** | main | 4.210 (55.0%) | 8.679 (61.6%) | 4.487 (51.7%) | 3.303 (49.4%) | 12.988 (62.4%) |

#### Amd: overlapping or nested, NOT added above

| Row | Thread | Megabase | clux | abucnasty | 8M-ammo | 8M-prom |
|---|---|---:|---:|---:|---:|---:|
| electricNetworkUpdate | worker/nested | 0.617 (8.1%) | 0.693 (4.9%) | 1.022 (11.8%) | 0.703 (10.5%) | 0.932 (4.5%) |
| heatNetworkUpdate | worker/nested | 0.354 (4.6%) | 0.114 (0.8%) | 0.290 (3.3%) | 0.312 (4.7%) | 0.300 (1.4%) |
| fluidFlowUpdate | worker/nested | 0.289 (3.8%) | 0.340 (2.4%) | 0.581 (6.7%) | 0.369 (5.5%) | 0.479 (2.3%) |
| collectorNavMeshPathfinding | worker/nested | 0.001 (0.0%) | 0.079 (0.6%) | 0.001 (0.0%) | 0.008 (0.1%) | 0.075 (0.4%) |
| commander | worker/nested | 0.007 (0.1%) | 0.008 (0.1%) | 0.007 (0.1%) | 0.008 (0.1%) | 0.011 (0.1%) |

### Top functions inside the largest categories (sampled estimates)

perf `cycles:u` on the laptop (Ryzen 7 5800H), 600 ticks, percent of the main thread's user samples. These are estimates and not exact times, and waiting for workers is not in them. The percentages do not match the server tables one to one.

**Megabase**

- Inserter: 25.1%. `fa_eol_inserter_win_2hop` 4.3, `isk_skip` 3.5, `Inserter::update` 3.5, `ItemStack::transferReal` 1.1, `Inserter::postTransferHook` 0.7
- Assembling machine: 13.2%. `fa_eol_assembler_d2` 3.2, `cstep_live` 1.6, `ProductionHelper::canGiveProducts` 1.0, `CraftingMachine::craftWithCurrentRecipe` 0.6, `ProductionHelper::giveProducts` 0.6
- Asteroid collector: 1.6%. `AsteroidCollector::update` 1.4
- Asteroid: 0.7%. `fa_eol_asteroid_d2` 0.2, `Asteroid::update` 0.1, `Entity::release` 0.1
- Space platforms: 2.3%. `Inventory::sumCounts` 1.2, `SpacePlatform::update` 0.6
- Outside all timers: OrbitalLogistics: 3.0%. `Inventory::sumCounts` 1.7, `OrbitalLogistics::update` 0.6, `FlatMap` 0.2, `SpacePlatformRequestsCache::getUsedSlotCount` 0.1
- Outside all timers: FlowStatistics: 2.8%. `FlowStatistics` 0.9, `__gnu_cxx::__normal_iterator` 0.7, `std::pair` 0.7, `float& CircularBuffer` 0.6

**clux**

- Inserter: 24.5%. `Inserter::update` 5.4, `fa_eol_inserter_win_2hop` 3.5, `isk_skip` 1.3, `ItemStack::transferReal` 1.1, `Inserter::moveHandTo` 0.7
- Assembling machine: 8.3%. `fa_eol_assembler_d2` 1.4, `cstep_live` 0.8, `AssemblingMachine::giveProducts` 0.6, `CraftingMachine::craftWithCurrentRecipe` 0.5, `ProductionHelper::canTakeIngredients` 0.5
- Asteroid collector: 9.8%. `AsteroidCollector::update` 4.0, `AsteroidCollectorArm::setAsteroidChunkTarget` 0.9, `Math::atan2` 0.7, `ProspectiveAsteroidChunkIterator::moveToValid` 0.7, `fa_acn_eval` 0.4
- Asteroid: 8.3%. `fa_eol_asteroid_d2` 2.7, `Entity::release` 1.9, `Surface::addEntityWithoutSetup` 1.1, `Entity::changePositionWithoutCollisionCheck` 0.7, `void Notifiable::dispatch` 0.6
- Space platforms: 5.8%. `SpacePlatform::update` 4.9, `AsteroidCollector::addProspectiveChunk` 0.2, `void std::vector` 0.1
- Outside all timers: OrbitalLogistics: 2.5%. `OrbitalLogistics::update` 0.9, `Inventory::sumCounts` 0.7, `FlatMap` 0.4, `OrbitalLogistics::canLaunchMixedRocket` 0.2
- Outside all timers: FlowStatistics: 2.7%. `__gnu_cxx::__normal_iterator` 1.0, `FlowStatistics` 0.7, `std::pair` 0.7, `float& CircularBuffer` 0.3

**abucnasty**

- Inserter: 25.4%. `Inserter::update` 4.3, `fa_eol_inserter_win_2hop` 4.2, `isk_skip` 2.4, `ItemStack::transferReal` 0.8, `Inserter::matchesFilter` 0.8
- Assembling machine: 13.6%. `fa_eol_assembler_d2` 3.5, `cstep_live` 1.5, `CraftingMachine::craftWithCurrentRecipe` 1.4, `ProductionHelper::canGiveProducts` 1.2, `CraftingMachine::hasProductOverload` 1.0
- Asteroid collector: 1.5%. `AsteroidCollector::update` 1.3
- Asteroid: 0.6%. `fa_eol_asteroid_d2` 0.2, `Asteroid::update` 0.2, `Entity::changePositionWithoutCollisionCheck` 0.1
- Space platforms: 1.6%. `Inventory::sumCounts` 0.6, `SpacePlatform::update` 0.4, `FlatMap` 0.2
- Outside all timers: OrbitalLogistics: 2.6%. `OrbitalLogistics::update` 1.5, `Inventory::sumCounts` 0.4, `OrbitalLogistics::canLaunchMixedRocket` 0.2, `FlatMap` 0.1
- Outside all timers: FlowStatistics: 3.0%. `FlowStatistics` 1.1, `__gnu_cxx::__normal_iterator` 0.8, `float& CircularBuffer` 0.5, `std::pair` 0.5

**8M-ammo**

- Inserter: 20.4%. `Inserter::update` 4.5, `fa_eol_inserter_win_2hop` 3.5, `ItemStack::transferReal` 1.0, `Inserter::moveHandTo` 0.8, `TransportLine::tryToInsert` 0.5
- Assembling machine: 10.7%. `fa_eol_assembler_d2` 3.4, `cstep_live` 1.2, `CraftingMachine::craftWithCurrentRecipe` 1.0, `ProductionHelper::canTakeIngredients` 0.5, `AssemblingMachine::giveProducts` 0.4
- Asteroid collector: 0.3%. `AsteroidCollector::update` 0.1
- Asteroid: 0.5%. `fa_eol_asteroid_d2` 0.2, `Asteroid::update` 0.1
- Space platforms: 2.0%. `Inventory::sumCounts` 0.8, `SpacePlatform::update` 0.4, `AsteroidCollectorNavMesh::update` 0.2
- Outside all timers: OrbitalLogistics: 2.0%. `Inventory::sumCounts` 0.8, `OrbitalLogistics::update` 0.7, `SpacePlatformRequestsCache::getUsedSlotCount` 0.2, `OrbitalLogistics::canLaunchMixedRocket` 0.2
- Outside all timers: FlowStatistics: 3.1%. `__gnu_cxx::__normal_iterator` 0.9, `FlowStatistics` 0.9, `float& CircularBuffer` 0.7, `std::pair` 0.7

**8M-prom**

- Inserter: 20.5%. `Inserter::update` 3.6, `fa_eol_inserter_win_2hop` 3.3, `ItemStack::transferReal` 1.2, `isk_skip` 0.8, `Inserter::moveHandTo` 0.7
- Assembling machine: 8.3%. `fa_eol_assembler_d2` 1.4, `cstep_live` 0.8, `ProductionHelper::canTakeIngredients` 0.6, `AssemblingMachine::giveProducts` 0.6, `CraftingMachine::craftWithCurrentRecipe` 0.5
- Asteroid collector: 9.2%. `AsteroidCollector::update` 3.8, `AsteroidCollectorArm::setAsteroidChunkTarget` 0.9, `Math::atan2` 0.6, `ProspectiveAsteroidChunkIterator::moveToValid` 0.6, `arena_alloc_aligned` 0.4
- Asteroid: 8.2%. `fa_eol_asteroid_d2` 2.8, `Entity::release` 1.8, `Surface::addEntityWithoutSetup` 1.2, `void Notifiable::dispatch` 0.8, `Entity::changePositionWithoutCollisionCheck` 0.6
- Space platforms: 6.4%. `SpacePlatform::update` 5.3, `Inventory::sumCounts` 0.3, `AsteroidCollector::addProspectiveChunk` 0.2
- Outside all timers: OrbitalLogistics: 3.3%. `Inventory::sumCounts` 2.0, `OrbitalLogistics::update` 0.9, `OrbitalLogistics::canLaunchMixedRocket` 0.1
- Outside all timers: FlowStatistics: 2.1%. `__gnu_cxx::__normal_iterator` 0.7, `FlowStatistics` 0.6, `std::pair` 0.5, `float& CircularBuffer` 0.4

### What is large enough for +10% UPS

+10% UPS needs 9.1% of wall time removed. Rows with at least 9.1% of `wholeUpdate`:

- intel, entityUpdate: Megabase 52.4%, clux 61.8%, abucnasty 50.7%, 8M-ammo 47.3%, 8M-prom 62.1%
- intel, transportLinesUpdate: Megabase 9.6%
- intel, electricHeatFluidCircuitUpdate: Megabase 9.9%, abucnasty 12.6%, 8M-ammo 11.7%
- intel, controlBehaviorUpdate: abucnasty 12.9%
- intel, Inserter: Megabase 18.1%, clux 19.7%, abucnasty 17.4%, 8M-ammo 14.5%, 8M-prom 16.1%
- intel, AssemblingMachine: Megabase 9.5%, abucnasty 9.6%
- intel, AsteroidCollector: clux 9.7%, 8M-prom 9.6%
- intel, electricNetworkUpdate: Megabase 9.7%, abucnasty 12.4%, 8M-ammo 11.5%
- amd, entityUpdate: Megabase 55.0%, clux 61.6%, abucnasty 51.7%, 8M-ammo 49.4%, 8M-prom 62.4%
- amd, transportLinesUpdate: Megabase 10.5%
- amd, electricHeatFluidCircuitUpdate: abucnasty 12.0%, 8M-ammo 10.8%
- amd, controlBehaviorUpdate: abucnasty 12.4%
- amd, Inserter: Megabase 18.5%, clux 19.2%, abucnasty 17.4%, 8M-ammo 15.0%, 8M-prom 16.1%
- amd, AssemblingMachine: Megabase 10.5%, abucnasty 9.9%
- amd, electricNetworkUpdate: abucnasty 11.8%, 8M-ammo 10.5%

- **Verdict: BUDGET.** Entity updates take 47 to 62% of the tick. The Inserter is the only entity type above 9.1% on all 5 saves.

## Exp 57 — Study: Is There a Single +10%? (Laptop, No Code Change)

+10% UPS needs 9.1% of the tick removed (Exp 56). Measured on the laptop (Ryzen 7 5800H) with `FA_ALL_OPT=1`. Values in the order `Megabase_600` / `clux` / `abucnasty` / `8M-ammo` / `8M-prom`. Ceilings assume that the work vanishes at no cost.

| Candidate | Ceiling UPS | Verdict |
|---|---|---|
| Whole surfaces on several threads | +17 / +46 / +33 / +17 / +47% with one helper | **Rejected.** Tried as `heretic`, no threaded run ever finished and the owner reports a slow join. Would not be vanilla-exact |
| Inserters, skip calls which change nothing | +2.0 / +4.1 / +2.8 / +2.6 / +1.8% | Too small for +10% |
| Inserters, also skip the arm swings (estimate) | +5.0 / +7.5 / +5.5 / +5.1 / +4.5% | Too small for +10%, energy still has to be charged every tick |
| Electric, heat and fluid, electric task split perfectly | +3.5 / +2.5 / +1.8 / +3.7 / +2.2% | Realistic about 0, see below |

**Inserters.** Share of the call time of `Inserter::update` by state, 280 ticks:

| State | `Megabase_600` | `clux` | `abucnasty` | `8M-ammo` | `8M-prom` |
|---|---:|---:|---:|---:|---:|
| Arm to drop | 4.0 | 3.5 | 3.6 | 4.2 | 4.3 |
| Drop | 21.1 | 16.0 | 15.6 | 17.2 | 21.0 |
| Blocked at drop | 1.5 | 1.3 | 2.0 | 2.3 | 1.7 |
| Arm to pickup | 7.2 | 8.2 | 7.5 | 8.8 | 8.7 |
| Waiting, belt | 3.5 | 20.1 | 12.3 | 15.7 | 10.6 |
| Waiting, inventory | 18.8 | 5.5 | 10.4 | 8.0 | 6.2 |
| Pickup, belt | 25.7 | 23.3 | 18.7 | 28.1 | 19.0 |
| Pickup, inventory | 18.1 | 22.1 | 29.8 | 15.7 | 28.5 |
| Calls which change nothing and stay awake | 11.0 | 19.9 | 15.4 | 17.8 | 10.8 |

**Electric, heat, fluid and circuit networks.** Every task of the 16 workers timed from the inside, ms per tick:

| | `Megabase_600` | `clux` | `abucnasty` | `8M-ammo` | `8M-prom` |
|---|---:|---:|---:|---:|---:|
| Main thread waits | 0.662 | 0.765 | 1.359 | 0.995 | 1.204 |
| Longest task, the electric network update | 0.644 | 0.745 | 1.337 | 0.974 | 1.180 |
| First worker starts after | 0.009 | 0.011 | 0.011 | 0.010 | 0.011 |
| From the last task's end to the return | 0.008 | 0.009 | 0.009 | 0.009 | 0.012 |

- About 97% of the wait is one task, 1.5 to 3% is waking and joining threads. So this is imbalance, not join cost.
- `FA_EN_WINDOW=1` already gives half of the large sums to a helper. Tick in ms with no / one / two / three helpers, one run each: `Megabase_600` 10.11 / 9.50 / 9.64 / 9.78, `abucnasty` 10.80 / 10.66 / 11.01 / 11.68. **Laptop only and one run each. The server screen confirms it for two helpers (Exp 62).**
- A vanilla-exact sum keeps its order, so one source group cannot be cut in two.
- Belts keep 11 to 16 threads busy and circuits 9 to 13. Nothing to gain from more threads there.

**Verdict: no single +10% among these.** The study led to `FA_CB_PREP`, serial work in front of the circuit workers.

## Exp 58 — `FA_CB_PREP=1`, Order Woken Control Behaviors With a Bitmap (5 Saves)

Before the circuit workers start, `FA_CB_SKIP=3` sorts and merges the behaviors to visit on the main thread. `FA_CB_PREP=1` (`2bd5204`) builds the same list from a bitmap. Needs `FA_CB_SKIP=3`, off by default.

- **Laptop, preparation in ms per tick, off / on:** `Megabase_600` 0.156 / 0.117, `clux` 0.204 / 0.133, `abucnasty` 0.391 / 0.285, `8M-ammo` 0.190 / 0.139, `8M-prom` 0.319 / 0.224.
- **Stage A, shadow (`20270101T104852Z-4051d2becfdd`, 1×500, both servers):** 10/10 with `fallback=0 mismatch=0`, checksums match.
- **Stage B (`20270101T105154Z-f1b759cf0640`, 4×1500, `FA_STATS=0`), on top of `FA_ALL_OPT=1`:** 80/80 complete, checksums **vanilla-exact**.

| Server | Save | `opt` (CV%) | `opt_prep` (Δ% / CV%) |
|---|---|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 202.13 (`0.04%`) | 203.00 (`+0.43%` / `0.12%`) |
| Intel | `clux-5M-prom-106` | 110.19 (`0.22%`) | 111.11 (`+0.83%` / `0.05%`) |
| Intel | `dmb_abucnasty` | 171.16 (`0.15%`) | 173.44 (`+1.33%` / `0.06%`) |
| Intel | `mrx8024-8M-ammo` | 226.27 (`0.08%`) | 227.80 (`+0.68%` / `0.13%`) |
| Intel | `mrx8024-8M-prom` | 74.00 (`0.01%`) | 74.39 (`+0.54%` / `0.04%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+0.76%`** |
| AMD | `Megabase_600_Nauvis_done` | 130.38 (`0.40%`) | 131.39 (`+0.77%` / `0.27%`) |
| AMD | `clux-5M-prom-106` | 70.94 (`0.26%`) | 71.41 (`+0.67%` / `0.13%`) |
| AMD | `dmb_abucnasty` | 115.43 (`1.28%`) | 117.83 (`+2.08%` / `0.25%`) |
| AMD | `mrx8024-8M-ammo` | 149.53 (`0.30%`) | 150.15 (`+0.41%` / `0.17%`) |
| AMD | `mrx8024-8M-prom` | 47.96 (`0.42%`) | 48.14 (`+0.38%` / `0.32%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+0.86%`** |

- **Verdict: keep.** Positive on all 10 server and save pairs. The AMD `abucnasty` baseline is noisy, and the AMD gains on `8M-ammo` and `8M-prom` are about as large as the noise. Intel is clear on every save.

## Exp 59 — `FA_HUB_COUNTS=1`, Platform Hub Totals From the Requester (5 Saves)

Wait conditions and orbital logistics count all slots of a platform hub to get its item totals, up to 11,381 slots per call on `Megabase_600`. The requester of the hub keeps the same totals. `FA_HUB_COUNTS=1` (`6914a5b`) takes them from there. Off by default.

- **Ceiling on the laptop (600 ticks, time of the native calls minus the replacement):** 2.6 / 0.9 / 0.9 / 1.2 / 1.7% of the tick on `Megabase_600` / `clux` / `abucnasty` / `8M-ammo` / `8M-prom`.
- **Stage A, shadow (`20270101T111848Z-9f2ab5927bdf`, 1×500, both servers):** 83,311 totals compared per server, 0 mismatches, checksums match.
- **Stage B (`20270101T112148Z-bdd5153736ea`, 4×1500, `FA_STATS=0`), on top of `FA_ALL_OPT=1`:** 120/120 complete, checksums **vanilla-exact**.

| Server | Save | `opt` (CV%) | `opt_hub` (Δ% / CV%) | `opt_hub_prep`, with `FA_CB_PREP=1` (Δ% / CV%) |
|---|---|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 202.53 (`0.54%`) | 212.10 (`+4.72%` / `0.54%`) | 213.98 (`+5.65%` / `0.26%`) |
| Intel | `clux-5M-prom-106` | 110.29 (`0.09%`) | 111.47 (`+1.07%` / `0.13%`) | 112.22 (`+1.75%` / `0.05%`) |
| Intel | `dmb_abucnasty` | 171.51 (`0.07%`) | 173.90 (`+1.39%` / `0.13%`) | 176.53 (`+2.92%` / `0.11%`) |
| Intel | `mrx8024-8M-ammo` | 226.44 (`0.10%`) | 229.68 (`+1.43%` / `0.08%`) | 231.21 (`+2.11%` / `0.03%`) |
| Intel | `mrx8024-8M-prom` | 73.96 (`0.09%`) | 75.11 (`+1.55%` / `0.07%`) | 75.56 (`+2.16%` / `0.07%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+2.02%`** | **`+2.91%`** |
| AMD | `Megabase_600_Nauvis_done` | 130.20 (`0.64%`) | 136.58 (`+4.90%` / `0.72%`) | 136.77 (`+5.04%` / `1.71%`) |
| AMD | `clux-5M-prom-106` | 71.05 (`0.23%`) | 71.70 (`+0.92%` / `0.51%`) | 71.97 (`+1.29%` / `0.20%`) |
| AMD | `dmb_abucnasty` | 114.66 (`1.63%`) | 118.45 (`+3.31%` / `0.77%`) | 119.81 (`+4.50%` / `1.08%`) |
| AMD | `mrx8024-8M-ammo` | 150.22 (`0.48%`) | 153.05 (`+1.88%` / `0.55%`) | 153.75 (`+2.35%` / `0.24%`) |
| AMD | `mrx8024-8M-prom` | 47.83 (`0.17%`) | 48.48 (`+1.36%` / `0.29%`) | 48.62 (`+1.64%` / `0.27%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+2.46%`** | **`+2.95%`** |

- **More than the ceiling.** The gain is larger than the time of the calls on the laptop. A walk reads up to 273 KB and probably pushes other data out of the cache, which the time of the call does not show. This was not measured.
- **Later change:** `61b2393` leaves hubs without the flag `not-deconstructable` to the native walk, which only a mod can cause. Checked on the laptop in shadow mode (300 ticks, 43,678 totals on 5 saves, 0 mismatches), not benchmarked again.
- **Verdict: keep.** Faster on all 10 server and save pairs.

## Exp 60 — `FA_TL_PACK`, Packing Belt Item Buffers at Load (Not Built)

Idea from Astra: place the item buffers of the belt lines next to each other in the order the lines are updated. Judged by its ceiling on the laptop, no UPS run.

- **Where belts wait** (share of the belt samples, user cycles, all threads, `Megabase_600` / `clux` / `abucnasty` / `8M-ammo` / `8M-prom`):
  - 16.5 / 19.6 / 15.8 / 16.8 / 14.7%: one load in `TransportLine::update`, the first read of the next belt line.
  - 11.5 / 13.9 / 10.7 / 13.0 / 12.0%: one load in the constructor of `ItemOnTransportLine`, the first read of an item which moves to the next line. This is the only large one which reads an item buffer.
- **Ceiling:** the belt phase is 6.1 to 10.5% of the tick on the servers (Exp 56). If all waiting for items vanished, that is 0.7 to 1.2% of the tick.
- **Packing cannot reach it.** A buffer is a ring, and a tick reads only the entries at its front and back. Read from the memory of a running game:

| Save | Active lines | Cache lines for their front items | 4K / 2M pages for them | Median buffer | Buffers of at most 64 bytes |
|---|---:|---:|---:|---:|---:|
| `Megabase_600` | 707 | 679 | 479 / 45 | 1,280 B | 0.6% |
| `clux` | 22,917 | 22,702 | 13,323 / 132 | 2,560 B | 0.3% |
| `abucnasty` | 4,392 | 4,333 | 2,374 / 79 | 640 B | 0.8% |
| `8M-ammo` | 6,334 | 6,276 | 4,056 / 152 | 2,560 B | 1.0% |
| `8M-prom` | 15,058 | 14,864 | 9,093 / 196 | 2,560 B | 0.3% |

  - Almost every front item has its own cache line, and with buffers of this size that stays so in any order.
  - At most 196 huge pages hold all front items, so the address cache (TLB) is no limit either.
- The counts are one moment per save, and the game may have been in the middle of a belt update. They show the layout, not the number of active lines per tick.
- The larger load reads the line objects. Other objects point to them, so they cannot be moved. A prefetch for them was tried in Exp 2 and was not faster.
- **Not covered:** placing connected line objects next to each other while the save loads. That would aim at the larger load.
- **Verdict: packing of item buffers rejected** before building.

## Exp 61 — `FA_EOL_PACK` and `FA_EOL_BLOCK`: Inventory Packing After the Sort, Two More Sort Keys (5 Saves)

Two ideas from Astra. `FA_REPACK` copies the inventory buffers into the order of the entity lists, but runs once per surface **before** the first `FA_EOL_SORT`. So after the sort, the buffers are in the old order.

- **`FA_EOL_PACK`:** run the repack after the first sort. Scratch build, with address order (`FA_EOL_SORT=2`) and position order (`7`).
- **`FA_EOL_BLOCK`:** two more keys on top of mode 7. "recipe" sorts assemblers and furnaces by chunk, recipe, quality and unit number. "target" sorts inserters by chunk and tile of their pickup and drop target.
- None of this is in `FA_ALL_OPT=1`, as sorting changes the order of updates and is not vanilla-exact.

Session `20270101T120110Z-e7c3dd2c1cc2`, 2×1500, `FA_STATS=0`, `--allow-checksum-mismatch`, 140/140 complete. Cells: UPS (Δ% / CV%), the first column UPS (CV%).

| Server | Save | `opt` | Address (2) | Address, packed after | Position (7) | Position, packed after | Recipe key | Target key |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| Intel | `Megabase_600` | 202.08 (`0.04%`) | 205.01 (`+1.45%` / `0.18%`) | 205.35 (`+1.62%` / `0.12%`) | 203.92 (`+0.91%` / `0.19%`) | 204.64 (`+1.27%` / `0.18%`) | 202.84 (`+0.38%` / `0.18%`) | 204.78 (`+1.34%` / `0.15%`) |
| Intel | `clux` | 110.09 (`0.01%`) | 111.79 (`+1.54%` / `0.07%`) | 111.76 (`+1.52%` / `0.04%`) | 111.24 (`+1.05%` / `0.11%`) | 111.28 (`+1.08%` / `0.08%`) | 110.95 (`+0.78%` / `0.13%`) | 111.18 (`+0.99%` / `0.05%`) |
| Intel | `abucnasty` | 171.22 (`0.02%`) | 175.33 (`+2.40%` / `0.17%`) | 175.22 (`+2.33%` / `0.19%`) | 174.24 (`+1.76%` / `0.06%`) | 174.30 (`+1.80%` / `0.06%`) | 172.89 (`+0.97%` / `0.08%`) | 174.16 (`+1.71%` / `0.10%`) |
| Intel | `8M-ammo` | 226.34 (`0.04%`) | 229.89 (`+1.57%` / `0.06%`) | 229.64 (`+1.46%` / `0.00%`) | 228.22 (`+0.83%` / `0.03%`) | 228.13 (`+0.79%` / `0.03%`) | 226.24 (`-0.04%` / `0.13%`) | 228.09 (`+0.77%` / `0.07%`) |
| Intel | `8M-prom` | 73.91 (`0.11%`) | 75.15 (`+1.67%` / `0.03%`) | 75.10 (`+1.60%` / `0.09%`) | 74.47 (`+0.76%` / `0.41%`) | 74.70 (`+1.06%` / `0.10%`) | 74.51 (`+0.81%` / `0.01%`) | 74.67 (`+1.02%` / `0.16%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+1.72%`** | **`+1.71%`** | **`+1.06%`** | **`+1.20%`** | **`+0.58%`** | **`+1.17%`** |
| AMD | `Megabase_600` | 130.75 (`0.17%`) | 133.83 (`+2.36%` / `0.27%`) | 134.07 (`+2.54%` / `0.43%`) | 132.61 (`+1.42%` / `0.18%`) | 132.44 (`+1.30%` / `0.98%`) | 131.87 (`+0.86%` / `0.53%`) | 131.82 (`+0.82%` / `0.08%`) |
| AMD | `clux` | 70.93 (`0.28%`) | 72.25 (`+1.87%` / `0.03%`) | 72.14 (`+1.71%` / `0.38%`) | 71.37 (`+0.63%` / `0.21%`) | 71.47 (`+0.77%` / `0.01%`) | 71.32 (`+0.55%` / `0.22%`) | 71.07 (`+0.20%` / `0.15%`) |
| AMD | `abucnasty` | 116.37 (`1.17%`) | 119.45 (`+2.65%` / `0.05%`) | 120.19 (`+3.28%` / `0.62%`) | 116.91 (`+0.47%` / `1.61%`) | 118.12 (`+1.51%` / `0.14%`) | 116.56 (`+0.16%` / `0.40%`) | 118.55 (`+1.87%` / `0.07%`) |
| AMD | `8M-ammo` | 149.38 (`0.35%`) | 151.18 (`+1.21%` / `0.81%`) | 151.99 (`+1.75%` / `0.60%`) | 150.40 (`+0.68%` / `0.53%`) | 150.78 (`+0.94%` / `0.46%`) | 150.23 (`+0.57%` / `0.29%`) | 149.58 (`+0.14%` / `0.46%`) |
| AMD | `8M-prom` | 47.86 (`0.15%`) | 48.47 (`+1.27%` / `0.01%`) | 48.66 (`+1.67%` / `0.53%`) | 48.22 (`+0.76%` / `0.09%`) | 47.97 (`+0.23%` / `0.11%`) | 48.06 (`+0.42%` / `0.46%`) | 48.14 (`+0.58%` / `0.42%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+1.87%`** | **`+2.19%`** | **`+0.79%`** | **`+0.95%`** | **`+0.51%`** | **`+0.72%`** |

- **Packing after the sort:** address order Intel -0.01, AMD +0.32 points. Position order Intel +0.14, AMD +0.16 points. Far below 1%, and partly noise.
- **Recipe key:** slower than mode 7 on both servers. **Target key:** Intel +0.11, AMD -0.07 points against mode 7. No gain.
- **Determinism:** `opt` is vanilla-exact on all saves. Position order, recipe and target key give one checksum per save in all 4 runs on both servers. Packing after the sort does not change the checksum of mode 7. **Address order does not repeat:** `clux`, `8M-ammo` and `8M-prom` gave 2 to 4 different checksums in 4 runs.
- **Not covered:** only inventory buffers were moved, no entities or energy sources. Sorting entities in the order in which they were loaded, which is also part of the idea, is a separate test.
- **Probable reason, not measured:** the repack moves 29,000 to 71,000 empty buffers per save and leaves 2,400 to 8,300 with contents where they are. The loops also prefetch the next entities already (`FA_EOL_OPT`, `FA_EOL_WIN`).
- **`FA_EOL_SCOUT` not built here.** The idea is a helper thread which prepares sorted lists, so that the order stays fresh between sorts. The older helper thread `FA_SCOUT` cost 1.7 to 2.6% UPS on Intel (Exp 8).
- **Verdict: packing of inventory buffers after the sort and both new keys rejected.**

## Exp 62 — Server Retest of Two Laptop Rejections: `FA_EOL_AST` and More Electric Helpers (5 Saves)

Both were rejected on laptop UPS alone (Exp 51, Exp 57), where differences below about 3% mean little.

- **`FA_EOL_AST=1`:** prefetch the chunk links of the next asteroids. Scratch build, not in the repo.
- **`FA_EN_WINDOW=4`:** two helpers for the large sums of the electric network in place of one.

Session `20270101T124641Z-9af62a976706`, 2×1500, `FA_STATS=0`, on top of `FA_ALL_OPT=1`, 60/60 complete, checksums **vanilla-exact**. Cells: UPS (Δ% / CV%), the first column UPS (CV%).

| Server | Save | `opt` | Asteroid prefetch | Two electric helpers |
|---|---|---:|---:|---:|
| Intel | `Megabase_600` | 201.83 (`0.06%`) | 201.92 (`+0.04%` / `0.04%`) | 202.60 (`+0.38%` / `0.15%`) |
| Intel | `clux` | 110.28 (`0.12%`) | 110.01 (`-0.25%` / `0.10%`) | 109.66 (`-0.56%` / `0.05%`) |
| Intel | `abucnasty` | 171.10 (`0.10%`) | 171.02 (`-0.05%` / `0.15%`) | 169.41 (`-0.99%` / `0.08%`) |
| Intel | `8M-ammo` | 226.54 (`0.01%`) | 226.12 (`-0.18%` / `0.06%`) | 222.91 (`-1.60%` / `0.02%`) |
| Intel | `8M-prom` | 73.97 (`0.01%`) | 73.84 (`-0.18%` / `0.14%`) | 73.55 (`-0.57%` / `0.00%`) |
| **Intel** | **Geomean (5 saves)** | — | **`-0.12%`** | **`-0.67%`** |
| AMD | `Megabase_600` | 131.45 (`0.50%`) | 130.45 (`-0.76%` / `0.08%`) | 130.57 (`-0.67%` / `0.09%`) |
| AMD | `clux` | 70.90 (`0.65%`) | 71.14 (`+0.34%` / `0.52%`) | 71.00 (`+0.14%` / `0.37%`) |
| AMD | `abucnasty` | 116.25 (`0.19%`) | 115.67 (`-0.50%` / `1.50%`) | 114.67 (`-1.36%` / `2.03%`) |
| AMD | `8M-ammo` | 149.99 (`0.16%`) | 150.36 (`+0.24%` / `0.09%`) | 148.71 (`-0.86%` / `0.63%`) |
| AMD | `8M-prom` | 48.01 (`0.40%`) | 47.95 (`-0.13%` / `0.09%`) | 47.92 (`-0.20%` / `0.58%`) |
| **AMD** | **Geomean (5 saves)** | — | **`-0.16%`** | **`-0.59%`** |

- **Verdict: both stay rejected.** The asteroid prefetch is neutral on `clux` and `8M-prom`, the saves with many asteroids. A second helper is slower on both servers, most on `8M-ammo` and `abucnasty`.

## Exp 63 — `FA_EOL_SORT=10`, Sorting Entities in Load Order (5 Saves)

The second half of `FA_EOL_PACK` from Astra: a fixed rank for every entity, given while the save loads. Address order is the fastest sort but differs from run to run (Exp 61). Entities are loaded one after the other, so the load order is close to the address order and always the same.

**Scratch version** (`20270101T134058Z-ee83dcb4af04`, 2×1500, `FA_STATS=0`, 80/80 complete). Cells: UPS (Δ% / CV%), the first column UPS (CV%).

| Server | Save | `opt` | Address (2) | Position (7) | Load order |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600` | 202.13 (`0.06%`) | 204.94 (`+1.39%` / `0.12%`) | 204.54 (`+1.19%` / `0.04%`) | 204.75 (`+1.30%` / `0.01%`) |
| Intel | `clux` | 110.35 (`0.02%`) | 111.97 (`+1.47%` / `0.13%`) | 111.34 (`+0.90%` / `0.04%`) | 111.52 (`+1.06%` / `0.09%`) |
| Intel | `abucnasty` | 171.42 (`0.21%`) | 175.90 (`+2.61%` / `0.14%`) | 174.72 (`+1.93%` / `0.14%`) | 175.46 (`+2.35%` / `0.04%`) |
| Intel | `8M-ammo` | 226.62 (`0.07%`) | 230.14 (`+1.55%` / `0.09%`) | 228.62 (`+0.89%` / `0.02%`) | 230.04 (`+1.51%` / `0.20%`) |
| Intel | `8M-prom` | 74.07 (`0.05%`) | 75.22 (`+1.56%` / `0.06%`) | 74.86 (`+1.08%` / `0.03%`) | 75.13 (`+1.43%` / `0.04%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+1.72%`** | **`+1.20%`** | **`+1.53%`** |
| AMD | `Megabase_600` | 128.93 (`0.72%`) | 132.78 (`+2.99%` / `1.21%`) | 132.14 (`+2.49%` / `0.90%`) | 134.28 (`+4.15%` / `0.94%`) |
| AMD | `clux` | 71.24 (`0.04%`) | 71.96 (`+1.02%` / `0.59%`) | 71.36 (`+0.17%` / `0.07%`) | 71.68 (`+0.63%` / `0.07%`) |
| AMD | `abucnasty` | 114.66 (`0.54%`) | 119.11 (`+3.88%` / `0.17%`) | 116.08 (`+1.24%` / `2.69%`) | 119.56 (`+4.27%` / `0.55%`) |
| AMD | `8M-ammo` | 150.01 (`0.65%`) | 152.56 (`+1.70%` / `0.14%`) | 150.05 (`+0.03%` / `0.00%`) | 147.40 (`-1.74%` / `4.07%`) |
| AMD | `8M-prom` | 47.89 (`0.29%`) | 48.67 (`+1.62%` / `0.38%`) | 48.23 (`+0.70%` / `0.18%`) | 48.41 (`+1.09%` / `0.58%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+2.24%`** | **`+0.92%`** | **`+1.65%`** |

- **Checksums:** `opt` is vanilla-exact. Position and load order give one checksum per save in all 4 runs on both servers. Address order differs on `clux`, `8M-ammo` and `8M-prom`.
- **Repeat of two noisy saves on AMD** (`20270101T140837Z-42de1f3c35fe`, 2×1500): load order `+1.11%` on `8M-ammo` (CV `0.07%`, in place of `-1.74%` with CV `4.07%`) and `+2.27%` on `abucnasty` (CV `0.32%`).
- **An earlier session** (`20270101T130658Z-cf99cf83cde4`) showed Intel `-0.29%`, AMD `+0.92%` for load order. That version built a table of up to 13.7 million entries in the first tick, about 250 ms on the laptop. It says nothing about the order itself.

**Committed version** (`af2bf89`), which ranks only the five sorted types: `20270101T144705Z-ef9852dbefa1`, 2×1500, `FA_STATS=0`, 80/80 complete.

| Server | Save | `opt` | Load order (10) | `FA_RELAXED` | `FA_RELAXED` + 10 |
|---|---|---:|---:|---:|---:|
| Intel | `Megabase_600` | 201.67 (`0.18%`) | 204.54 (`+1.42%` / `0.08%`) | 206.68 (`+2.49%` / `0.10%`) | 207.54 (`+2.91%` / `0.31%`) |
| Intel | `clux` | 110.23 (`0.12%`) | 111.40 (`+1.06%` / `0.02%`) | 112.47 (`+2.03%` / `0.00%`) | 112.35 (`+1.93%` / `0.31%`) |
| Intel | `abucnasty` | 171.48 (`0.02%`) | 175.71 (`+2.46%` / `0.03%`) | 178.51 (`+4.10%` / `0.02%`) | 179.66 (`+4.77%` / `0.00%`) |
| Intel | `8M-ammo` | 226.55 (`0.12%`) | 230.22 (`+1.62%` / `0.04%`) | 231.46 (`+2.17%` / `0.07%`) | 232.78 (`+2.75%` / `0.02%`) |
| Intel | `8M-prom` | 73.94 (`0.02%`) | 75.06 (`+1.52%` / `0.09%`) | 75.43 (`+2.02%` / `0.02%`) | 75.74 (`+2.44%` / `0.04%`) |
| **Intel** | **Geomean (5 saves)** | — | **`+1.62%`** | **`+2.56%`** | **`+2.96%`** |
| AMD | `Megabase_600` | 130.10 (`0.44%`) | 133.31 (`+2.47%` / `0.44%`) | 133.86 (`+2.89%` / `0.46%`) | 135.21 (`+3.93%` / `1.21%`) |
| AMD | `clux` | 71.30 (`0.09%`) | 70.91 (`-0.55%` / `0.73%`) | 72.05 (`+1.05%` / `0.04%`) | 72.50 (`+1.69%` / `0.04%`) |
| AMD | `abucnasty` | 113.75 (`0.07%`) | 119.61 (`+5.15%` / `0.05%`) | 120.75 (`+6.15%` / `0.11%`) | 122.49 (`+7.68%` / `0.50%`) |
| AMD | `8M-ammo` | 150.14 (`0.93%`) | 153.02 (`+1.92%` / `0.58%`) | 147.81 (`-1.55%` / `4.55%`) | 153.11 (`+1.98%` / `0.37%`) |
| AMD | `8M-prom` | 48.16 (`0.04%`) | 48.60 (`+0.92%` / `0.01%`) | 48.58 (`+0.89%` / `0.15%`) | 48.86 (`+1.46%` / `0.01%`) |
| **AMD** | **Geomean (5 saves)** | — | **`+1.96%`** | **`+1.85%`** | **`+3.32%`** |

- **Checksums:** `opt` is vanilla-exact. Each of the three other settings gives one checksum per save in all 4 runs on both servers.
- **Repeat of `8M-ammo` on AMD** (`20270101T153323Z-e66fd350b7ec`, 2×1500): mode 10 `+1.72%`, `FA_RELAXED` `+0.82%` (CV `0.15%`, in place of `-1.55%` with CV `4.55%`), both together `+2.10%`. With these values the AMD geomeans are `+1.92%`, `+2.34%` and `+3.35%`.
- **Weak spot:** `clux` on AMD, `-0.55%` with CV `0.73%` in this session and `+0.63%` in the scratch session.

**Bug found on the way:** all modes of `FA_EOL_SORT` went on counting calls when a second map was loaded in the same process. Mode 7 then gave another checksum for the same save. Fixed in `5b8ca50`, the first map of a process gives the same checksum as before.

**Result:** kept as an option, off by default and in no preset. It is not vanilla-exact.

## Exp 64 — `FA_EOL_SCOUT`, Would a Fresher Order Help? (5 Saves)

Astra's idea: a helper thread rebuilds the sorted lists in the background. It can gain two things, the time the main thread spends on sorting, and a fresher order. Both were measured without building the helper.

**Time of the sort** on the laptop, 564 ticks, `FA_EOL_SORT=10`, without the first 64 calls: 0.12 to 0.20% of the tick at the default period of 64. 82 to 89% of that is reading the keys of the entities.

**Fresher order:** `20270101T151325Z-3572d724b639`, 2×1500, `FA_ALL_OPT=1 FA_EOL_SORT=10`, `FA_EOL_SORT_PERIOD` of 64, 32 and 16. 60/60 complete.

| Server | Save | every 64 (default) | every 32 | every 16 |
|---|---|---:|---:|---:|
| Intel | `Megabase_600` | 204.74 (`0.03%`) | 204.67 (`-0.03%` / `0.14%`) | 204.14 (`-0.29%` / `0.01%`) |
| Intel | `clux` | 111.45 (`0.00%`) | 111.52 (`+0.07%` / `0.04%`) | 111.46 (`+0.01%` / `0.02%`) |
| Intel | `abucnasty` | 175.63 (`0.07%`) | 175.46 (`-0.10%` / `0.08%`) | 174.99 (`-0.37%` / `0.09%`) |
| Intel | `8M-ammo` | 229.88 (`0.00%`) | 229.56 (`-0.14%` / `0.11%`) | 229.49 (`-0.17%` / `0.09%`) |
| Intel | `8M-prom` | 75.01 (`0.04%`) | 75.00 (`-0.03%` / `0.00%`) | 74.85 (`-0.22%` / `0.02%`) |
| **Intel** | **Geomean (5 saves)** | — | **`-0.05%`** | **`-0.21%`** |
| AMD | `Megabase_600` | 134.27 (`0.67%`) | 132.69 (`-1.18%` / `0.80%`) | 133.29 (`-0.73%` / `0.06%`) |
| AMD | `clux` | 71.82 (`0.00%`) | 71.73 (`-0.12%` / `0.05%`) | 71.25 (`-0.79%` / `0.59%`) |
| AMD | `abucnasty` | 119.21 (`0.04%`) | 117.74 (`-1.23%` / `1.85%`) | 118.52 (`-0.58%` / `0.67%`) |
| AMD | `8M-ammo` | 152.51 (`0.62%`) | 152.02 (`-0.32%` / `0.29%`) | 151.58 (`-0.61%` / `0.01%`) |
| AMD | `8M-prom` | 48.50 (`0.34%`) | 48.41 (`-0.17%` / `0.41%`) | 48.21 (`-0.59%` / `0.47%`) |
| **AMD** | **Geomean (5 saves)** | — | **`-0.61%`** | **`-0.66%`** |

- Every period gives one checksum per save in all runs. The period changes the result of the simulation.
- **Estimate:** at period 16 the sort takes about 0.5 to 0.8% of the tick on the laptop. If a helper did that for free, the fresher order would gain at most about 0.5% on Intel and nothing on AMD.
- **Why not built:** that is below the 1% asked for, the helper must hand over its list at a fixed tick to stay repeatable, and a helper thread which only prefetches already cost 1.7 to 2.6% on Intel (`FA_SCOUT`, Exp 8).

**Result:** not built. The helper itself was not measured.

## Exp 65 — Saving and Loading With the Presets (2 Saves, Laptop, Checksums Only)

Does a game go on in the same way after it was saved and loaded? This matters for multiplayer: a client which joins loads a save while the server keeps running.

**Method:** a small test mod on a local headless server, 900 ticks. **Without a break:** saves at tick 300, 600 and 900 and keeps running. **Reloaded:** a new process loads the save of tick 300 and runs to 900. The unmodified game then loads each end save and runs one tick, which gives the checksum. Code of `af2bf89`, one run per cell, two for the unmodified game on `8M-ammo`.

| Flags | `8M-ammo`, without a break | `8M-ammo`, reloaded | `Megabase_600`, without a break | `Megabase_600`, reloaded |
|---|---:|---:|---:|---:|
| No library | 2185169095 | 2185169095 | 313758159 | 313758159 |
| `FA_ALL_OPT=1` | 2185169095 | 2185169095 | 313758159 | 313758159 |
| `FA_ALL_OPT=1 FA_HUB_COUNTS=1 FA_CB_PREP=1 FA_SP_CHUNKS=1` | 2185169095 | 2185169095 | 313758159 | 313758159 |
| `FA_ALL_OPT=1 FA_RELAXED=1` (mode 7) | 2506741333 | 3907313060 | 989914704 | 127096594 |
| `FA_ALL_OPT=1 FA_RELAXED=1 FA_EOL_SORT=10` | 3591850582 | 1230113790 | 2727964556 | 2851786646 |
| `FA_ALL_OPT=1 FA_EOL_SORT=7` | 222779949 | 3421174289 | 2772977007 | 3485450851 |
| `FA_ALL_OPT=1 FA_EOL_SORT=10` | 4046690004 | 2437480375 | 3884229929 | 1074594132 |
| `FA_ALL_OPT=1 FA_CB_SKIP=1` | 812216268 | 2152923767 | 3822089768 | 3822089768 |

- **`FA_ALL_OPT=1` is safe here,** also together with `FA_HUB_COUNTS`, `FA_CB_PREP` and `FA_SP_CHUNKS`: same checksum as the unmodified game, with and without loading.
- **Modes 7 and 10 both go on differently after loading,** on both saves, and so does `FA_RELAXED=1` as it is. Load order (mode 10) is not worse than position (mode 7) in this respect.
- **`FA_CB_SKIP=1`** differs on `8M-ammo`, not on `Megabase_600`. The cause was not searched.
- **Why, for the sort (from the code):** the schedule counts calls since the map was loaded and sorts every list at its first call. So the reloaded game sorts at other ticks than the one which kept running. Mode 10 has a second reason: its ranks are the order of loading, and that changes when a sorted game is saved and loaded. A schedule by game tick might make mode 7 independent of loading, but not mode 10. Not built.
- **Multiplayer:** a joining client would run another order than the server, so a desync is to be expected with these settings. Joining itself was not tested.
- **A trap in the method:** with the game at full speed, the unmodified game gave different checksums from run to run. Most likely `game.server_save` took effect a varying number of ticks late. The mod now slows the game down around each save. Then two unmodified runs gave the same checksum and the same saved tick.

**Result:** modes 7 and 10 are for single-player only. No preset changed, mode 10 stays an option of its own.

## Exp 66 — `FA_EOL_SORT=7` by Game Tick, and `FA_CB_SKIP=1` Against `3` (5 Saves)

**Change (`f633d88`):** the sort schedule of `FA_EOL_SORT` no longer counts calls for each list address. A list is sorted when `(tick + surface index * 19 + entity type) % period` is 0. All relaxed checksums change with this.

**Saving and loading** (method of Exp 65, mode 7):

| Flags | `8M-ammo`, both ways | `Megabase_600`, both ways |
|---|---:|---:|
| `FA_ALL_OPT=1 FA_EOL_SORT=7` | 2305440247 | 344874135 |
| `FA_ALL_OPT=1 FA_RELAXED=1 FA_CB_SKIP=3` | 2305440247 | 344874135 |

- **Mode 7 now goes on in the same way after loading,** on both saves. `FA_RELAXED=1` as it is does not, because of `FA_CB_SKIP=1`: its order is "devices which always run, then woken ones", and which ones always run depends on when its table was last rebuilt. Mode 10 still can't, its ranks are the order of loading.

**Speed on the servers:** sessions `20270101T202413Z-2218be833af8`, `20270101T203433Z-3e79e4c31432`, `20270101T204453Z-1417ee6e5fb9`, `20270101T205509Z-974c865117bf`, old (`c45b941`) and new (`f633d88`) in turn, 2×1500 ticks for each, `FA_STATS=0`. Geometric mean of 5 saves:

| Comparison | Intel | AMD |
|---|---:|---:|
| Mode 7 with `FA_CB_SKIP=1`, old to new schedule | +0.05% | -0.24% |
| Mode 7 with `FA_CB_SKIP=3`, old to new schedule | -0.04% | +0.39% |
| `FA_CB_SKIP=3` to `1`, new schedule | +0.62% | +0.68% |
| `FA_ALL_OPT=1` to `FA_RELAXED=1 FA_CB_SKIP=3 FA_CB_PREP=1` | +1.26% | +0.45% |
| `FA_ALL_OPT=1` to `FA_RELAXED=1` (mode 1) | +1.88% | +1.13% |

- **Noise:** the same exact preset differs by -0.07% (Intel) and +0.35% (AMD) between old and new, single saves on AMD by up to 1.6%. So the AMD values are rough.
- **Checksums:** Intel = AMD and equal in both sessions of each version. The tool calls the sessions incomplete because relaxed checksums differ from the exact ones, all runs are complete.

| Flags (new, 1500 ticks) | `clux` | `dmb` | `8M-ammo` | `8M-prom` | `Megabase_600` |
|---|---:|---:|---:|---:|---:|
| `FA_ALL_OPT=1` | 4212373921 | 1560402840 | 1524464054 | 764029196 | 1148020752 |
| `FA_ALL_OPT=1 FA_RELAXED=1` | 576621864 | 2760825793 | 4077883744 | 1584251286 | 2914107449 |
| the same with `FA_CB_SKIP=3 FA_CB_PREP=1` | 2374807757 | 811391603 | 3467142397 | 395623719 | 1019039997 |

**Result:** the new schedule costs nothing measurable. `FA_CB_SKIP=1` gives about 0.6% over mode 3, and with mode 3 the relaxed preset would go on in the same way after loading. Preset not changed.

---

## Exp 67 — `FA_ALL_OPT=1` Against Unmodified Factorio, and the Cost of `0d7e126` (5 Saves)

**Question:** how much does the preset gain now (the last full comparison is Exp 44), and does `0d7e126`, which calls the entity loops from the code of the game so that exceptions can pass them, cost speed?

**Sessions:** `20270102T081734Z-5c12024f71c2` (`glibc` and `0e60fbf` in turn) and directly after it `20270102T083336Z-8df6f627b430` (`48c48fa`, the code before `0d7e126`). Intel and AMD, 2×1500 ticks for each, `FA_STATS=0`. All 60 runs are complete.

| Server | Save | `glibc` | `48c48fa` | `0e60fbf` | `0e60fbf` vs `glibc` | `0e60fbf` vs `48c48fa` |
|---|---|---:|---:|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 122.52 | 215.23 | 214.92 | `+75.42%` | `-0.14%` |
| Intel | `clux-5M-prom-106` | 75.52 | 112.52 | 112.50 | `+48.96%` | `-0.01%` |
| Intel | `dmb_abucnasty` | 111.90 | 177.44 | 177.44 | `+58.56%` | `-0.00%` |
| Intel | `mrx8024-8M-ammo` | 126.21 | 232.37 | 232.52 | `+84.24%` | `+0.07%` |
| Intel | `mrx8024-8M-prom` | 47.55 | 75.71 | 75.80 | `+59.41%` | `+0.12%` |
| **Intel** | **Geomean (5 saves)** | — | — | — | **`+64.84%`** | **`+0.01%`** |
| AMD | `Megabase_600_Nauvis_done` | 77.53 | 140.01 | 138.35 | `+78.46%` | `-1.18%` |
| AMD | `clux-5M-prom-106` | 49.52 | 72.10 | 71.88 | `+45.14%` | `-0.30%` |
| AMD | `dmb_abucnasty` | 71.85 | 119.05 | 119.75 | `+66.66%` | `+0.59%` |
| AMD | `mrx8024-8M-ammo` | 79.13 | 149.23 | 153.80 | `+94.36%` | `+3.06%` |
| AMD | `mrx8024-8M-prom` | 31.78 | 48.89 | 48.84 | `+53.70%` | `-0.09%` |
| **AMD** | **Geomean (5 saves)** | — | — | — | **`+66.76%`** | **`+0.41%`** |

- **Checksums:** all runs equal unmodified Factorio on both servers: `Megabase_600=1148020752`, `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196`.
- **Noise:** the two runs of one variant differ by at most 0.24% (coefficient of variation) on Intel. On AMD it is up to 2.1% for `abucnasty` and 4.6% for `8M-ammo` with `48c48fa`, which explains the `+3.06%`. The versions ran in two sessions, not in turn. AMD swapped out 32 MiB and 4 MiB, and nothing back in.
- **Compare modes on `Megabase_600`** (laptop, 1500 ticks, `2fd4ac6`): vanilla checksum and no mismatch with every `=2` mode of the preset features, `FA_AC_BLEND=3` and `FA_EN_WINDOW=3`. The table of `FA_CB_SKIP` is rebuilt 3 times.

**Result:** `FA_ALL_OPT=1` is **`+64.8%` on Intel and `+66.8%` on AMD** faster than unmodified Factorio, `+52.1%` and `+56.0%` in Exp 44. `0d7e126` costs nothing measurable.

---

## Exp 68 — `FA_FLOW_FANOUT=1`, Single-Lookup 8-Precision FlowStatistics Fanout (5 Saves)

**Idea:** All five `FlowStatistics` update sites (`ForceData::update` items & fluids, `FlowStatistics::onNextTick` kills/builds, `ElectricNetworkManager::update` electricity, `Map::updateEntities` pollution) call `Precision::onNextTick` eight times in a row for the same `currentPositiveSamples` / `currentNegativeSamples` deltas. `FA_FLOW_FANOUT` (`src/fa_flow_fanout.c`) looks up each nonzero delta once in precision 0, validates bounds, key equality, and intrusive link state across all 8 tables before writing, applies the native float-rounded delta to all 8 accumulators, falls back to native `private_emplace_hint_impl` + intrusive push-back on misses/new keys/unlinked rows, and runs interval rollovers in native order via the original `Precision::onNextTick` with empty sample maps. Supports Linux 2.1.28 headless, steam, and full/GUI builds. Opt-in (`0` by default).

- **Hooks & unit checks:** `tests/cases/flow_fanout.c` passes normal, ASan/UBSan, and TSan (`check_fma.sh`, `check_prologue.sh` pass). Real-binary `--version` checks with `FA_ALL_OPT=1 FA_FLOW_FANOUT=1 FA_SYM=0 FA_STATS=2` report `FLOW_FANOUT hooks 0/0 patches 10/10 on` (`total hooks 266/266 patches 52/52`) on headless, full/GUI, and steam. `tests/hook_targets.py` passes on all three builds (`318 sites in 296 functions, 0 lead into replaced bytes`). `tests/hook_registers.py` passes on headless (`282 hooked functions, 419 direct calls, 0 registers kept across them`).
- **Stage A (`20270102T100113Z-a4cdcd9851b8`, Intel, 1×500, `FA_ALL_OPT=1 FA_FLOW_FANOUT=2 FA_STATS=2`):**
  - **1,871,807 fast / 30 fallbacks** (**99.9984%** fast-path hit rate), **14,974,456 verified checks, `mism=0`** across all 5 saves:
    - `clux-5M-prom-106`: `fast=445,363 fb=15 checks=3,562,904 mism=0` (`items=148211/8 fluids=36800/1 entity=28525/4 elec=223538/2 poll=8289/0`)
    - `dmb_abucnasty`: `fast=361,260 fb=0 checks=2,890,080 mism=0` (`items=87024/0 fluids=22108/0 entity=1628/0 elec=242091/0 poll=8409/0`)
    - `mrx8024-8M-ammo`: `fast=281,515 fb=2 checks=2,252,120 mism=0` (`items=63580/0 fluids=14481/0 entity=1286/0 elec=193869/2 poll=8299/0`)
    - `mrx8024-8M-prom`: `fast=534,247 fb=12 checks=4,273,976 mism=0` (`items=174318/10 fluids=42280/1 entity=42699/1 elec=266304/0 poll=8646/0`)
    - `Megabase_600`: `fast=249,422 fb=1 checks=1,995,376 mism=0` (`items=58293/0 fluids=15390/0 entity=3168/0 elec=164045/1 poll=8526/0`)
- **Stage B (`20270102T100417Z-54451dd5b575`, Intel & AMD, 2×1500, `FA_STATS=0`, strict checksums, 40/40 vanilla-exact):**

| Server | Save | `FA_ALL_OPT=1` (CV%) | `+ FA_FLOW_FANOUT=1` (CV%) | Delta % |
|---|---|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 213.28 (`0.03%`) | 215.50 (`0.15%`) | **`+1.04%`** |
| Intel | `clux-5M-prom-106` | 111.94 (`0.10%`) | 112.92 (`0.08%`) | **`+0.88%`** |
| Intel | `dmb_abucnasty` | 176.13 (`0.11%`) | 178.09 (`0.05%`) | **`+1.12%`** |
| Intel | `mrx8024-8M-ammo` | 229.90 (`0.03%`) | 233.45 (`0.03%`) | **`+1.54%`** |
| Intel | `mrx8024-8M-prom` | 75.32 (`0.06%`) | 75.85 (`0.04%`) | **`+0.71%`** |
| **Intel** | **Geomean (5 saves)** | — | — | **`+1.06%`** |
| AMD | `Megabase_600_Nauvis_done` | 136.69 (`0.95%`) | 139.17 (`0.62%`) | **`+1.81%`** |
| AMD | `clux-5M-prom-106` | 71.39 (`0.18%`) | 72.32 (`0.48%`) | **`+1.30%`** |
| AMD | `dmb_abucnasty` | 119.19 (`0.46%`) | 119.61 (`2.12%`) | **`+0.35%`** |
| AMD | `mrx8024-8M-ammo` | 151.40 (`0.11%`) | 154.83 (`0.04%`) | **`+2.26%`** |
| AMD | `mrx8024-8M-prom` | 48.26 (`0.13%`) | 48.64 (`0.48%`) | **`+0.80%`** |
| **AMD** | **Geomean (5 saves)** | — | — | **`+1.30%`** |

- **Checksums:** 40/40 match unmodified Factorio (`Intel == AMD`): `Megabase_600=1148020752`, `clux=4212373921`, `abucnasty=1560402840`, `8M-ammo=1524464054`, `8M-prom=764029196`.
- **Verdict: STRONG WIN (`+1.06%` Intel / `+1.30%` AMD, 10/10 saves positive, 99.9984% fast-path hit rate, 0 mismatches).** Added to `FA_ALL_OPT=1` after Exp 73. Set `FA_FLOW_FANOUT=0` to reproduce the baseline used in Exps 68–73.

---

## Exp 69 — `FA_POLL_QUAD=1`, Quad-Neighbor Pollution Diffusion (5 Saves)

**Idea:** In `Surface::update` (`+0x3d49..+0x3f19`), pollution diffusion visits four neighbors (`+Y`, `-Y`, `+X`, `-X`) one at a time, repeating bounds checks and grid lookups on the same three columns. `FA_POLL_QUAD` (`src/fa_poll_quad.c`) fetches all four neighbor `Chunk*` pointers from the three columns up front, issues independent status, pollution, and activation reads together, validates bounds/generation/activation/NaN preconditions before any store, and performs strictly sequential **+Y, -Y, +X, -X** transfers with FMA disabled (`fp-contract=off`), subtracting from the source after each transfer. Mutually exclusive with `FA_POLLUTION_PREFETCH`. Supports Linux 2.1.28 headless, steam, and full/GUI builds. Opt-in (`0` by default).

- **Hooks & unit checks:** `tests/cases/poll_quad.c` passes normal, UBSan, Clang, ASan/UBSan, and TSan (`check_fma.sh` and `check_prologue.sh` pass). Real-binary `--version` checks with `FA_ALL_OPT=1 FA_SYM=0 FA_STATS=2` report `POLL_QUAD hooks 0/0 patches 1/1 on` (`FA_POLL_QUAD=1`, `total hooks 266/266 patches 43/43`) and `2/2 on` (`FA_POLL_QUAD=2`, `total hooks 266/266 patches 44/44`) on headless, full/GUI, and steam. `tests/hook_targets.py` passes on all three builds for both modes (`309`/`310 sites in 294 functions, 0 lead into replaced bytes`). `tests/hook_registers.py` passes on headless (`282 hooked functions, 419 direct calls, 0 registers kept across them`).
- **Stage A (`20270102T103221Z-def3e762e31a`, Intel, 1×500, `FA_ALL_OPT=1 FA_POLL_QUAD=2 FA_STATS=2`):**
  - **1,626,063 fast / 778 fallbacks** (**99.9522%** fast-path hit rate, all fallbacks `act=`), **1,626,063 verified checks, `mism=0`** across all 5 saves:
    - `clux-5M-prom-106`: `fast=266,581 xfer=266,517 no_xfer=64 fb=377 (act=377) checks=266,581 mism=0`
    - `dmb_abucnasty`: `fast=127,219 xfer=126,973 no_xfer=246 fb=89 (act=89) checks=127,219 mism=0`
    - `mrx8024-8M-ammo`: `fast=620,374 xfer=620,113 no_xfer=261 fb=103 (act=103) checks=620,374 mism=0`
    - `mrx8024-8M-prom`: `fast=441,894 xfer=441,178 no_xfer=716 fb=104 (act=104) checks=441,894 mism=0`
    - `Megabase_600`: `fast=169,995 xfer=169,596 no_xfer=399 fb=105 (act=105) checks=169,995 mism=0`
- **Stage B (`20270102T103511Z-723cb5f2f118`, Intel & AMD, 2×1500, `FA_STATS=0`, strict checksums, 40/40 match):**

| Server | Save | `FA_ALL_OPT=1` (CV%) | `+ FA_POLL_QUAD=1` (CV%) | Delta % |
|---|---|---:|---:|---:|
| Intel | `Megabase_600_Nauvis_done` | 213.97 (`0.09%`) | 213.97 (`0.06%`) | `-0.00%` |
| Intel | `clux-5M-prom-106` | 112.03 (`0.07%`) | 112.04 (`0.03%`) | `+0.01%` |
| Intel | `dmb_abucnasty` | 176.32 (`0.15%`) | 176.56 (`0.06%`) | `+0.13%` |
| Intel | `mrx8024-8M-ammo` | 230.27 (`0.13%`) | 231.27 (`0.13%`) | **`+0.43%`** |
| Intel | `mrx8024-8M-prom` | 75.42 (`0.12%`) | 75.21 (`0.43%`) | `-0.28%` |
| **Intel** | **Geomean (5 saves)** | — | — | **`+0.06%`** |
| AMD | `Megabase_600_Nauvis_done` | 137.74 (`0.02%`) | 138.30 (`0.65%`) | `+0.40%` |
| AMD | `clux-5M-prom-106` | 71.50 (`0.14%`) | 71.28 (`0.28%`) | `-0.30%` |
| AMD | `dmb_abucnasty` | 120.38 (`0.01%`) | 119.16 (`0.10%`) | `-1.01%` |
| AMD | `mrx8024-8M-ammo` | 151.94 (`0.09%`) | 154.23 (`0.24%`) | **`+1.50%`** |
| AMD | `mrx8024-8M-prom` | 48.51 (`0.15%`) | 48.64 (`0.08%`) | `+0.26%` |
| **AMD** | **Geomean (5 saves)** | — | — | **`+0.17%`** |

- **Verdict: TARGETED WIN ON `8M-ammo` (`+0.43%` Intel / `+1.50%` AMD), NEUTRAL OVERALL (`+0.06%` Intel / `+0.17%` AMD geomean, 99.95% fast-path hit rate, 0 mismatches).** Remains opt-in (`FA_POLL_QUAD=1`).

## Exp 70 — `FA_TL_PHASE`: Dedicated 320-Byte Phased `TransportLine` Arena (2×1500, Intel & AMD)

Opt-in (`FA_TL_PHASE=0` default, not in `FA_ALL_OPT=1`) dedicated 320-byte slab arena isolating all 25 Linux 2.1.28 `TransportLine` heap allocation sites (312-byte `operator new` calls immediately followed by `TransportLine::TransportLine`) across 9 functions:
- `TransportLine::unmergeTransportLine` (1), `TransportBeltConnectable` creation/loading ctors (2+2), `InstanceLoader<UndergroundBelt>` / `UndergroundBeltPrototype::createInternal` (2+2), `InstanceLoader<Splitter>` / `SplitterPrototype::createInternal` (6+6), `InstanceLoader<LaneSplitter>` / `LaneSplitterPrototype::createInternal` (2+2).
- `TransportLineDeserialiser::TransportLineRecord` and stronger-alignment requests (`align > 16`) are excluded.
- **False-sharing check:** At phase 48, adjacent 320B slots share one 64B line holding `obj[i]+0x110..0x137` and `obj[i+1]+0x00..0x0f`. Disassembly of `TransportLine::update`, `move`, `unsquash`, `activateSideInputs`, and `SplitterLogic::resolveSplitting` confirmed zero accesses to `+0x110..0x13f` and zero writes to `+0x00..+0x0f`.
- **Modes:** `0`=off, `1`/`48`=48B phase shift, `2`=0B control (identical dedicated arena), `16`/`32`=16B/32B shift.
- **3-build discovery (`FA_SYM=0`, `--version`):** `sites=25 funcs=9/9` on headless, GUI, and Steam; `total hooks 266/266 patches 42/42`; `hook_targets.py` reported 308 sites and 0 branches leading into replaced bytes on all 3 builds.
- **Unit & sanitizer tests:** `tl_phase` passed on `libfa_test.so`, `libfa_ubsan.so`, `libfa_clang.so`, `asan_pool_tl_phase`, and `tsan_pool_tl_phase`. `check_fma.sh` and `check_prologue.sh` passed on release, v3, v4, and clang builds.

### Stage A — Allocation & Phase Verification (Intel, `1×500`, `FA_STATS=2`)
Session `20270102T110217Z-e43593f0c57b`, 10/10 complete, 10/10 strict vanilla checksum matches:
- `sites=25 funcs=9/9` on every save; **8,442,331 total allocations**, 100.00% phase accuracy (`ph=0` all in bucket 0, `ph=48` all in bucket 48):
  - `Megabase_600`: 684,278
  - `clux`: 1,964,348
  - `abucnasty`: 1,492,854
  - `8M-ammo`: 1,384,034
  - `8M-prom`: 2,916,817

### Stage B — Live Benchmarks (Intel & AMD, `2×1500`, `FA_STATS=0`, strict checksums)
Session `20270102T110659Z-2ede00b87b02`, 60/60 complete, 60/60 strict vanilla checksum matches.

| Server | Save | `all_opt` (UPS) | `ph=0` (UPS) | `ph=48` (UPS) | `ph=0` vs `opt` | `ph=48` vs `ph=0` | `ph=48` vs `opt` |
|---|---|---:|---:|---:|---:|---:|---:|
| Intel | `Megabase_600` | 213.73 | 213.45 | 212.74 | `-0.13%` | `-0.34%` | `-0.46%` |
| Intel | `clux` | 111.92 | 112.16 | 111.91 | `+0.21%` | `-0.22%` | `-0.01%` |
| Intel | `abucnasty` | 176.45 | 176.75 | 176.52 | `+0.17%` | `-0.13%` | `+0.04%` |
| Intel | `8M-ammo` | 230.48 | 230.63 | 230.41 | `+0.07%` | `-0.10%` | `-0.03%` |
| Intel | `8M-prom` | 75.43 | 75.41 | 75.35 | `-0.03%` | `-0.08%` | `-0.12%` |
| **Intel** | **Geomean** | — | — | — | **`+0.06%`** | **`-0.17%`** | **`-0.12%`** |
| AMD | `Megabase_600` | 137.22 | 138.37 | 136.99 | `+0.84%` | `-1.00%` | `-0.17%` |
| AMD | `clux` | 71.54 | 71.24 | 71.36 | `-0.41%` | `+0.16%` | `-0.25%` |
| AMD | `abucnasty` | 118.30 | 118.53 | 119.53 | `+0.20%` | `+0.84%` | `+1.04%` |
| AMD | `8M-ammo` | 152.22 | 151.69 | 151.42 | `-0.35%` | `-0.18%` | `-0.52%` |
| AMD | `8M-prom` | 48.40 | 48.51 | 48.15 | `+0.24%` | `-0.76%` | `-0.52%` |
| **AMD** | **Geomean** | — | — | — | **`+0.10%`** | **`-0.19%`** | **`-0.09%`** |

- **Verdict:** **Null / slight regression.** Arena isolation alone (`ph=0` vs `opt`) is flat (`+0.06%` Intel / `+0.10%` AMD), and the pure 48-byte phase shift (`ph=48` vs `ph=0`) is slightly negative on both CPUs (`-0.17%` Intel, 5/5 saves negative; `-0.19%` AMD). Do not promote to `FA_ALL_OPT=1`; kept opt-in behind `FA_TL_PHASE=0`.

---

## Exp 71: `FA_LAB_SLOTS` — Share science-pack slot indices across labs (Idea #4)

- **Hypothesis:** `Lab::performResearch` (`+0x05a..+0x16f` and `+0x33f..+0x4fb`) restarts a linear search over `stackData` for every ingredient in both passes. Caching the exact first-match ingredient → stack slot mapping in a thread-local 8-entry MRU table should eliminate repeated ID comparisons while preserving vanilla determinism.
- **Implementation:** `src/fa_lab_slots.c` (`FA_LAB_SLOTS=0/1/2`, opt-in, default `0`).
  - Pass 1 (`+0x05a`, 6B) checks all packs have `durability >= d_base * drain` with no-FMA arithmetic; Pass 2 (`+0x33f`, 6B) re-validates fresh after the `EnergySource::drain` callback and checks all packs remain `>= -1e-6` before writing any slot.
  - Preserves first-match semantics on duplicate stack IDs; falls back cleanly on missing packs, duplicate ingredient IDs, refills, NaN, and caps (`> 32`).
  - **3-build verification:** Identical byte fingerprints (`_ZN3Lab15performResearchEv`, size `0x7d1`) and clean `FA_SYM=0` installation across Linux 2.1.28 headless, GUI, and Steam (`LAB_SLOTS patches 2/2` live / `5/5` shadow; `total hooks 266/266 patches 44/44` live / `47/47` shadow). `tests/hook_targets.py` reported `0 lead into replaced bytes` on all 3 builds for both modes.
  - **Unit & sanitizer tests:** `lab_slots` passed on `libfa_test.so`, `libfa_ubsan.so`, `libfa_clang.so`, `asan_lab_slots`, and `tsan_lab_slots`. `check_fma.sh` and `check_prologue.sh` passed on release, v3, v4, and clang builds.

### Stage A — Shadow Verification (Intel, `1×500`, `FA_STATS=2`)
Session `20270102T114208Z-b8c6bb9a313b`, 5/5 complete, **`mism=0` across all 5 saves**:

| Save | P1 Fast | P1 `fb_dur` | P1 Checks / `mism` | P2 Fast | P2 `fb_refill` | P2 Checks / `mism` | Cache (`hit0` / `hitN` / `build`) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `Megabase_600` | 1,350,837 | 155,889 | 1,350,837 / 0 | 1,357,485 | 139,233 | 1,357,485 / 0 | 3,003,443 / 0 / 1 |
| `clux` | 831,298 | 193,588 | 831,298 / 0 | 831,361 | 191,947 | 831,361 / 0 | 2,048,193 / 0 / 1 |
| `abucnasty` | 421,323 | 99,340 | 421,323 / 0 | 421,342 | 96,658 | 421,342 / 0 | 1,038,662 / 0 / 1 |
| `8M-ammo` | 706,730 | 57,673 | 706,730 / 0 | 707,915 | 53,512 | 707,915 / 0 | 1,525,829 / 0 / 1 |
| `8M-prom` | 1,424,118 | 155,830 | 1,424,118 / 0 | 1,424,124 | 153,277 | 1,424,124 / 0 | 3,157,348 / 0 / 1 |
| **Total** | **4,734,306** | **662,320** | **4,734,306 / 0** | **4,742,227** | **634,627** | **4,742,227 / 0** | **10,773,475 / 0 / 5** |

- `fb_miss=0` and `fb_cap=0` on every save; **100% entry-0 cache hit rate** after the single initial layout build per save.

### Stage B — Live Benchmarks (Intel & AMD, `2×1500`, `FA_STATS=0`, strict checksums)
Session `20270102T114455Z-974e13d6f356`, 40/40 complete, 40/40 strict vanilla checksum matches.

| Server | Save | `all_opt` (UPS) | `lab_slots` (UPS) | Delta | Checksum |
|---|---|---:|---:|---:|---|
| Intel | `Megabase_600` | 213.78 | 211.40 | `-1.11%` | match |
| Intel | `clux` | 112.03 | 111.99 | `-0.03%` | match |
| Intel | `abucnasty` | 176.26 | 176.00 | `-0.15%` | match |
| Intel | `8M-ammo` | 230.27 | 229.23 | `-0.45%` | match |
| Intel | `8M-prom` | 75.39 | 75.48 | `+0.12%` | match |
| **Intel** | **Geomean** | — | — | **`-0.33%`** | — |
| AMD | `Megabase_600` | 135.86 | 136.99 | `+0.83%` | match |
| AMD | `clux` | 71.49 | 71.12 | `-0.52%` | match |
| AMD | `abucnasty` | 119.69 | 119.66 | `-0.02%` | match |
| AMD | `8M-ammo` | 152.89 | 151.83 | `-0.70%` | match |
| AMD | `8M-prom` | 48.43 | 48.41 | `-0.04%` | match |
| **AMD** | **Geomean** | — | — | **`-0.09%`** | — |

- **Verdict:** **Slight regression.** Despite 100% entry-0 cache hits and zero shadow mismatches, the out-of-line trampoline/C-call overhead and exact ID-array validation outweigh the short inline linear scan over 6–12 science packs. Do not promote to `FA_ALL_OPT=1`; kept opt-in behind `FA_LAB_SLOTS=0`.

---

## Exp 72 — `FA_TT_VIEW=0/1/2`: Per-Batch Dense Target-List Array Cache (5 Saves)

Implemented and benchmarked the opt-in `FA_TT_VIEW` patch (`src/fa_tt_view.c`, Idea #5 from `UPS-ideas-2.1.28.md`) on top of `FA_ALL_OPT=1`.

### Design & Stability Proof
- `Map::updateEntities` passes `{ this->turretTargetManager }` as the sole `MultithreadedUpdatable` to `runUpdate`. Both single-threaded and multi-threaded runners execute strictly: `TurretTargetManager::prepare` (main thread) → `TurretTargetManager::update` (read-only across workers) → `ThreadPool::synchronize()` → `TurretTargetManager::finish` (main thread).
- Between `prepare` exit (`+0x13a`, 6B) and `finish` entry (`+0x000`, 6B), `Chunk::militaryTargets[force_idx]` membership and order are stable. Lists with `len >= 2` (up to `4096`) are copied into per-worker `mmap` bump arenas (512 KB, faulted on use) indexed by a lock-free 8192-slot open-addressed hash table keyed on the list sentinel pointer.
- Patches `TargetingLogic::findNearestEnemy(Turret&)` at `+0x5b5` (10B), `+0x5d0` (8B, leaving `+0x5d8` outside replaced bytes), and `+0x965` (6B, full 17B fingerprint verified). Identical across Linux 2.1.28 headless, GUI, and Steam (`0` instruction diffs, `TT_VIEW hooks 0/0 patches 5/5 on` with `FA_SYM=0`).

### Stage A — Shadow Verification (Intel, `1×500`, `FA_STATS=2`)
- **Session:** `20270102T121511Z-09437b41f249` — 5/5 complete, `TT_VIEW patches 5/5 on` on all 5 saves.
- **Total:** **2,198,852 shadow checks, `mism=0`, `skip_cap=0`, `probe_full=0`, `outside=0`**.

| Save | `singleton` | `builds` | `hits` | `hit_ents` | Hit Rate | `in_prog` | `probe_extra` | `mism` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `Megabase_600` | 84,454 | 16,124 | 145,583 | 1,378,043 | 90.0% | 2,038 | 0 | **0** |
| `clux` | 25,759 | 97,798 | 740,485 | 38,244,770 | 88.3% | 22,838 | 2,646 | **0** |
| `abucnasty` | 31,549 | 15,220 | 57,290 | 281,815 | 79.0% | 1,351 | 0 | **0** |
| `8M-ammo` | 34,248 | 15,361 | 40,885 | 159,547 | 72.7% | 191 | 0 | **0** |
| `8M-prom` | 120,141 | 135,183 | 1,214,609 | 56,103,995 | 90.0% | 37,712 | 0 | **0** |

### Stage B — Live UPS Benchmark (Intel + AMD, `2×1500`, `FA_STATS=0`, Strict Checksums)
- **Session:** `20270102T121756Z-dbdc3fd149fc` — **40/40 complete, 40/40 strict vanilla checksums matched**.

| Server | Save | `base` UPS | `tt_view` UPS | Delta % | Checksum |
|---|---|---:|---:|---:|---|
| Intel | `Megabase_600` | 213.84 | 213.79 | `-0.02%` | match |
| Intel | `clux` | 111.91 | 111.91 | `0.00%` | match |
| Intel | `abucnasty` | 176.17 | 176.28 | `+0.07%` | match |
| Intel | `8M-ammo` | 230.25 | 230.21 | `-0.02%` | match |
| Intel | `8M-prom` | 75.40 | 75.33 | `-0.09%` | match |
| **Intel** | **Geomean** | — | — | **`-0.01%`** | — |
| AMD | `Megabase_600` | 137.61 | 137.88 | `+0.20%` | match |
| AMD | `clux` | 71.41 | 71.05 | `-0.50%` | match |
| AMD | `abucnasty` | 119.04 | 118.97 | `-0.06%` | match |
| AMD | `8M-ammo` | 152.60 | 152.19 | `-0.27%` | match |
| AMD | `8M-prom` | 48.58 | 48.42 | `-0.34%` | match |
| **AMD** | **Geomean** | — | — | **`-0.19%`** | — |

- **Verdict: CORRECT & VANILLA-DETERMINISTIC, FLAT/SLIGHTLY NEGATIVE (keep opt-in).** Despite 73–90% cache hit rates (`38.2M` hit entries on `clux`, `56.1M` on `8M-prom`) and `0` mismatches, `turretTargetAcquisition` runs in parallel across workers and per-candidate checks dominate over the linked-list `next` pointer chase; view build/atomic-table/trampoline overhead leaves Intel flat (`-0.01%`) and slightly regresses AMD (`-0.19%`). Kept opt-in behind `FA_TT_VIEW=0`.

---

## Exp 73 — `FA_TL_FRONT=0/1/2`: Recursive Source Deque-Head Prefetch (5 Saves)

Implemented and benchmarked the opt-in `FA_TL_FRONT` patch (`src/fa_tl_front.c`, Idea #6 from `UPS-ideas-2.1.28.md`) on top of `FA_ALL_OPT=1`.

### Design
- Patches the 5-byte self-recursive `call _ZN13TransportLine6updateE7MapTickj` at `+0x2b1` (size `0x4d5`, no-leading-splitter path) via `fa_patch_branches(&patch, 1, 1)`. The 48-byte sequence at `+0x28c..+0x2bc` is byte-for-byte identical across Linux 2.1.28 headless, GUI, and Steam (`TL_FRONT hooks 0/0 patches 1/1 on`, `total hooks 266/266 patches 43/43` with `FA_SYM=0`).
- When `items.size > 0`, `firstItemDistance < speed`, and `items.data != NULL`, issues `prefetcht0 items.data + 32 * items.head` before entering the recursive call to the downstream line. All live state is re-read natively on return.
- Live mode (`FA_TL_FRONT=1`, `FA_STATS < 2`) uses a 34-byte inline asm fast stub with zero C-call overhead. Shadow/diagnostic mode (`FA_TL_FRONT=2` or `FA_STATS >= 2`) counts calls and invariants without issuing `prefetcht0` in mode 2.
- `tests/hook_targets.py` passed (`0 lead into replaced bytes`) on headless, GUI, and Steam for both modes. All 5 `tl_front` unit/sanitizer runners (`libfa_test.so`, `libfa_ubsan.so`, `libfa_clang.so`, `asan_tl_front`, `tsan_tl_front`), `check_fma.sh`, and `check_prologue.sh` passed.

### Stage A — Telemetry & Shadow Verification (Intel, `1×500`, `FA_STATS=2`)
- **Session:** `20270102T124111Z-bcdfdee3e05c` — 10/10 complete, 10/10 checksum match, `TL_FRONT hooks 0/0 patches 1/1 on`, **`bad_state=0`, `depth_cap=0`, `down_speed0=0`, `same_line=0`** on all 5 saves. Mode 1 and mode 2 counters matched identically on every save.

| Save | `calls` | `empty` | `gap_ge` | `prefetched` | `down_already` | `down_blocked_pre` | `side_conn` | `bad_state` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `clux` | 10,870,013 | 59,602 | 5,942,267 | 4,868,144 (44.8%) | 1,071,589 | 3,457,490 | 834,685 | **0** |
| `abucnasty` | 5,812,987 | 31,640 | 3,282,530 | 2,498,817 (43.0%) | 635,732 | 1,672,361 | 482,001 | **0** |
| `8M-ammo` | 6,108,321 | 32,372 | 3,363,243 | 2,712,706 (44.4%) | 702,120 | 1,788,120 | 566,139 | **0** |
| `8M-prom` | 10,101,317 | 69,511 | 5,405,795 | 4,626,011 (45.8%) | 1,359,453 | 2,877,762 | 972,923 | **0** |
| `Megabase_600` | 8,032,293 | 25,578 | 4,431,467 | 3,575,248 (44.5%) | 706,959 | 2,656,127 | 531,251 | **0** |

### Stage B — Live UPS Benchmark (Intel + AMD, `2×1500`, `FA_STATS=0`, Strict Checksums)
- **Session:** `20270102T124535Z-16bc18e23499` — **40/40 complete, 40/40 strict vanilla checksums matched**.

| Server | Save | `base` UPS | `tl_front` UPS | Delta % | Checksum |
|---|---|---:|---:|---:|---|
| Intel | `Megabase_600` | 213.93 | 214.56 | `+0.29%` | match |
| Intel | `clux` | 112.02 | 112.30 | `+0.25%` | match |
| Intel | `abucnasty` | 176.34 | 176.67 | `+0.19%` | match |
| Intel | `8M-ammo` | 230.59 | 231.43 | `+0.36%` | match |
| Intel | `8M-prom` | 75.47 | 75.52 | `+0.07%` | match |
| **Intel** | **Geomean** | — | — | **`+0.23%`** | — |
| AMD | `Megabase_600` | 136.82 | 137.86 | `+0.76%` | match |
| AMD | `clux` | 71.49 | 71.22 | `-0.38%` | match |
| AMD | `abucnasty` | 115.03 | 119.56 | `+3.94%`\* | match |
| AMD | `8M-ammo` | 151.72 | 150.34 | `-0.91%` | match |
| AMD | `8M-prom` | 48.56 | 48.48 | `-0.16%` | match |
| **AMD** | **Geomean** | — | — | **`+0.63%`** | — |

\* Note: AMD `abucnasty` `base` (`115.03`) ran below its typical `~119.0–119.7` baseline; excluding it, AMD is mixed (`-0.18%` geomean across the other 4 saves).

- **Verdict: SMALL POSITIVE ON INTEL (5/5 saves, `+0.23%` geomean), MIXED ON AMD; VANILLA-DETERMINISTIC (keep opt-in).** Pure read-only prefetch with zero C-call overhead and `bad_state=0`. Kept opt-in behind `FA_TL_FRONT=0` pending user decision on promotion to `FA_ALL_OPT=1`.
