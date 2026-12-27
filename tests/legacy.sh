#!/usr/bin/env bash
# Older headless releases have no --test-scenario. Use a private, loopback-only
# server and stop it through the console once Lua confirms the last sample.
set -eu
ulimit -c 0
binary=$(realpath "${1:?pass the path to bin/x64/factorio}")
data=$(realpath "$(dirname "$binary")/../../data")
cd "$(dirname "$0")"
library=$(realpath "${2:-../libfactorio_alloc.so}")
test -r "$library"
case $("$binary" --version) in
    *"Version: 1.1."*) poles=true; lists=6 ;;
    *"Version: 2.0."*) poles=false; lists=8 ;;
    *) echo "Use factorio.sh on releases with --test-scenario" >&2; exit 1 ;;
esac
mkdir -p build
work=$(mktemp -d "$PWD/build/legacy.XXXXXXXX")
echo "Scenario files and logs in $work"
sed -E 's/("(public|lan|auto_pause|require_user_verification)" *: *)true/\1false/g' \
    "$data/server-settings.example.json" >"$work/server.json"

scenario() {
    local dir="$work/$1" port=$((20000 + RANDOM)) pid
    shift
    mkdir -p "$dir/mods" "$dir/scenarios/allocator"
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
        if grep -q 'Allocator scenario passed' "$dir/run.log"; then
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
    test -s "$dir/script-output/sectors.txt"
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
        FA_EOL_OPT=3 FA_EOL_MASK=$((1 << bit)) "$binary" --version >"$work/mask-$bit.log" 2>&1
    grep -Fq "eol=3(n=$expected)" "$work/mask-$bit.log"
done

scenario native
opts=(LD_PRELOAD="$library" FA_POOL_GB=-1 FA_ALL_OPT=1 FA_STATS=2 FA_EN_WINDOW_MIN=256)
scenario all "${opts[@]}"
grep -Fq "en=1(on=1)" "$work/all/run.log"
grep -Fq "radar=1(on=1)" "$work/all/run.log"
grep -Eq "dispatches=[1-9].*desync=0 miss=0" "$work/all/run.log"
grep -Eq "replay_g=[1-9]" "$work/all/run.log"
grep -Eq "gd_zero=[0-9]+/[1-9][0-9]* ud_skip=[0-9]+/[1-9]" "$work/all/run.log"
grep -Fq "eol=2(n=$lists)" "$work/all/run.log"
scenario verify "${opts[@]}" FA_EN_OPT=3 FA_EN_SPARSE=2 FA_EN_WINDOW=3 FA_EOL_OPT=3 FA_RADAR_OPT=2 FA_RADAR_SCAN=0
grep -Fq "en=3(on=1)" "$work/verify/run.log"
grep -Eq "FA RADAR.*calls=[1-9].*mismatch=0 " "$work/verify/run.log"
grep -Eq "dispatches=[1-9].*shadow=\\[chk=[1-9][0-9]*,mm=0\\]" "$work/verify/run.log"
grep -Eq "diag_g=[1-9].*mismatch=0 " "$work/verify/run.log"
grep -Fq "eol=3(n=$lists)" "$work/verify/run.log"
echo "PASS legacy Factorio scenario, 220 state samples and sector events match"
