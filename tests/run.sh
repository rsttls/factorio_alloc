#!/usr/bin/env bash
# factorio_alloc test runner, see README.md
set -u
cd "$(dirname "$0")"
B=build
MODE=${1:-quick}
LOG=$B/logs
mkdir -p "$LOG"

# Never claim 1 GiB pages unless a test asks for them explicitly
export FA_POOL_GB=-1

# Some tests abort on purpose
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump

pass=0
fail=0
skip=0
failed=()

# Tests at a time: JOBS, or the -jN of make, or one for each CPU thread
JOBS=${JOBS:-$(grep -oP '(^| )-j\K[0-9]+' <<<"${MAKEFLAGS:-}" | tail -n 1)}
[[ $JOBS =~ ^[1-9][0-9]*$ ]] || JOBS=$(nproc)

# These run after all others, with nothing beside them: simulated 1 GiB pages, tens of thousands of mappings, and
# tests with a time limit of their own or threads which wait for each other
ALONE='^(release |libfa_[a-z]*\.so |non-target |glibc |preset )?(hugepage|huge_refused|huge_text|pool_exhaustion|fork_handlers|thread_churn|layout|en_window|en_parallel)'

pending=() # result files of started tests and section titles, printed in this order
later=()   # commands of the tests in ALONE
serial=0   # 1 starts every test alone

