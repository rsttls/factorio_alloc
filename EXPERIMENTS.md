# Factorio 2.1.28 Optimization Experiments (`2.1.28-experiemental`)

Branched from `origin/RC` (`1962159`). All benchmarks run remotely via `falloc_benchmarker` on **AMD Ryzen 5 5500** (`amd`) and **Intel Core i7-12700KF** (`intel`) against Factorio **2.1.28** (all saves: `clux-5M-prom-106`, `dmb_abucnasty_2026_08_28`, `mrx8024-8M-ammo`, `mrx8024-8M-prom`). No local Factorio benchmarks, no glibc baselines.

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

## Pending Benchmarks (Implemented, Awaiting Server Go-Ahead)

Ready-to-run isolated screen config: `/home/rsttls/tmp/benchmarking/runs_ideas6789.toml` (all flags default to `0`, tested separately against `ctrl`: `FA_HUGE_TEXT=2 FA_CB_OPT=1 FA_EN_OPT=1`).

- **Idea 6 — `FA_SURF_PART` (`82d49ef`):** Surface/SpacePlatform-partitioned arenas via auto-discovered `Surface::load` and `Surface::update` trampolines (`0`=off, `1`=all >= 64 B, `2`=classes >= 240 B, `3`=load-time only >= 64 B).
- **Idea 9 — `FA_PACK_21` & `FA_CHURN_ISO` (`20ce4c2`):**
  - `FA_PACK_21`: `1`=exact 2.1.28 tight slots (`464 B` for `Pipe`/`AsteroidCollector`, `624 B` for `Loader`/`Lab`), `2`=targeted `256 -> 320 B` odd-64B anti-aliasing for `Asteroid`/`LogisticCell`, `3`=both.
  - `FA_CHURN_ISO`: `1`=Zone-1 tail slice isolation + 4-page slab cap for churn arenas, `2`=Zone-1 + disable `next_fit` + aggressive empty-slab recycle.
- **Idea 7 — `FA_REPACK` (`1999d43`):** Single-pass, per-surface online linear repacking of strictly POD `Inventory::data` arrays (`item == nullptr`, valid owner, 8-byte `new[]` cookie preserved) at the start of `EntityOrderList::update` (`1`=entity-major, `2`=field-grouped).
- **Idea 8 — `FA_SCOUT` (`1999d43`):** PDB-guided surgical entity prefetcher with auto-calibrated `Inventory::data` and non-constant 1-hop/2-hop child chasing (`1`=surgical `PREFETCHT2`, `2`=children-only `PREFETCHT2`, `3`=full surgical `PREFETCHT0`, `4`=hot-entity-list-filtered `PREFETCHT2`). Optional `FA_SCOUT_LEAD_KB` (default `512`) and `FA_SCOUT_CPU` (default auto L3 peer).
