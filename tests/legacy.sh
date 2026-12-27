#!/usr/bin/env bash
# Older headless releases have no --test-scenario. Use a private, loopback-only
# server and stop it through the console once Lua confirms the last sample.
set -eu
ulimit -c 0
binary=$(realpath "${1:?pass the path to bin/x64/factorio}")
data=$(realpath "$(dirname "$binary")/../../data")
script_dir=$(cd "$(dirname "$0")" && pwd)
library=$(realpath "${2:-$script_dir/../libfactorio_alloc.so}")
test -r "$library" || { echo "Missing library $library" >&2; exit 1; }
cd "$script_dir"
case $("$binary" --version) in
    *"Version: 1.1."*) poles=true; lists=6; series=1.1 ;;
    *"Version: 2.0."*) poles=false; lists=8; series=2.0 ;;
    *"Version: 2.1."*)
        if "$binary" --help | grep -q -- --test-scenario; then
            echo "Use factorio.sh on releases with --test-scenario" >&2
            exit 1
        fi
        poles=false; lists=8; series=2.1 ;;
    *) echo "Unrecognized Factorio release" >&2; exit 1 ;;
esac
mkdir -p build
work=$(mktemp -d "$PWD/build/legacy.XXXXXXXX")
echo "Scenario files and logs in $work"
sed -E 's/("(public|lan|auto_pause|require_user_verification)" *: *)true/\1false/g' \
    "$data/server-settings.example.json" >"$work/server.json"

scenario() {
    local dir="$work/$1" port=$((20000 + RANDOM)) pid
    shift
    local mod="$dir/mods/allocator-test_0.0.1"
    mkdir -p "$mod" "$dir/scenarios/allocator"
    printf '{"name":"allocator-test","title":"Allocator test","author":"test","version":"0.0.1","factorio_version":"%s"}\n' \
        "$series" >"$mod/info.json"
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
    {
        echo "local server_test, legacy_poles = true, $poles"
        if [[ $poles == true ]]; then echo "local storage = global"; fi
        cat scenarios/allocator/control.lua
    } >"$dir/scenarios/allocator/control.lua"
    printf '[path]\nread-data=%s\nwrite-data=%s\n[other]\nenable-crash-log-uploading=false\n' \
        "$data" "$dir" > "$dir/config.ini"
    mkfifo "$dir/console"
    exec 3<>"$dir/console"
    timeout -k 5 90 env -i HOME="$dir" PATH="$PATH" "$@" "$binary" \
        -c "$dir/config.ini" --mod-directory "$dir/mods" \
        --server-settings "$work/server.json" --bind "127.0.0.1:$port" \
        --start-server-load-scenario allocator <&3 >"$dir/run.log" 2>&1 &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        if [[ -f $dir/run.log ]] && grep -q 'Allocator scenario passed' "$dir/run.log"; then
            echo /quit >&3
            break
        fi
        sleep 0.1
    done
    exec 3>&-
    if ! wait "$pid" || ! grep -q 'Allocator scenario passed' "$dir/run.log"; then
        grep -Ei 'error|failed|assertion|stack traceback' "$dir/run.log" | tail -6 >&2
        exit 1
    fi
    test "$(wc -l < "$dir/script-output/state.txt")" -eq 220
    test "$(wc -l < "$dir/script-output/sectors.txt")" -eq 8
    if [[ $dir != "$work/native" ]]; then
        for file in state.txt sectors.txt; do
            cmp "$work/native/script-output/$file" "$dir/script-output/$file"
        done
    fi
}

# Check list selection separately so a wrong extra site cannot mask a missing one.
for bit in {0..7}; do
    expected=1
    if [[ $poles == true && ($bit == 4 || $bit == 6) ]]; then expected=0; fi
    env -i HOME="$work" PATH="$PATH" LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=1 \
        FA_ALL_OPT=0 FA_EOL_OPT=3 FA_EOL_MASK=$((1 << bit)) "$binary" --version >"$work/mask-$bit.log" 2>&1
    grep -Fq "eol=3(n=$expected)" "$work/mask-$bit.log"
done

scenario native
opts=(LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=2 FA_EN_WINDOW_MIN=256)
scenario all "${opts[@]}"
if [[ $poles == false ]]; then
    cb=1
    if grep -q '^vendor_id.*AuthenticAMD' /proc/cpuinfo; then cb=2; fi
    grep -Fq "cb=$cb(b=64,16/10/4,on=1)" "$work/all/run.log"
fi
grep -Fq "all=1 en=1(on=1)" "$work/all/run.log"
grep -Fq "en:layout=mapping,gd=1,ud=1,enm=0,win=1" "$work/all/run.log"
grep -Fq "radar:layout=vector" "$work/all/run.log"
grep -Fq "radar=1(on=1) rscan=4(on=1)" "$work/all/run.log"
grep -Eq "dispatches=[1-9].*desync=0 miss=0" "$work/all/run.log"
grep -Eq "replay_g=[1-9]" "$work/all/run.log"
grep -Eq "gd_zero=[0-9]+/[1-9][0-9]* ud_skip=[0-9]+/[1-9]" "$work/all/run.log"
grep -Fq "eol=2(n=$lists)" "$work/all/run.log"
scenario verify "${opts[@]}" FA_EN_OPT=3 FA_EN_SPARSE=2 FA_EN_WINDOW=3 FA_EOL_OPT=3 FA_RADAR_OPT=2 FA_RADAR_SCAN=2
grep -Fq "en=3(on=1)" "$work/verify/run.log"
grep -Eq "FA RADAR.*calls=[1-9].*mismatch=0 " "$work/verify/run.log"
grep -Eq "dispatches=[1-9].*shadow=\\[chk=[1-9][0-9]*,mm=0\\]" "$work/verify/run.log"
grep -Eq "diag_g=[1-9].*mismatch=0 " "$work/verify/run.log"
grep -Fq "eol=3(n=$lists)" "$work/verify/run.log"
grep -Eq "total=8 elig=7 checked=7 holes=[1-6] selected=[1-6]" "$work/verify/run.log"
grep -Fq "mism=(ord=0,col=0)" "$work/verify/run.log"
for mode in 1 3 5; do
    scenario "scan-$mode" LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=2 FA_ALL_OPT=0 FA_SYM=0 FA_RADAR_SCAN="$mode"
    grep -Fq "radar=0(on=0) rscan=$mode(on=1)" "$work/scan-$mode/run.log"
done
scenario bmi2 LD_PRELOAD="$library" FA_POOL_GB=-1 FA_STATS=2 FA_ALL_OPT=0 FA_RADAR_OPT=1
grep -Fq "radar=1(on=1) rscan=0(on=0)" "$work/bmi2/run.log"
scenario key "${opts[@]}" FA_RADAR_OPT=3 FA_RADAR_SCAN=0 FA_EN_OPT=0 FA_EN_WINDOW=5 FA_EN_SPARSE=0
grep -Fq "radar=3(on=1) rscan=0(on=0)" "$work/key/run.log"
grep -Eq "helpers=3 .*dispatches=[1-9]" "$work/key/run.log"
echo "PASS legacy Factorio scenario, 220 state samples and sector events match"
