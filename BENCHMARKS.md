# Benchmarks

All benchmarks were run on the same server (`rsttls@192.168.1.130`: AMD Ryzen 5 5500 Zen 3, 6C/12T, 16 MiB L3, 15 GiB RAM, `6 × 1 GiB` static HugeTLB, Fedora 45 / Linux `7.3.6-3.cachyserver1.fc45.x86_64`) with `free_hugepages == 6` verified before and after every run and 100% identical simulation checksums across all compared configs.

See [README.md](README.md) for the core allocator, [PGSP.md](PGSP.md) for PGSP v2, and [PREFETCHING.md](PREFETCHING.md) for `FA_SCOUT` and `FA_CB_OPT`.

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
