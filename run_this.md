# Patch 2 verification handoff

Run from the repository root on Linux x86-64. **Do not run benchmarks.** Report the commit, compiler, pass counts, and the first failing assertion with its log.

## Local checks

```bash
set -e
gcc -Werror=vla -fsyntax-only factorio_alloc.c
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

- Inspect `objdump -d --disassemble=fa_cbm_update` on both libraries. Check for fixed stack allocation, per-batch profile selection, and separate NTA, T0, T1 and PREFETCHW paths.
- `decoder_patch` must reject partial or out-of-range state stores without losing valid wire fields. `detours_cb_tl` must visit every item once and finish each batch and worker across all profiles and write masks.
- `pgsp_pipeline.py` checks effective options, trace and profile equality across CB modes, and sampling after a menu map.

## Comparison plan for separate authorization

**Leave this section pending until the user authorizes benchmarks.** Use the same build and save for each comparison. Plan three repetitions of 2,000 ticks per configuration on the remote hosts. Test `abucnasty` and `ammo` with `FA_STATS=1 FA_CB_OPT=2 FA_CB_BATCH=64`. Keep Scout, TL and PGSP off. Include the default allocator with CB off as a checksum reference. Repeat the mode 2 baseline in the same session. The hotfix report only measured mode 2.

| Host | `FA_CB_PROFILE` | `FA_CB_PREFETCHW` | `FA_CB_D1` / `FA_CB_D2` / `FA_CB_D3` |
| --- | --- | --- | --- |
| i7-12700KF | 0, 1, 2, 3 | 0 | Each profile at 16/10/4, 10/6/3 and 8/5/2 |
| Ryzen 5 5500 | 0 | 0, 1, 2, 3 | 16/10/4 |

Check [profile meanings](PREFETCHING.md#experimental-cb-profiles). Capture the final `[FA]` flags line in addition to `[FA DISCOVER]`. Require `on=1` for mode 2. Flag any `cbprof` or `cbw` fallback and exclude it from the intended comparison. Report per-repetition UPS, ms/tick, `controlBehaviorUpdate`, and checksums. Compare each variant to mode 2 with both flags zero and distances 16/10/4. Stop on any checksum mismatch. Keep the existing results files intact.

## Interactive checks with Factorio available

1. Use a fresh output path per run. Set `FA_STATS=1 FA_PGSP_RECORD=<path> FA_PGSP_TRACE=3` and preload the native library. On 2.0.77 and 2.1.28, leave the menu simulation running for over 1,050 ticks, then load a circuit-heavy save. Play past tick 1,050 after loading and quit directly from the save. Check `mapload=1`, the recording clock, and a nonempty profile and trace. Repeat with a direct load.
2. Compare `FA_CB_OPT=0` and `2` with the same save and startup sequence. Check `cbm=1`, detour `on=1` in mode 2, and primary CB visits (consumer 256, wave 2) in both traces. Verify a second load restarts sampling. On 1.1, expect the transport clock and no CB detour.
3. In a fresh process, unset recording and use `FA_PGSP_REPLAY=<path>` with the same build, mods and startup sequence. Report matched and completed arena counts and any simulation checksum differences. See [map selection](PGSP.md#choosing-the-map).