# Prints finished results, or all of them after waiting with "all"
results() {
    local name rc secs log
    while [ ${#pending[@]} -gt 0 ]; do
        if [[ ${pending[0]} == ==* ]]; then echo "${pending[0]}"; pending=("${pending[@]:1}"); continue; fi
        while [ ! -e "${pending[0]}" ]; do
            [ "${1:-}" = all ] || return 0
            wait -n
        done
        { read -r rc; read -r secs; read -r name; read -r log; } <"${pending[0]}"
        rm -f -- "${pending[0]}"
        pending=("${pending[@]:1}")
        if [ "$rc" = 0 ]; then
            pass=$((pass + 1))
            printf '  PASS  %-58s %4ds\n' "$name" "$secs"
        else
            fail=$((fail + 1))
            failed+=("$name")
            printf '  FAIL  %-58s %4ds  exit %d, log %s\n' "$name" "$secs" "$rc" "$log"
            tail -n 15 "$log" | sed 's/^/        /'
        fi
    done
}

section() {
    pending+=("$1")
    results
}

# run NAME TIMEOUT LIB [VAR=value...] -- command
# Variables go through env so only the final program is preloaded,
# a preloaded timeout would strip LD_PRELOAD otherwise
run() {
    if [ "$MODE" = all_features ] && [[ $1 == *random_* ]]; then skip=$((skip + 1)); return; fi
    if [ "$serial" = 0 ] && [[ $1 =~ $ALONE ]]; then later+=("$(printf '%q ' "$@")"); return; fi
    local name=$1 limit=$2 lib=$3
    shift 3
    local vars=()
    while [ "$1" != "--" ]; do
        vars+=("$1")
        shift
    done
    shift
    local preload=()
    [ "$lib" != none ] && preload=("LD_PRELOAD=$PWD/$B/$lib")
    local log="$LOG/$(printf '%s' "$name" | tr -c 'A-Za-z0-9_.=' '_').log"
    local result="$log.result"
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done
    rm -f -- "$result"
    pending+=("$result")
    (
        t0=$SECONDS
        timeout -k 10 "$limit" env "${preload[@]}" "${vars[@]}" "$@" >"$log" 2>&1
        printf '%s\n' $? $((SECONDS - t0)) "$name" "$log" >"$result.part"
        mv -f -- "$result.part" "$result"
    ) &
    if [ "$serial" = 1 ]; then results all; else results; fi
}

T=FA_FORCE_INIT=1

# Tests of single features which need no arguments
feature_cases="avx2_opts cb_skip craft_opt eol_opt phase_opt radar_opt tl_phase"

# run_features NAME_PREFIX LIB
run_features() {
    local t m
    for t in $feature_cases; do
        run "$1$t"                            300 $2 $T -- $B/$t
    done
    for m in 0 1 2 3; do
        run "$1pack_churn FA_PACK_21=$m"      300 $2 $T FA_PACK_21=$m -- $B/pack_churn
    done
    for m in 1 2; do
        run "$1repack_inv FA_REPACK=$m"       300 $2 $T FA_REPACK=$m -- $B/repack_inv
    done
    run "$1scout_eol"                         300 $2 $T FA_SCOUT=1 -- $B/scout_eol
    for m in 0 1; do
        run "$1surf_part FA_SURF_PART=$m"     300 $2 $T FA_SURF_PART=$m -- $B/surf_part
    done
}

# A test which nobody runs finds nothing
all_cases_listed() {
    local f name missing=0
    for f in cases/*.c; do
        name=$(basename "$f" .c)
        [[ " $feature_cases " == *" $name "* ]] && continue
        grep -qE "\\\$B/$name( |\$)" run.sh && continue
        echo "cases/$name.c is not in run.sh"
        missing=1
    done
    return $missing
}

# A patch which does not go through fa_hook_unprotect is missing in the hook report.
# The two exceptions restore the original bytes.
all_patches_counted() {
    local direct
    direct=$(grep -nE 'mprotect\(.*PROT_WRITE' ../src/*.c | grep -vE 'fa_hook_unprotect|fa_pool\.c')
    [ "$(wc -l <<<"$direct")" = 2 ] && grep -q fa_agt_idle.c <<<"$direct" && grep -q fa_surface_phase.c <<<"$direct" && return 0
    echo "unexpected mprotect calls:"; echo "$direct"
    return 1
}
export -f all_cases_listed all_patches_counted
export feature_cases

suite_quick() {
    section "== every test case is part of a suite"
    run "all cases are listed" 30 none -- bash -c all_cases_listed
    run "all patches are counted" 30 none -- bash -c all_patches_counted

    section "== entry point prologues"
    run "no stack realignment in entry points" 60 none -- ./check_prologue.sh \
        $B/libfa_release.so $B/libfa_v3.so $B/libfa_v4.so $B/libfa_clang.so
    run "no fused multiply-add" 60 none -- ./check_fma.sh \
        $B/libfa_release.so $B/libfa_v3.so $B/libfa_v4.so $B/libfa_clang.so

    section "== baseline, the tests themselves under glibc"
    run "glibc api"                           300 none -- $B/api
    run "glibc random_single seed 1"          300 none -- $B/random_single 1 100000
    run "glibc random_threads seed 1"         300 none -- $B/random_threads 1 4 8 20000
    run "glibc cxx_static"                    300 none -- $B/cxx_static
    run "glibc fork_handlers"                 300 none -- $B/fork_handlers
    run "glibc overlay"                       60 none -- $B/overlay
    run "glibc reserve"                       300 none -- $B/reserve

    section "== test build, target process"
    run "api"                                 300 libfa_test.so $T -- $B/api
    run "invalid_free"                        300 libfa_test.so $T -- $B/invalid_free
    for seed in 1 2 3 4; do
        run "random_single seed $seed"            600 libfa_test.so $T -- $B/random_single $seed 200000
    done
    run "random_threads seed 1"               600 libfa_test.so $T -- $B/random_threads 1 12 8 40000
    run "random_threads seed 2 16 threads"    600 libfa_test.so $T -- $B/random_threads 2 6 16 20000
    run "fork"                                600 libfa_test.so $T -- $B/fork 300
    run "fork_handlers"                       300 libfa_test.so $T -- $B/fork_handlers
    run "overlay"                             60 libfa_test.so $T -- $B/overlay
    run "thread_churn"                        600 libfa_test.so $T -- $B/thread_churn 20000
    run "callsite_promotion"                  600 libfa_test.so $T -- $B/callsite_promotion
    run "callsite_promotion FA_PROMOTE=0"     600 libfa_test.so $T FA_PROMOTE=0 -- $B/callsite_promotion
    run "next_fit"                            300 libfa_test.so $T -- $B/next_fit
    run "next_fit FA_NEXT_FIT=0"              300 libfa_test.so $T FA_NEXT_FIT=0 -- $B/next_fit
    run "size_classes default"                300 libfa_test.so $T -- $B/size_classes \
        48=48 300=320 512=576 600=704 2048=2112 2120=2240 4096=4160 4640=4672 32768=32832
    run "size_classes FA_TIGHT=1"             300 libfa_test.so $T FA_TIGHT=1 -- $B/size_classes \
        600=704 2112=2112 2120=2128 2129=2496 4640=4640 4641=4928
    run "size_classes FA_A600=0"              300 libfa_test.so $T FA_A600=0 -- $B/size_classes \
        576=576 577=608 600=608 609=704 2120=2240
    run "size_classes FA_ODD64=0"             300 libfa_test.so $T FA_ODD64=0 -- $B/size_classes \
        512=576 600=640 1280=1280 2048=2112 4096=4160
    run "size_classes FA_ODD64=0 FA_COLOR=0"  300 libfa_test.so $T FA_ODD64=0 FA_COLOR=0 -- $B/size_classes \
        512=512 1024=1024 2048=2048 2120=2176 4096=4096 32768=32832
    run "size_classes FA_ALIGN64=2 FA_ODD64=2" 300 libfa_test.so $T FA_ALIGN64=2 FA_ODD64=2 -- $B/size_classes \
        192=192 193=320 257=320 321=448 512=576 32768=32832
    run "size_classes no rounding"            300 libfa_test.so $T FA_ALIGN64=0 FA_ODD64=0 FA_COLOR=0 FA_TIGHT=1 FA_A600=0 \
        FA_A48=1 FA_ALLOW_8B=1 -- $B/size_classes 8=8 9=16 48=64 304=304 600=608 2120=2128 4640=4640
    run "api no rounding"                     300 libfa_test.so $T FA_ALIGN64=0 FA_ODD64=0 FA_COLOR=0 FA_TIGHT=1 FA_A600=0 \
        FA_A48=1 FA_ALLOW_8B=1 -- $B/api
    run "stack_realign"                       300 libfa_test.so $T -- $B/stack_realign
    run "pool_exhaustion 64 MiB pool"         600 libfa_test.so $T FA_TEST_POOL_MB=64 -- $B/pool_exhaustion
    run "random_threads 64 MiB pool"          600 libfa_test.so $T FA_TEST_POOL_MB=64 -- $B/random_threads 6 4 8 10000
    run "reserve"                             300 libfa_test.so $T -- $B/reserve
    run "trim"                                300 libfa_test.so $T -- $B/trim
    run "unmap_failure"                       300 libfa_test.so $T -- $B/unmap_failure
    for lazy in 1 0; do
        local H="$T FA_TEST_POOL_MB=4096 FA_POOL_GB=2 FA_LAZY=$lazy"
        run "hugepage simulated failure FA_LAZY=$lazy"      300 libfa_test.so $H FA_TEST_FAIL_HUGE=1 -- $B/hugepage fail
        run "hugepage simulated quarantine FA_LAZY=$lazy"   300 libfa_test.so $H FA_TEST_FAIL_HUGE=2 -- $B/hugepage quarantine
        run "hugepage quarantine of a span FA_LAZY=$lazy"   300 libfa_test.so $H FA_TEST_FAIL_HUGE=2 -- $B/hugepage quarantine_span
        run "huge_refused FA_LAZY=$lazy"                    300 libfa_test.so $H -- $B/huge_refused
        run "huge_refused lost slice FA_LAZY=$lazy"         300 libfa_test.so $H HUGE_SLICE=lost -- $B/huge_refused
        run "huge_refused empty slice FA_LAZY=$lazy"        300 libfa_test.so $H HUGE_SLICE=empty -- $B/huge_refused
        run "huge_refused slice lost in fork FA_LAZY=$lazy" 300 libfa_test.so $H HUGE_SLICE=fork -- $B/huge_refused
        run "huge_refused working slice FA_LAZY=$lazy"      300 libfa_test.so $H HUGE_SLICE=works -- $B/huge_refused
        run "huge_refused not wanted FA_LAZY=$lazy"         300 libfa_test.so $H FA_POOL_GB=-1 -- $B/huge_refused
    done
    run "huge_text"                           300 libfa_test.so $T -- $B/huge_text
    run "cxx_dyn"                             300 libfa_test.so $T -- $B/cxx_dyn
    run "cxx_static"                          300 libfa_test.so $T -- $B/cxx_static
    run "universal"                           300 libfa_test.so $T -- $B/universal
    run "features"                            300 libfa_test.so $T -- $B/features
    run "eol_dyn"                             300 libfa_test.so $T -- $B/eol_dyn
    run "eol_win"                             300 libfa_test.so $T -- $B/eol_win
    run "eol_unwind"                          300 libfa_test.so $T -- $B/eol_unwind
    run "eol_pred"                            300 libfa_test.so $T -- $B/eol_pred
    run "sp_chunks"                           300 libfa_test.so $T -- $B/sp_chunks
    run "mark_hook"                           300 libfa_test.so $T -- $B/mark_hook
    run "hook_report"                         300 libfa_test.so $T FA_STATS=2 -- $B/hook_report 1
    run "hook_report FA_STATS=1"              300 libfa_test.so $T FA_STATS=1 -- $B/hook_report 0
    run "ac_spawn"                            300 libfa_test.so $T -- $B/ac_spawn
    run "hub_counts"                          300 libfa_test.so $T -- $B/hub_counts
    run "flow_fanout"                         300 libfa_test.so $T -- $B/flow_fanout
    run "poll_quad"                           300 libfa_test.so $T -- $B/poll_quad
    run "lab_slots"                           300 libfa_test.so $T -- $B/lab_slots
    run "tt_view"                             300 libfa_test.so $T -- $B/tt_view
    run "tl_front"                            300 libfa_test.so $T -- $B/tl_front
    run "ins_stacks"                          300 libfa_test.so $T -- $B/ins_stacks
    run "ins_motion"                          300 libfa_test.so $T -- $B/ins_motion
    run "ins_motion FA_SYM=0"                 300 libfa_test.so $T FA_SYM=0 -- $B/ins_motion
    run "ac_relaxed"                          300 libfa_test.so $T -- $B/ac_relaxed
    run "ac_relaxed FA_SYM=0"                 300 libfa_test.so $T FA_SYM=0 -- $B/ac_relaxed
    run "ac_blend"                            300 libfa_test.so $T -- $B/ac_blend
    run "ac_nurbs"                            300 libfa_test.so $T -- $B/ac_nurbs
    run "ac_fanout"                           300 libfa_test.so $T -- $B/ac_fanout
    run "orbit_slots"                         300 libfa_test.so $T -- $B/orbit_slots
    run "tl_seek"                             300 libfa_test.so $T -- $B/tl_seek
    run "chart_batch"                         300 libfa_test.so $T -- $B/chart_batch
    run "pollution_prefetch"                  300 libfa_test.so $T -- $B/pollution_prefetch
    run "craft_checks"                        300 libfa_test.so $T -- $B/craft_checks
    run "craft_mid"                           300 libfa_test.so $T -- $B/craft_mid
    run "craft_mid FA_SYM=0"                  300 libfa_test.so $T FA_SYM=0 -- $B/craft_mid
    run "tl_schedule"                         300 libfa_test.so $T -- $B/tl_schedule
    run "tl_schedule FA_SYM=0"                300 libfa_test.so $T FA_SYM=0 -- $B/tl_schedule
    run "radar_scan"                          300 libfa_test.so $T -- $B/radar_scan
    run "agt_idle"                            300 libfa_test.so $T -- $B/agt_idle
    run "agt_idle FA_SYM=0"                   300 libfa_test.so $T FA_SYM=0 -- $B/agt_idle
    run "surface_phase"                       300 libfa_test.so $T -- $B/surface_phase
    run "surface_phase FA_SYM=0"              300 libfa_test.so $T FA_SYM=0 -- $B/surface_phase
    run "eol_sort"                            300 libfa_test.so $T -- $B/eol_sort
    run_features "" libfa_test.so
    run "layout"                     300 libfa_test.so $T -- $B/layout
    run "sym grouping default"       300 libfa_test.so $T -- $B/sym_grouping 1
    run "sym grouping disabled"      300 libfa_test.so $T FA_SYM=0 -- $B/sym_grouping 0
    run "sym grouping stripped"      300 libfa_test.so $T FA_SYM=1 -- $B/sym_grouping_stripped 0
    run "decoder_patch"                       300 libfa_test.so $T -- $B/decoder_patch
    run "detours_cb"                          300 libfa_test.so $T -- $B/detours_cb
    run "cb_ins"                              300 libfa_test.so $T -- $B/cb_ins
    run "eol_trace"                           300 libfa_test.so $T -- $B/eol_trace
    run "en_lazy"                             300 libfa_test.so $T -- $B/en_lazy
    run "en_sparse"                           300 libfa_test.so $T -- $B/en_sparse
    run "en_window"                           300 libfa_test.so $T -- $B/en_window
    run "en_parallel"                         300 libfa_test.so $T FA_STATS=2 -- $B/en_parallel 3000

    section "== allocator with the preset, target process"
    local P="$T FA_ALL_OPT=1"
    run "preset api"                          300 libfa_test.so $P -- $B/api
    run "preset invalid_free"                 300 libfa_test.so $P -- $B/invalid_free
    run "preset random_single seed 11"        600 libfa_test.so $P -- $B/random_single 11 200000
    run "preset random_threads seed 11"       600 libfa_test.so $P -- $B/random_threads 11 6 8 20000
    run "preset fork"                         600 libfa_test.so $P -- $B/fork 200
    run "preset fork_handlers"                300 libfa_test.so $P -- $B/fork_handlers
    run "preset thread_churn"                 600 libfa_test.so $P -- $B/thread_churn 10000
    run "preset next_fit"                     300 libfa_test.so $P -- $B/next_fit
    run "preset stack_realign"                300 libfa_test.so $P -- $B/stack_realign
    run "preset pool_exhaustion 64 MiB pool"  600 libfa_test.so $P FA_TEST_POOL_MB=64 -- $B/pool_exhaustion
    run "preset huge_text"                    300 libfa_test.so $P -- $B/huge_text
    run "preset cxx_static"                   300 libfa_test.so $P -- $B/cxx_static
    run "preset size_classes"                 300 libfa_test.so $P -- $B/size_classes \
        448=448 449=464 464=464 465=576 577=624 624=624 625=704

    section "== test build, non target process (4 GiB pool, no hooks into the environment)"
    run "non-target api"                      300 libfa_test.so -- $B/api
    run "non-target random_single seed 5"     600 libfa_test.so -- $B/random_single 5 200000
    run "non-target random_threads seed 3"    600 libfa_test.so -- $B/random_threads 3 6 8 20000
    run "non-target fork_handlers"            300 libfa_test.so -- $B/fork_handlers
    run "non-target overlay"                  60 libfa_test.so -- $B/overlay
    run "non-target reserve"                  300 libfa_test.so -- $B/reserve

    section "== release build without test hooks"
    run "CB startup disabled"                 300 libfa_release.so $T FA_CB_OPT=0 -- $B/cb_startup 0
    for mode in 1 2 3; do
        run "CB startup mode $mode"          300 libfa_release.so $T FA_CB_OPT=$mode -- $B/cb_startup 1
    done
    run "CB startup distances out of order"   300 libfa_release.so $T FA_CB_OPT=2 FA_CB_D1=4 FA_CB_D2=10 FA_CB_D3=20 -- $B/cb_startup 1
    run "CB startup FA_SYM=0"                 300 libfa_release.so $T FA_SYM=0 FA_CB_OPT=2 -- $B/cb_startup 1
    run "CB startup non-target"               300 libfa_release.so FA_CB_OPT=2 -- $B/cb_startup 0
    run "release api"                         300 libfa_release.so $T -- $B/api
    run "release invalid_free"                300 libfa_release.so $T -- $B/invalid_free
    run "release stack_realign"               300 libfa_release.so $T -- $B/stack_realign
    run "release random_single seed 6"        600 libfa_release.so $T -- $B/random_single 6 200000
    run "release random_threads seed 4"       600 libfa_release.so $T -- $B/random_threads 4 8 8 30000
    run "release cxx_static"                  300 libfa_release.so $T -- $B/cxx_static
}

suite_long() {
    section "== long randomized runs"
    for seed in $(seq 100 119); do
        run "random_single seed $seed 1M ops"     1800 libfa_test.so $T FA_TEST_CHECK_EVERY=100000 -- $B/random_single $seed 1000000
    done
    for seed in $(seq 200 207); do
        run "random_threads seed $seed"           1800 libfa_test.so $T -- $B/random_threads $seed 40 12 40000
    done
    run "en_parallel 20000"                   1800 libfa_test.so $T FA_STATS=2 -- $B/en_parallel 20000
    run "fork 2000"                           1800 libfa_test.so $T -- $B/fork 2000
    run "thread_churn 100000"                 1800 libfa_test.so $T -- $B/thread_churn 100000
}

suite_full() {
    local lib
    for lib in libfa_ubsan.so libfa_clang.so; do
        section "== $lib"
        run "$lib api"                            600 $lib $T -- $B/api
        run "$lib invalid_free"                   600 $lib $T -- $B/invalid_free
        run "$lib random_single seed 7"           900 $lib $T -- $B/random_single 7 200000
        run "$lib random_threads seed 5"          900 $lib $T -- $B/random_threads 5 8 8 20000
        run "$lib fork"                           900 $lib $T -- $B/fork 200
        run "$lib fork_handlers"                  300 $lib $T -- $B/fork_handlers
        run "$lib overlay"                        60 $lib $T -- $B/overlay
        run "$lib callsite_promotion"             900 $lib $T -- $B/callsite_promotion
        run "$lib stack_realign"                  300 $lib $T -- $B/stack_realign
        run "$lib pool_exhaustion"                900 $lib $T FA_TEST_POOL_MB=64 -- $B/pool_exhaustion
        run "$lib reserve"                        300 $lib $T -- $B/reserve
        run "$lib trim"                           300 $lib $T -- $B/trim
        run "$lib unmap_failure"                  300 $lib $T -- $B/unmap_failure
        run "$lib huge_text"                      300 $lib $T -- $B/huge_text
        run "$lib cxx_static"                     600 $lib $T -- $B/cxx_static
        run "$lib universal"                      300 $lib $T -- $B/universal
        run "$lib features"                       300 $lib $T -- $B/features
        run_features "$lib " $lib
        run "$lib layout"                300 $lib $T -- $B/layout
        run "$lib decoder_patch"                  300 $lib $T -- $B/decoder_patch
        run "$lib sym_grouping"           300 $lib $T -- $B/sym_grouping 1
        run "$lib sym_grouping stripped"  300 $lib $T FA_SYM=1 -- $B/sym_grouping_stripped 0
        run "$lib detours_cb"                     300 $lib $T -- $B/detours_cb
        run "$lib ins_motion"                     300 $lib $T -- $B/ins_motion
        run "$lib tl_schedule"                    300 $lib $T -- $B/tl_schedule
        run "$lib radar_scan"                     300 $lib $T -- $B/radar_scan
        run "$lib ac_blend"                       300 $lib $T -- $B/ac_blend
        run "$lib en_lazy"                        300 $lib $T -- $B/en_lazy
        run "$lib en_sparse"                      300 $lib $T -- $B/en_sparse
        run "$lib ac_nurbs"                       300 $lib $T -- $B/ac_nurbs
        run "$lib ac_fanout"                      300 $lib $T -- $B/ac_fanout
        run "$lib orbit_slots"                    300 $lib $T -- $B/orbit_slots
        run "$lib eol_pred"                       300 $lib $T -- $B/eol_pred
        run "$lib sp_chunks"                      300 $lib $T -- $B/sp_chunks
        run "$lib mark_hook"                      300 $lib $T -- $B/mark_hook
        run "$lib hook_report"                    300 $lib $T FA_STATS=2 -- $B/hook_report 1
        run "$lib ac_spawn"                       300 $lib $T -- $B/ac_spawn
        run "$lib hub_counts"                     300 $lib $T -- $B/hub_counts
        run "$lib ins_stacks"                     300 $lib $T -- $B/ins_stacks
        run "$lib craft_checks"                   300 $lib $T -- $B/craft_checks
        run "$lib tl_seek"                        300 $lib $T -- $B/tl_seek
        run "$lib chart_batch"                    300 $lib $T -- $B/chart_batch
        run "$lib pollution_prefetch"             300 $lib $T -- $B/pollution_prefetch
        run "$lib agt_idle"                       300 $lib $T -- $B/agt_idle
        run "$lib surface_phase"                  300 $lib $T -- $B/surface_phase
    done
}

MATRIX=(
    "FA_WTLS=0"
    "FA_PROMOTE=0"
    "FA_PROMOTE=2"
    "FA_GEOM_SLAB=0"
    "FA_GEOM_SLAB=1"
    "FA_FULL_RECYCLE=0"
    "FA_RECYCLE_HYST=0"
    "FA_ODD64=0 FA_COLOR=0 FA_ALIGN64=0"
    "FA_ODD64=2 FA_ALIGN64=2"
    "FA_ALLOW_8B=1"
    "FA_A48=1 FA_A600=0 FA_TIGHT=1"
    "FA_COLOR_KB=0 FA_EVEN_COLOR=0"
    "FA_COLOR_KB=60 FA_EVEN_COLOR=0"
    "FA_SLACK_COLOR=0"
    "FA_SYM=0"
    "FA_SYM=0 FA_PC_SHIFT=0"
    "FA_SYM=0 FA_PC_SHIFT=16"
    "FA_HUGE_TEXT=1"
    "FA_HUGE_TEXT=2"
    "FA_PACK_21=1"
    "FA_PACK_21=2"
    "FA_PACK_21=3 FA_PROMOTE=2"
    "FA_UNWRAP=0"
    "FA_STATS=1"
    "FA_NEXT_FIT=0"
    "FA_WTLS=0 FA_PROMOTE=0 FA_GEOM_SLAB=0 FA_COLOR=0 FA_ODD64=0 FA_ALIGN64=0 FA_A600=0 FA_TIGHT=1"
)

suite_matrix() {
    section "== flag matrix"
    local i=0
    for flags in "${MATRIX[@]}"; do
        i=$((i + 1))
        # shellcheck disable=SC2086
        run "[$flags] api"                        300 libfa_test.so $T $flags -- $B/api
        # shellcheck disable=SC2086
        run "[$flags] random_single"              600 libfa_test.so $T $flags -- $B/random_single $((300 + i)) 150000
        # shellcheck disable=SC2086
        run "[$flags] random_threads"             600 libfa_test.so $T $flags -- $B/random_threads $((400 + i)) 6 8 20000
        # shellcheck disable=SC2086
        run "[$flags] invalid_free"               300 libfa_test.so $T $flags -- $B/invalid_free
        # shellcheck disable=SC2086
        run "[$flags] cxx_static"                 300 libfa_test.so $T $flags -- $B/cxx_static
        # shellcheck disable=SC2086
        run "[$flags] stack_realign"              300 libfa_test.so $T $flags -- $B/stack_realign
        # shellcheck disable=SC2086
        run "[$flags] next_fit"                   300 libfa_test.so $T $flags -- $B/next_fit
    done
}

# Runs a real program with and without the allocator and compares the output
smoke_case() {
    local name=$1
    shift
    local want got kind log
    want=$(timeout 300 "$@" 2>&1; echo "exit $?")
    log="$LOG/smoke_$(printf '%s' "$name" | tr -c 'A-Za-z0-9_.=' '_')"
    if [ "${want##*$'\n'}" != "exit 0" ]; then
        fail=$((fail + 1))
        failed+=("smoke $name")
        printf '%s\n' "$want" >"$log.want"
        printf '  FAIL  %-58s fails without the allocator too, log %s\n' "smoke $name" "$log.want"
        printf '%s\n' "$want" | tail -n 5 | sed 's/^/        /'
        return
    fi
    # Target mode covers the main process only, non target mode also covers
    # child processes such as cc1, which inherit LD_PRELOAD
    for kind in target non-target; do
        local mode_var=()
        [ "$kind" = target ] && mode_var=("$T")
        got=$(timeout 300 env "LD_PRELOAD=$PWD/$B/libfa_release.so" "${mode_var[@]}" "$@" 2>&1; echo "exit $?")
        if [ "$want" = "$got" ]; then
            pass=$((pass + 1))
            printf '  PASS  %-58s\n' "smoke $name ($kind)"
        else
            fail=$((fail + 1))
            failed+=("smoke $name ($kind)")
            printf '%s\n' "$want" >"$log.want"
            printf '%s\n' "$got" >"$log.$kind.got"
            printf '  FAIL  %-58s output differs, log %s\n' "smoke $name ($kind)" "$log.$kind.got"
            printf '        with allocator (first lines)\n'
            printf '%s\n' "$got" | head -n 5 | sed 's/^/          /'
            diff <(printf '%s\n' "$want") <(printf '%s\n' "$got") | head -n 6 | sed 's/^/        /'
        fi
    done
}

suite_smoke() {
    results all
    section "== real programs, output must match glibc"
    smoke_case "python dict and json churn" python3 -I -c '
import json, hashlib, random
random.seed(1)
d = {}
for i in range(300000):
    k = random.randrange(50000)
    d[k] = [random.random() for _ in range(random.randrange(20))]
    if i % 7 == 0:
        d.pop(random.randrange(50000), None)
s = json.dumps(sorted(d.items()))
print(len(d), hashlib.sha256(s.encode()).hexdigest())'
    smoke_case "python threads" python3 -I -c '
import threading, hashlib
out = []
def work(n):
    s = b"".join(bytes([i % 251]) * (i % 500) for i in range(n))
    out.append(hashlib.md5(s).hexdigest())
ts = [threading.Thread(target=work, args=(20000 + i,)) for i in range(8)]
[t.start() for t in ts]; [t.join() for t in ts]
print(sorted(out))'
    smoke_case "git log" git -C .. log --oneline -n 50
    smoke_case "gcc compile" gcc -O2 -fsyntax-only -Wall -Ilib cases/api.c
    smoke_case "g++ compile" g++ -O2 -fsyntax-only -Ilib cases/cxx.cc
    if command -v sqlite3 >/dev/null; then
        smoke_case "sqlite3" sqlite3 :memory: "
            WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 200000)
            SELECT count(*), sum(length(hex(randomblob(x % 300)))) > 0, max(x) FROM c;
            CREATE TABLE t(a, b); INSERT INTO t SELECT value, hex(value * 7) FROM generate_series(1, 100000);
            CREATE INDEX i ON t(b); SELECT count(*), sum(a) FROM t WHERE b LIKE '1%';"
    fi
    seq 1 300000 | sed 's/$/ line/' | rev > "$B/sort_input.txt"
    smoke_case "sort" sort -S 64M "$B/sort_input.txt"
}

suite_huge() {
    results all
    serial=1
    section "== real 1 GiB huge page, at most one page at a time"
    # Reserved pages count as free but belong to another process
    local dir=/sys/kernel/mm/hugepages/hugepages-1048576kB free_pages resv_pages
    free_pages=$(cat "$dir/free_hugepages" 2>/dev/null || echo 0)
    resv_pages=$(cat "$dir/resv_hugepages" 2>/dev/null || echo 0)
    if [ $((free_pages - resv_pages)) -lt 1 ]; then
        echo "  SKIP  no unreserved 1 GiB huge page ($free_pages free, $resv_pages reserved)"
        skip=$((skip + 4))
        return
    fi
    run "hugepage real 1 GiB page"            600 libfa_test.so $T FA_POOL_GB=1 -- $B/hugepage real
    run "hugepage FA_LAZY=0"                  600 libfa_test.so $T FA_POOL_GB=1 FA_LAZY=0 -- $B/hugepage lazy0
    run "hugepage after fork"                 600 libfa_test.so $T FA_POOL_GB=1 -- $B/hugepage fork
    run "release random_single on 1 GiB page" 900 libfa_release.so $T FA_POOL_GB=1 -- $B/random_single 8 300000
}

# Built by "make sanitize", which passes the list of programs
suite_sanitize() {
    results all
    section "== address, undefined behavior and thread sanitizer"
    export ASAN_OPTIONS=detect_leaks=0:allocator_may_return_null=1 TSAN_OPTIONS=report_signal_unsafe=0
    local t args
    for t in ${SAN_TESTS:?use make sanitize}; do
        args=()
        case "$t" in
            */*random_single)  args=(23 40000) ;;
            */*random_threads) args=(22 2 6 4000) ;;
            */*size_classes)   args=(48=48 449=464 577=624 4640=4672) ;;
            */*en_parallel)    args=(3000) ;;
        esac
        # TSan needs the usual address layout
        run "${t##*/}"                        900 none $T FA_STATS=2 FA_PACK_21=3 FA_REPACK=2 -- setarch -R "$t" "${args[@]}"
    done
}

case "$MODE" in
    quick)  suite_quick ;;
    full)   suite_quick; suite_long; suite_full ;;
    matrix) suite_matrix ;;
    smoke)  suite_smoke ;;
    huge)   suite_huge ;;
    sanitize) suite_sanitize ;;
    all)    suite_quick; suite_long; suite_full; suite_matrix; suite_smoke; suite_huge ;;
    all_features) suite_quick; suite_full; suite_matrix; suite_smoke; suite_huge ;;
    *)      echo "unknown mode $MODE, use quick, all_features, full, matrix, smoke, huge, sanitize or all"; exit 2 ;;
esac
results all
if [ ${#later[@]} -gt 0 ]; then
    serial=1
    section "== tests which run alone"
    for cmd in "${later[@]}"; do eval "run $cmd"; done
fi

echo
echo "passed $pass, failed $fail, skipped $skip"
for f in "${failed[@]}"; do echo "  failed: $f"; done
[ "$fail" -eq 0 ]
