# Verification handoff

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
    FA_TEST_LIB_PATH="$PWD/tests/build/libfa_$lib.so" python3 -B tests/pgsp_pipeline.py
done
for i in {1..5}; do
    FA_POOL_GB=-1 FA_FORCE_INIT=1 LD_PRELOAD="$PWD/tests/build/libfa_test.so" \
        tests/build/thread_churn 20000
done
```

The [test build](tests/README.md#builds) needs static libstdc++ and GCC's UBSan runtime. Check `tests/build/logs/` for quick-suite failures.

- `thread_churn` must return to the original thread count after all detached workers exit.
- Inspect `objdump -d --disassemble=fa_cbm_update libfactorio_alloc.so`. Check for a fixed stack frame and separate body prefetch paths with the mode check outside the per-item loops.
- `detours_cb_tl` must visit each item once across both wire layouts, disconnected wires, short tails and distances 31, 32 and 127.
- `pgsp_pipeline.py` must discard an exhausted menu window, preserve allocation ordinals, produce identical profiles and traces for CB modes 0–3 and preserve an existing profile on exit before a load.
- `sym_tier_layout` must keep surface sharding off during recording.

## Interactive checks with Factorio available

1. Use a fresh output path per run. Set `FA_STATS=1 FA_PGSP_RECORD=<path> FA_PGSP_TRACE=3` and preload the native library. On 2.0.77 and 2.1.28, leave the menu simulation running for over 1,050 ticks, then load a circuit-heavy save. Play past tick 1,050 after loading and quit directly from the save. Check `mapload=1`, the recording clock, and a nonempty profile and trace. Repeat with a direct load.
2. Compare `FA_CB_OPT=0` and `2` with the same save and startup sequence. Check `cbm=1`, detour `on=1` in mode 2, and primary CB visits (consumer 256, wave 2) in both traces. Verify a second load restarts sampling. On 1.1, expect the transport clock and no CB detour.
3. In a fresh process, unset recording and use `FA_PGSP_REPLAY=<path>` with the same build, mods and startup sequence. Report matched and completed arena counts and any simulation checksum differences. See [map selection](PGSP.md#choosing-the-map).

Leave performance comparisons pending separate authorization. The suggested saves are `abucnasty` and `ammo` on Ryzen 5 5500 and i7-12700KF.
