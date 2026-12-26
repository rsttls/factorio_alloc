# `FA_RADAR_OPT` — BMI2 `PDEP` Replacement for `Chart::beingProcessed`

Standalone branch off `RC` (`4e907df`). Adds opt-in `FA_RADAR_OPT` (`0..3`, default `0`).

## How it works

1. Replaces the 8-load `Util::mortonTable` lookup in `_ZNK5Chart14beingProcessedERK13ChunkPosition` (186 B, verified ABI `RDI=begin, RSI=end, EDX=x, ECX=y -> AL`) with two hardware BMI2 `PDEP` deposits (`0x5555555555555555` and `0xaaaaaaaaaaaaaaaa`) and an early `begin == end` check.
2. Validates the target function via `fa_decode_chart_being_processed()` (zero hardcoded VAs or offsets) and gates installation on CPUID `BMI2`.
3. Modes:
   - `FA_RADAR_OPT=1`: patches an 84 B zero-stack, position-independent BMI2 stub directly in place (fastest).
   - `FA_RADAR_OPT=2`: diagnostic `rdtsc` + exactness verifier via trampoline (prints `[FA RADAR]` stats with `FA_STATS=2`).
   - `FA_RADAR_OPT=3`: detour `jmp` to C BMI2 helper.

## Benchmark Justification (Factorio 2.1.28)

### Stage A — Intel Diagnostic & Mode Probe (`1×300`, `ammo` + `8M-prom`, `FA_STATS=2`)
- Session: `20261226T101107Z-7f9b9384a1d6`
- `radar:v=1(on=1,len=186)` co-active with `htext=2 cb=1 en=1 eol_opt=2(n=8) ensp=1(on=1,th=25)`.
- `mrx8024-8M-ammo`: `calls=20,624,400`, `empty=2,362`, `oob=18,684`, `hits=339,447`, **`mismatch=0`**, **`orig_cyc=47.4 → bmi2_cyc=19.8`** (2.39× faster per call).
- `mrx8024-8M-prom`: `calls=19,314,600`, `empty=2,523`, `oob=46,855`, `hits=705,918`, **`mismatch=0`**, **`orig_cyc=49.8 → bmi2_cyc=19.8`** (2.52× faster per call).
- Mode 1 (in-place): **`+1.68%`** geomean (`ammo +2.35%`, `8M-prom +1.02%`) vs Mode 3 (detour): `+1.44%` (`ammo +2.11%`, `8M-prom +0.78%`).

### Stage B — `CB_OPT=1` 4-Config Screen (`2×1500`, `ammo` + `8M-prom`, `FA_STATS=0`, both hosts)
- Session: `20261226T101445Z-35781500b0fd` (`16/16` per host)

| Run | Config | AMD Geomean | AMD `ammo` / `8M-prom` | Intel Geomean | Intel `ammo` / `8M-prom` |
|---|---|---:|---|---:|---|
| `run0` | `CB_OPT=1 HT=2` (RC) | `+0.00%` | `102.38 / 40.63` | `+0.00%` | `160.22 / 62.16` |
| `run1` | `CB_OPT=1 HT=2 RADAR_OPT=1` | **`+1.15%`** | `+1.51% / +0.79%` | **`+1.67%`** | `+2.50% / +0.85%` |
| `run2` | `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1` | `+5.78%` | `+7.96% / +3.64%` | `+3.38%` | `+4.20% / +2.58%` |
| `run3` | `CB_OPT=1 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1 RADAR_OPT=1` | **`+6.79%`** | **`+9.61% / +4.04%`** | **`+5.25%`** | **`+6.87% / +3.65%`** |

- Incremental gain over `run2`: **AMD `+0.96%`**, **Intel `+1.81%`**.

### Stage C — AMD `CB_OPT=2` Confirmation (`2×1500`, `ammo` + `8M-prom`, `FA_STATS=0`)
- Session: `20261226T102820Z-4653d698e7fa` (`16/16`)

| Run | Config | AMD Geomean | AMD `ammo` / `8M-prom` |
|---|---|---:|---|
| `run0` | `CB_OPT=2 HT=2` (RC) | `+0.00%` | `101.77 / 40.57` |
| `run1` | `CB_OPT=2 HT=2 RADAR_OPT=1` | **`+1.45%`** | `+1.90% / +0.99%` |
| `run2` | `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1` | `+7.38%` | `+10.97% / +3.90%` |
| `run3` | `CB_OPT=2 HT=2 EN_OPT=1 EOL_OPT=2 EN_SPARSE=1 RADAR_OPT=1` | **`+8.66%`** | **`+12.83% / +4.64%`** |

- Incremental gain over `run2`: **AMD `+1.19%`**.
