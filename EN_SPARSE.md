# `FA_EN_SPARSE` — Sparse Full-Power Energy Updates

Standalone branch off `RC` (`4e907df`). Includes the `FA_EN_OPT` dense AVX2 fallback and adds opt-in `FA_EN_SPARSE` (`0..3`, default `0`) plus `FA_EN_SPARSE_THRESH` (`1..100`, default `25`).

## How it works

1. Wraps `ElectricNetworkManager::update(uint32_t)` to scope a per-thread, `mmap`-backed pending-group hash table and compact 32-bit change log (`(block_index << 4) | changed_lane_mask`).
2. During `ElectricSourceGroup::getDemand()`, predicts factor-1.0 changed lanes in registers using native x86 FP operand order (`maxpd(0, buf - drain)`, `minpd(bsz, t2 + limit)`).
3. During `ElectricSourceGroup::useDemand()`, when `factor == 1.0` and all parameters match within the same owning update and changed blocks `<= FA_EN_SPARSE_THRESH`, replays only changed blocks/lanes with `prefetch` 20 entries ahead instead of rereading the entire source array. Falls back to dense `FA_EN_OPT` otherwise.
4. Modes: `1` = sparse replay with prefetch, `2` = diagnostic verify (`verify_mismatch` check, always runs dense), `3` = sparse replay without prefetch.

## Benchmark Justification (Factorio 2.1.28)

### Stage A — Intel Diagnostic & Correctness Probe (`1×300`, 4 saves, `FA_STATS=2`)
- Session: `20261226T093215Z-692a68f9c640`
- **Checksums:** 100% match (`clux=4111175224`, `abucnasty=1547662711`, `ammo=2780132466`, `8M-prom=2211418518`).
- **Verification (`FA_EN_SPARSE=2`):** `verify_mismatch=0`, `dup=0`, `unc=0`, `fb_param=0` across all 4 saves (**333,288 groups / 48,213,272 4-wide blocks**).
- **Replay coverage (`FA_EN_SPARSE=1`, `th=25`):**
  - `clux-5M-prom-106`: `71.2%` blocks replayed (`7.5%` changed) → `+1.05%` UPS
  - `dmb_abucnasty_2026_08_28`: `87.7%` blocks replayed (`2.9%` changed) → **`+6.78%`** UPS
  - `mrx8024-8M-ammo`: `88.5%` blocks replayed (`4.4%` changed) → **`+4.94%`** UPS
  - `mrx8024-8M-prom`: `73.3%` blocks replayed (`7.2%` changed) → `+1.29%` UPS
  - Intel geomean: **`+3.49%`** on top of `HT=2 CB=1 EN=1 EOL=2`.

### Stage B — `CB_OPT=1` 4-Config Screen (`2×1500`, `abucnasty` + `ammo`, `FA_STATS=0`, both hosts)
- Session: `20261226T093650Z-a063b6d9ce21` (`16/16` per host, checksums match: `abucnasty=1560402840`, `ammo=1524464054`)

| Config | AMD Geomean | AMD `abucnasty` / `ammo` | Intel Geomean | Intel `abucnasty` / `ammo` |
|---|---:|---|---:|---|
| `CB_OPT=1 HT=2` (RC) | `+0.00%` | `90.30 / 103.24` | `+0.00%` | `136.00 / 160.23` |
| `CB_OPT=1 HT=2 EN_SPARSE=1` | **`+4.34%`** | `+5.56% / +3.13%` | **`+3.65%`** | `+4.79% / +2.52%` |
| `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2` | `+5.58%` | `+6.96% / +4.22%` | `+2.03%` | `+2.49% / +1.58%` |
| `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1` | **`+8.21%`** | **`+8.37% / +8.04%`** | **`+5.34%`** | **`+6.59% / +4.10%`** |

- Incremental gain over `HT=2 CB=1 EN=1 EOL=2`: **AMD `+2.49%`**, **Intel `+3.24%`**.

### AMD `CB_OPT=2` Confirmation (`2×1500`, `abucnasty` + `ammo`, `FA_STATS=0`)
- Session: `20261226T094903Z-8895cb968e39` (`16/16`, checksums match: `abucnasty=1560402840`, `ammo=1524464054`)

| Config | AMD Geomean | AMD `abucnasty` / `ammo` |
|---|---:|---|
| `CB_OPT=2 HT=2` | `+0.00%` | `90.51 / 102.27` |
| `CB_OPT=2 HT=2 EN_SPARSE=1` | **`+5.13%`** | `+4.92% / +5.33%` |
| `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2` | `+6.60%` | `+6.93% / +6.27%` |
| `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1` | **`+8.47%`** | **`+8.45% / +8.49%`** |

- Incremental gain over `HT=2 CB=2 EN=1 EOL=2`: **AMD `+1.75%`**.
