#!/usr/bin/env bash
# Every flag of FA_ALL_OPT=1 on its own, without the symbols the other ones ask for: it has to
# switch on, be documented with its value in the preset, and be named by a test.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
if (( !$# )); then
    echo "Usage: $0 /path/to/factorio [/path/to/another/factorio ...]" >&2
    exit 2
fi
repo=$(realpath "$(dirname "$0")/..")
lib=$(realpath "${FA_TEST_LIB:-$repo/libfactorio_alloc.so}")
[[ -f "$lib" ]] || { echo "Missing $lib" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
fail=0
bad() { echo "FAIL $*"; fail=1; }

# Flag and value, what it needs besides, what FA_STATS=1 shows, a unit test or game test about it
rows='
FA_HUGE_TEXT=2   | -                         | htext=2(        | huge_text
FA_CB_OPT=1      | -                         | cb=1(           | cb_startup
FA_CB_SKIP=3     | FA_CB_OPT=1               | cbsk=3(on=1)    | mark_hook
FA_CB_PREP=1     | FA_CB_OPT=1 FA_CB_SKIP=3  | cb_prep=1       | cb_settings.sh
FA_EN_OPT=1      | -                         | en=1(on=1,      | avx2_opts
FA_EN_SPARSE=1   | -                         | ensp=1(on=1,    | en_sparse
FA_EN_WINDOW=1   | -                         | enw=1(on=1)     | en_window
FA_EN_LAZY=3     | -                         | enlz=3(on=1)    | en_lazy
FA_EOL_OPT=2     | -                         | eol_opt=2(n=8,  | eol_opt
FA_EOL_WIN=4     | FA_EOL_OPT=2              | eolw=4(on=1)    | eol_win
FA_EOL_PRED=1    | FA_EOL_OPT=2              | eolp=1(on=2)    | eol_pred
FA_RADAR_OPT=1   | -                         | radar=1(on=1)   | avx2_opts
FA_RADAR_SCAN=4  | -                         | rscan=4(on=1)   | radar_scan
FA_RADAR_QUEUE=1 | -                         | rq=1(on=1)      | radar_queue.sh
FA_CHART_BATCH=1 | -                         | chart=1(on=1)   | chart_batch
FA_AC_BLEND=2    | -                         | acb=2(on=1)     | ac_blend
FA_AC_NURBS=1    | -                         | acn=1(on=1)     | ac_nurbs
FA_AC_SPAWN=1    | -                         | ac_spawn=1(on=1)    | ac_spawn
FA_HUB_COUNTS=1  | -                         | hubc=1(on=1)        | hub_counts
FA_FLOW_FANOUT=1 | -                         | flowf=1(on=1)       | flow_fanout
FA_ORBIT_SLOTS=1 | -                         | orbit=1(on=1)       | orbit_slots
FA_INS_STACKS=1  | -                         | ins_stacks=1(on=1)  | ins_stacks
FA_CRAFT_FLOW=1  | -                         | craft_flow=1(on=1)  | craft_checks
FA_CRAFT_ITEMS=1 | -                         | craft_items=1(on=1) | craft_checks
FA_CRAFT_STEP=1  | -                         | craft_step=1(on=1)  | craft_checks
FA_PACK_21=3     | -                         | p21=3               | layout
FA_REPACK=2      | -                         | repack=2(on=1,      | repack_inv
FA_TL_SCHEDULE=1 | -                         | tl_s=1(on=1)        | tl_schedule
'
rows=$(sed '/^$/d; s/ *| */|/g' <<<"$rows")

# The list above is the whole preset
preset=$(grep 'cfg_all_opt' "$repo/src/fa_alloc.c" | grep -oE '= *(target_proc \? )?env_flag\("FA_[A-Z0-9_]+"' |
    grep -oE 'FA_[A-Z0-9_]+' | grep -v '^FA_ALL_OPT$' | sort)
diff <(cut -d= -f1 <<<"$rows" | sort) <(echo "$preset") >"$tmp/diff" ||
    bad "preset in fa_alloc.c (>) and the table here (<) differ: $(grep '^[<>]' "$tmp/diff" | tr '\n' ' ')"
docs=$(grep '^| `FA_ALL_OPT` |' "$repo/docs/CONFIGURATION.md")
while IFS='|' read -r flag _ _ test; do
    name=${flag%%=*} value=${flag#*=}
    [[ $name == FA_CB_OPT || "$docs" == *"\`$flag\`"* ]] || bad "$flag is missing at FA_ALL_OPT in CONFIGURATION.md"
    grep -qE "^\| \`$name\` \|.*\`$value\`.*FA_ALL_OPT" "$repo/docs/CONFIGURATION.md" || bad "$flag has no row with its preset value in CONFIGURATION.md"
    if [[ $test == *.sh ]]; then [[ -f "$repo/tests/$test" ]] || bad "$flag: no tests/$test"
    else
        [[ -f "$repo/tests/cases/$test.c" ]] &&
            { grep -qE "\\\$B/$test( |\$)" "$repo/tests/run.sh" || grep -qE "^feature_cases=.*\b$test\b" "$repo/tests/run.sh"; } ||
            bad "$flag: run.sh does not run tests/cases/$test.c"
    fi
done <<<"$rows"

for root in "$@"; do
    exe=$(realpath "$root/bin/x64/factorio")
    while IFS='|' read -r flag needs shown _; do
        [[ $needs == - ]] && needs=
        # shellcheck disable=SC2086
        if ! timeout 30 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 FA_STATS=1 FA_SYM=0 LD_PRELOAD="$lib" \
            FA_ALL_OPT=0 $flag $needs "$exe" --version >"$tmp/log" 2>&1; then
            bad "$exe does not start with $flag"
            continue
        fi
        grep -a '^\[FA\] huge: .*flags: ' "$tmp/log" | grep -qF " $shown" ||
            bad "$exe: $flag alone is not on, expected $shown, got$(grep -aoE " ${shown%%=*}=[^ ]*" "$tmp/log" | head -1)"
    done <<<"$rows"
done
(( fail == 0 )) && echo "PASS preset_flags, $(wc -l <<<"$rows") flags on $# builds"
exit $fail
