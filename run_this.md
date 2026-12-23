# Patch 3 verification handoff

Run from the repository root on Linux x86-64. **Do not run benchmarks.** Report the commit, compiler, pass counts, and the first failing assertion with its log.

## Local checks

```bash
set -e
gcc -Wall -Wextra -Werror -Wvla -fsyntax-only factorio_alloc.c
make -j2 all portable
# This Fedora workspace has local test dependencies. Elsewhere use the system toolchain.
deps="$PWD/tests/build/test-deps/usr"
if [[ -f "$deps/lib64/libubsan.so" && -f "$deps/lib/gcc/x86_64-redhat-linux/16/libstdc++.a" ]]; then
    export LD_LIBRARY_PATH="$deps/lib64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export CC="gcc -B$deps/lib64/" CXX="g++ -B$deps/lib/gcc/x86_64-redhat-linux/16/"
fi
make -C tests -j4 all
bash tests/check_prologue.sh libfactorio_alloc.so libfactorio_alloc_portable.so
bash tests/run.sh quick
python3 -B -m unittest discover -s tools
for lib in clang ubsan; do
    for test in decoder_patch detours_cb_tl; do
        FA_POOL_GB=-1 FA_FORCE_INIT=1 LD_PRELOAD="$PWD/tests/build/libfa_$lib.so" tests/build/$test
    done
    FA_TEST_LIB_PATH="$PWD/tests/build/libfa_$lib.so" python3 -B tests/pgsp_pipeline.py
done
```

The [test build](tests/README.md#builds) needs static libstdc++ and GCC's UBSan runtime. Check `tests/build/logs/` for quick-suite failures.

- Inspect `fa_cbm_update_full_nta_early_write` and `fa_cbm_update_full_nta_early` with `objdump -d --disassemble=<name> <library>` on native and portable builds. Expect fixed frames and no runtime hint selection. At each Stage 0 site, including warm-up, expect one `cmp` and two `cmovae` instructions for the wire pair. The previous-type guard still branches. The write worker replaces the final `+0x1c0` read with `prefetchw`.
- `detours_cb_tl` covers CPU and layout gating, paired fallback when either predicted field falls outside the pool, ring wraparound, mixed classes and exactly-once visits across both batch sizes and all three windows. `pgsp_pipeline.py` compares traces and profiles across CB modes after a menu map.

## Comparison plan for separate authorization

**Leave this section pending until the user authorizes benchmarks.** Use the same Patch 3 build for all arms. On the i7-12700KF and Ryzen 5 5500, start with `abucnasty` and `ammo`. Plan three repetitions of 2,000 ticks per configuration. Set `FA_STATS=1 FA_CB_OPT=2` and keep Scout, TL and PGSP off. Get a separate checksum reference with `FA_CB_OPT=0` for each host and save.

**Interleave the old full NTA baseline B** as `B → candidate 1 → B → candidate 2 → B → … → B` in every repetition. Rotate candidate order. Explicitly set both switches because both now default to 1.

| Arm | `FA_CB_EARLY` | `FA_CB_PREFETCHW` | `FA_CB_BATCH` | `FA_CB_D1` / `FA_CB_D2` / `FA_CB_D3` |
| --- | --- | --- | --- | --- |
| B | 0 | 0 | 64 | 16/10/4 |
| State write only | 0 | 1 | 64 | 16/10/4 |
| Early wires only | 1 | 0 | 64 | 16/10/4 |
| Both hints, six combinations | 1 | 1 | 64 and 128 | 16/10/4, 16/10/6 and 20/12/6 at each batch size |

Capture `[FA DISCOVER]` and the final `[FA]` line for each run. Verify the batch, distances, `on=1`, [effective hints](PREFETCHING.md#mode-2-prefetch-hints) `cbearly` and `cbw`, and the decoded state offset. Label fallbacks separately. Stop on any checksum mismatch.

Report each repetition's UPS, ms/tick, `controlBehaviorUpdate`, `entityUpdate` and checksum. Calculate deltas against the mean of the two neighboring B runs. Compare batches at fixed distances. If a different batch or window wins, repeat it with early hints disabled to isolate their contribution. Save a new results file and leave previous reports intact.

Capture `cycles` and `L1-dcache-loads` (`Cycles` and `L1Loads`) with `perf stat` for each repetition, including B. At batch 64 and `16/10/4`, compare early wires alone with B and both hints with state writes alone. Stage 1 still prefetches the fields six items after Stage 0 to cover type changes. If early hints leave UPS flat or slower, flag the repeated wire hints for follow-up. These counters alone cannot identify duplicate prefetches.

## Interactive checks with Factorio available

1. Use a fresh output path per run. Set `FA_STATS=1 FA_PGSP_RECORD=<path> FA_PGSP_TRACE=3` and preload the native library. On 2.0.77 and 2.1.28, leave the menu simulation running for over 1,050 ticks, then load a circuit-heavy save. Play past tick 1,050 after loading and quit directly from the save. Check `mapload=1`, the recording clock, and a nonempty profile and trace. Repeat with a direct load.
2. Compare `FA_CB_OPT=0` and `2` with the same save and startup sequence. Check `cbm=1`, detour `on=1` in mode 2, and primary CB visits (consumer 256, wave 2) in both traces. Verify a second load restarts sampling. On 1.1, expect the transport clock and no CB detour.
3. In a fresh process, unset recording and use `FA_PGSP_REPLAY=<path>` with the same build, mods and startup sequence. Report matched and completed arena counts and any simulation checksum differences. See [map selection](PGSP.md#choosing-the-map).
