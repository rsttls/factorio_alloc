#!/usr/bin/env bash
# Local x86-64-v3 integration check. Use the public launcher so Steam's
# shell wrapper and the actual game executable both see LD_PRELOAD.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
if (( !$# )); then
    echo "Usage: $0 /path/to/factorio [/path/to/another/factorio ...]" >&2
    exit 2
fi
lib=$(realpath "${FA_TEST_LIB:-$(dirname "$0")/../libfactorio_alloc.so}")
[[ -f "$lib" ]] || { echo "Missing $lib" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT

probe() {
    if ! timeout 30 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 FA_STATS=1 \
        LD_PRELOAD="$lib" FA_ALL_OPT=1 "$@" "$exe" --version >"$tmp/log" 2>&1; then
        tail -n 5 "$tmp/log" >&2
        exit 1
    fi
    grep -Eq '^Version: 2\.1\.28 \(build 88205, linux64, (steam|full|headless)\)' "$tmp/log" ||
        { echo "Unexpected game build at $exe" >&2; exit 1; }
    flags=$(grep '^\[FA\] huge: .*flags: ' "$tmp/log") ||
        { echo "Missing allocator statistics at $exe" >&2; exit 1; }
}

require_flags() {
    for flag in "$@"; do
        [[ "$flags" == *" $flag"* ]] ||
            { echo "FAIL $exe, expected $flag" >&2; exit 1; }
    done
}

for root in "$@"; do
    exe=$(realpath "$root/bin/x64/factorio")
    probe
    require_flags 'cbsk=3(on=1)' 'en=1(on=1,' 'ensp=1(on=1,' 'enw=1(on=1)' \
        'eol_opt=2(n=9,' 'eolw=4(on=1)' 'ins_lab=0(on=0)' 'radar=1(on=1)' 'rscan=4(on=1)' \
        'acb=2(on=1)' 'acn=1(on=1)' 'chart=1(on=1)' 'acf=0(on=0)' 'orbit=1(on=1)' \
        'enlz=3(on=1)' 'rq=1(on=1)' 'p21=3' 'repack=2(on=' 'tl_s=1(on=1)' \
        'craft_flow=1(on=1)' 'craft_items=1(on=1)' 'craft_step=1(on=1)' \
        'eolp=1(on=2)' 'ac_spawn=1(on=1)' 'ins_stacks=1(on=1)' 'cb_prep=1' 'hubc=1(on=1)' 'flowf=1(on=1)'
    probe FA_SYM=0 FA_RELAXED=1 FA_AC_FANOUT=2 FA_ORBIT_SLOTS=2 FA_RADAR_QUEUE=2 \
        FA_TL_SEEK=2 FA_POLLUTION_PREFETCH=1
    require_flags 'cbsk=1(on=1)' 'acb=2(on=1)' 'acn=1(on=1)' 'chart=1(on=1)' \
        'acf=2(on=1)' 'ac_spawn=0(on=0)' 'orbit=2(on=1)' 'rq=2(on=1)' 'tl_seek=2(on=1)' 'pollpf=1(on=1)' \
        'enlz=3(on=1)' 'p21=3' 'repack=2(on=' 'tl_s=1(on=1)' \
        'craft_flow=1(on=1)' 'craft_items=1(on=1)' 'craft_step=1(on=1)'
    require_flags 'cb_prep=0' 'hubc=1(on=1)'
    probe FA_RELAXED=1 FA_CB_SKIP=3
    require_flags 'cbsk=3(on=1)' 'cb_prep=1' 'hubc=1(on=1)'
    probe FA_FLOW_FANOUT=0
    require_flags 'all=1' 'flowf=0(on=0)'
    probe FA_FLOW_FANOUT=2
    require_flags 'all=1' 'flowf=2(on=1)'
    probe FA_HUB_COUNTS=0
    require_flags 'hubc=0(on=0)' 'cb_prep=1'
    probe FA_CB_PREP=0
    require_flags 'hubc=1(on=1)' 'cb_prep=0'
    probe FA_ALL_OPT=0 FA_CB_OPT=1 FA_CB_SKIP=3 FA_HUB_COUNTS=2 FA_CB_PREP=2
    require_flags 'hubc=2(on=1)' 'cb_prep=2'
    probe FA_EOL_SORT=10
    grep -q 'sort:m=10(.*load=1' "$tmp/log" || { echo "FAIL $exe, FA_EOL_SORT=10" >&2; exit 1; }
    probe FA_INS_LAB=1
    require_flags 'ins_lab=1(on=1)' 'ins_stacks=0(on=0)'
    probe FA_INS_LAB=2 FA_EOL_WIN=5 FA_SYM=0
    require_flags 'ins_lab=2(on=1)'
    probe FA_INS_LAB=1 FA_EOL_WIN=0
    require_flags 'ins_lab=1(on=0)'
    probe FA_INS_LAB=1 FA_INS_MOTION=1 FA_CRAFT_MID=1 FA_TL_SCHEDULE=1 FA_AGT_IDLE=1 FA_SURFACE_PHASE=1
    require_flags 'insm=1(on=1)' 'ins_lab=1(on=0)' 'cmid=1(on=0x3)' 'tl_s=1(on=1)' 'agt_i=1(on=1)' 'sph=1(on=1,'
    probe FA_AC_BLEND=0 FA_AC_NURBS=0 FA_CHART_BATCH=0 \
        FA_CRAFT_FLOW=0 FA_CRAFT_ITEMS=0 FA_CRAFT_STEP=0 FA_EN_LAZY=0 FA_RADAR_QUEUE=0 \
        FA_ORBIT_SLOTS=0 FA_REPACK=0 FA_TL_SCHEDULE=0 FA_PACK_21=0 \
        FA_EOL_PRED=0 FA_AC_SPAWN=0 FA_INS_STACKS=0
    require_flags 'acb=0(on=0)' 'acn=0(on=0)' 'chart=0(on=0)' 'eol_opt=2(n=8,'
    require_flags 'enlz=0(on=0)' 'rq=0(on=0)' 'orbit=0(on=0)' 'p21=0' \
        'repack=0(on=0,' 'tl_s=0(on=0)' 'craft_flow=0(on=0)' 'craft_items=0(on=0)' 'craft_step=0(on=0)' \
        'eolp=0(on=0)' 'ac_spawn=0(on=0)' 'ins_stacks=0(on=0)'
    probe FA_ALL_OPT= FA_OPT_ALL=1
    require_flags 'all=1' 'cb_prep=1' 'hubc=1(on=1)' 'flowf=1(on=1)'
    probe FA_ALL_OPT=0 FA_OPT_ALL=1
    require_flags 'cb_prep=0' 'hubc=0(on=0)' 'flowf=0(on=0)'
    require_flags 'all=0' 'enlz=0(on=0)' 'rq=0(on=0)' 'orbit=0(on=0)' 'p21=0' \
        'repack=0(on=0,' 'tl_s=0(on=0)' 'craft_flow=0(on=0)' 'craft_items=0(on=0)' 'craft_step=0(on=0)' \
        'eolp=0(on=0)' 'ac_spawn=0(on=0)' 'ins_stacks=0(on=0)'
    echo "PASS $exe"
done
