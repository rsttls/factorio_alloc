# `FA_EN_WINDOW` — Standalone Parallel Electric Demand Window Branch

This branch is cut directly off `RC` (`4e907df`) and includes the self-contained electric network optimization stack (`FA_EN_OPT` + `FA_EN_SPARSE` + `FA_EN_WINDOW`).

## Flags
- `FA_EN_WINDOW=1` — **Recommended.** Mode B network-scoped 2-way LPT parallel `ElectricSourceGroup::getDemand` window bridge (1 persistent futex-parked helper thread).
- `FA_EN_WINDOW_MIN=4096` — Minimum total sources per Mode B window to dispatch in parallel (default `4096`).
- `FA_EN_WINDOW=2` — Read-only window/independence diagnostic probe (`FA_STATS=2`).
- `FA_EN_WINDOW=3` — 2-way LPT + live bitwise shadow verifier (`FA_STATS=2`).
- `FA_EN_WINDOW=4/5` — 3-way / 4-way LPT (2 / 3 helpers; regressed on 12700KF due to bandwidth contention).
- Requires `FA_EN_OPT=1` (and recommended with `FA_EN_SPARSE=1`).

## Determinism & Safety
- All `ElectricNetworkManager::update` offsets, intrusive node delta (`-24`), membership dedup offsets, and priority jump table (`0xee4d70`, `prio_gd_mask=0x3`, `prio_nocall_mask=0xec`) are dynamically discovered and machine-code verified.
- Only the single worker thread winning Factorio's `xchg [mgr+0x90], 1` claim executes window discovery/dispatch.
- Helper threads are stateless, never allocate, never write to game memory, match owner MXCSR, preserve exact IEEE-754 accumulation order, and park immediately on futex at manager exit (`phase_active=0`).
- **Bitwise shadow verification** (`20261226T204218Z-62a73621db19`, Intel `1×300`, all 4 saves): **`181,200` groups / `183.5M` sources verified with `0` mismatches, `0` desyncs, `0` misses**.

## Benchmarks (`2×1500`, `abucnasty` + `ammo`, `FA_STATS=0`)

### Stage B — Two-Host `CB_OPT=1` Screen (`20261226T205117Z-c20ba50cb885`, `32/32 complete`)

| Run | Config | AMD `abucnasty` / `ammo` | AMD Geomean | Intel `abucnasty` / `ammo` | Intel Geomean |
|---|---|---:|---:|---:|---:|
| `run0` | `HT=2 CB=1 EN=1` | `93.51 / 104.68` | `+0.00%` | `137.39 / 160.17` | `+0.00%` |
| `run1` | `HT=2 CB=1 EN=1 EN_WINDOW=1` | `93.67 / 105.35` | `+0.41%` | `137.41 / 160.09` | `-0.02%` |
| `run2` | `stack_cb1` (`EOL=2 ENSP=1 RADAR=1`) | `97.83 / 113.32` | `+6.42%` | `144.96 / 171.15` | `+6.18%` |
| `run3` | **`stack_cb1 + EN_WINDOW=1`** | **`98.09 / 114.74`** | **`+7.23%`** | **`146.06 / 172.12`** | **`+6.88%`** |

Incremental over `stack_cb1`: **AMD `+0.76%`** (`+0.27% / +1.25%`), **Intel `+0.66%`** (`+0.76% / +0.57%`).

### Stage C — AMD `CB_OPT=2` Confirmation (`20261226T210417Z-fc08bf26553b`, `16/16 complete`)

| Run | Config | AMD `abucnasty` / `ammo` | AMD Geomean |
|---|---|---:|---:|
| `run0` | `HT=2 CB=2 EN=1` | `93.28 / 105.00` | `+0.00%` |
| `run1` | `HT=2 CB=2 EN=1 EN_WINDOW=1` | `93.88 / 104.78` | `+0.21%` |
| `run2` | `stack_cb2` (`EOL=2 ENSP=1 RADAR=1`) | `97.57 / 114.73` | `+6.90%` |
| `run3` | **`stack_cb2 + EN_WINDOW=1`** | **`98.54 / 116.23`** | **`+8.13%`** |

Incremental over `stack_cb2`: **AMD `+1.15%`** (`+0.99% / +1.31%`).
