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
    local mod="$dir/mods/allocator-test_0.0.1"
    mkdir -p "$mod" "$dir/scenarios"
    printf '%s\n' '{"name":"allocator-test","title":"Allocator test","author":"test","version":"0.0.1","factorio_version":"2.1"}' >"$mod/info.json"
    cat >"$mod/data.lua" <<'LUA'
-- Two extra radii cover a fully charted area and native fallback.
for _, radius in ipairs{1, 25} do
  local radar = table.deepcopy(data.raw.radar.radar)
  radar.name = "allocator-radar-" .. radius
  radar.max_distance_of_nearby_sector_revealed = 1
  radar.max_distance_of_sector_revealed = radius
  data:extend{radar}
end
LUA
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
    test "$(wc -l < "$dir/script-output/sectors.txt")" -eq 8
    if [[ "$dir" != "$work/native" ]]; then
        for file in state.txt sectors.txt; do
            cmp "$work/native/script-output/$file" "$dir/script-output/$file"
        done
    fi
}

# Check each mask independently so an extra patch cannot hide a missing one.
for bit in {0..7}; do
    env -i HOME="$work" PATH="$PATH" LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=1 \
        FA_ALL_OPT=0 FA_EOL_OPT=3 FA_EOL_MASK=$((1 << bit)) "$binary" --version >"$work/mask-$bit.log" 2>&1
    grep -Fq 'eol=3(n=1)' "$work/mask-$bit.log"
done

scenario native
opts=(LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=2)
scenario all "${opts[@]}" FA_EN_WINDOW_MIN=256
log="$work/all/run.log"
cb=1
if grep -q '^vendor_id.*AuthenticAMD' /proc/cpuinfo; then cb=2; fi
grep -Fq "cb=$cb(b=64,16/10/4,on=1)" "$log"
for pattern in 'all=1 en=1\(on=1\) ensp=1\(on=1,th=25\) enw=1\(on=1,min=256\)' \
               'eol=2\(n=8\) radar=1\(on=1\) rscan=4\(on=1\)' \
               'dispatches=[1-9][0-9]* .*desync=0 miss=0' 'replay_g=[1-9]'; do
    grep -Eq "$pattern" "$log" || { echo "Expected $pattern in $log" >&2; exit 1; }
done
scenario verify "${opts[@]}" FA_SYM=0 FA_EN_OPT=3 FA_EN_SPARSE=2 FA_EN_WINDOW=3 \
    FA_EN_WINDOW_MIN=1 FA_EN_SPARSE_THRESH=101 FA_EOL_OPT=3 FA_RADAR_OPT=2 FA_RADAR_SCAN=2
log="$work/verify/run.log"
for pattern in 'en=3\(on=1\) ensp=2\(on=1,th=100\) enw=3\(on=1,min=256\) eol=3\(n=8\)' \
               'FA RADAR\] calls=[1-9].*mismatch=0 ' \
               'FA RADAR_SCAN\] total=8 elig=7 rej=\(rad=1,.*holes=[1-6] .*mism=\(ord=0,col=0\) tid=0 unp=0 ' \
               'diag_g=[1-9][0-9]*.*mismatch=0 ' 'desync=0 miss=0 shadow=\[chk=[1-9][0-9]*,mm=0\]'; do
    grep -Eq "$pattern" "$log" || { echo "Expected $pattern in $log" >&2; exit 1; }
done
scenario lab "${opts[@]}" FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=0 FA_HUGE_TEXT=0 \
    FA_CB_OPT=0 FA_EOL_MASK=8 FA_RADAR_OPT=0 FA_RADAR_SCAN=0
grep -Fq 'all=1 en=0(on=0) ensp=0(on=0,th=25) enw=0(on=0,min=4096) eol=2(n=1) radar=0(on=0) rscan=0(on=0)' \
    "$work/lab/run.log" || { echo "Unexpected override flags in $work/lab/run.log" >&2; exit 1; }
for mode in 1 3 5; do
    scenario "scan-$mode" LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=2 FA_ALL_OPT=0 FA_SYM=0 FA_RADAR_SCAN="$mode"
    grep -Fq "radar=0(on=0) rscan=$mode(on=1)" "$work/scan-$mode/run.log"
done
scenario bmi2 LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=2 FA_ALL_OPT=0 FA_RADAR_OPT=1
grep -Fq "radar=1(on=1) rscan=0(on=0)" "$work/bmi2/run.log"
scenario key "${opts[@]}" FA_RADAR_OPT=3 FA_RADAR_SCAN=0 FA_EN_OPT=0 FA_EN_WINDOW=5 FA_EN_WINDOW_MIN=256 FA_EN_SPARSE=0
grep -Fq "radar=3(on=1) rscan=0(on=0)" "$work/key/run.log"
grep -Eq "helpers=3 .*dispatches=[1-9]" "$work/key/run.log"
echo "PASS Factorio scenario, 220 state samples and sector events match"
