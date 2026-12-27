#!/usr/bin/env bash
# Optional Factorio 2.1.28 correctness check. No installed config, saves or mods.
set -eu
ulimit -c 0
binary=$(realpath "${1:?pass the path to bin/x64/factorio}")
data=$(realpath "$(dirname "$binary")/../../data")
script_dir=$(cd "$(dirname "$0")" && pwd)
library=$(realpath "${2:-$script_dir/../libfactorio_alloc.so}")
cd "$script_dir"
test -x "$binary" && test -r "$library" || { echo "Missing binary or library" >&2; exit 1; }
mkdir -p build
work=$(mktemp -d "$PWD/build/factorio.XXXXXXXX")
echo "Scenario files and logs in $work"

scenario() {
    local dir="$work/$1"
    shift
    mkdir -p "$dir/mods" "$dir/scenarios"
    cp -R scenarios/allocator "$dir/scenarios/"
    printf '[path]\nread-data=%s\nwrite-data=%s\n[other]\nenable-crash-log-uploading=false\n' \
        "$data" "$dir" > "$dir/config.ini"
    if ! timeout 120 env -i HOME="$dir" PATH="$PATH" "$@" "$binary" \
        -c "$dir/config.ini" --mod-directory "$dir/mods" \
        --test-scenario allocator --test-ticks 2300 >"$dir/run.log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$dir/run.log"; then
        tail -n 25 "$dir/run.log"
        exit 1
    fi
    test "$(wc -l < "$dir/script-output/state.txt")" -eq 220
    if [[ "$dir" != "$work/native" ]]; then
        for file in state.txt sectors.txt; do
            cmp "$work/native/script-output/$file" "$dir/script-output/$file"
        done
    fi
}

scenario native
opts=(LD_PRELOAD="$library" FA_POOL_GB=-1 FA_ALL_OPT=1 FA_STATS=2)
scenario all "${opts[@]}" FA_EN_WINDOW_MIN=256
log="$work/all/run.log"
for pattern in 'all=1 en=1\(on=1\) ensp=1\(on=1,th=25\) enw=1\(on=1,min=256\)' \
               'eol=2\(n=8\) radar=1\(on=1\) rscan=4\(on=1\)' \
               'dispatches=[1-9][0-9]* .*desync=0 miss=0' 'replay_g=[1-9]'; do
    grep -Eq "$pattern" "$log" || { echo "Expected $pattern in $log" >&2; exit 1; }
done
scenario verify "${opts[@]}" FA_SYM=0 FA_EN_OPT=3 FA_EN_SPARSE=2 FA_EN_WINDOW=3 \
    FA_EN_WINDOW_MIN=1 FA_EN_SPARSE_THRESH=101 FA_EOL_OPT=3
log="$work/verify/run.log"
for pattern in 'en=3\(on=1\) ensp=2\(on=1,th=100\) enw=3\(on=1,min=256\) eol=3\(n=8\)' \
               'diag_g=[1-9][0-9]*.*mismatch=0 ' 'desync=0 miss=0 shadow=\[chk=[1-9][0-9]*,mm=0\]'; do
    grep -Eq "$pattern" "$log" || { echo "Expected $pattern in $log" >&2; exit 1; }
done
scenario lab "${opts[@]}" FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=0 FA_HUGE_TEXT=0 \
    FA_CB_OPT=0 FA_EOL_MASK=8 FA_RADAR_OPT=0 FA_RADAR_SCAN=0
grep -Fq 'all=1 en=0(on=0) ensp=0(on=0,th=25) enw=0(on=0,min=4096) eol=2(n=1) radar=0(on=0) rscan=0(on=0)' \
    "$work/lab/run.log" || { echo "Unexpected override flags in $work/lab/run.log" >&2; exit 1; }
echo "PASS Factorio scenario, 220 state samples and sector events match"
