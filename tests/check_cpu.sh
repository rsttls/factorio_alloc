#!/usr/bin/env bash
# Exercise the real installer with the same game and portable library on each CPU.
set -euo pipefail
ulimit -c 0
binary=$(realpath "${1:?pass the path to bin/x64/factorio}")
library=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc_portable.so}")
qemu=${QEMU_X86_64:-$(command -v qemu-x86_64 || echo qemu-x86_64-static)}

check() {
    local cpu=$1 energy=$2 bmi2=$3 output setting
    shift 3
    local FA_EN_OPT=1 FA_EN_SPARSE=1 FA_EN_WINDOW=1 FA_RADAR_OPT=1 FA_RADAR_SCAN=4
    local overrides=()
    for setting in "$@"; do
        local "$setting"
        overrides+=(-E "$setting")
    done
    local lookup=$((bmi2 && FA_RADAR_OPT)) scan=$((bmi2 && FA_RADAR_SCAN))
    local en="all=1 en=$FA_EN_OPT\(on=$energy\) ensp=$FA_EN_SPARSE\(on=$energy,th=[0-9]+\) enw=$FA_EN_WINDOW\(on=$energy,"
    local radar="radar=$FA_RADAR_OPT(on=$lookup) rscan=$FA_RADAR_SCAN(on=$scan)"
    # Set LD_PRELOAD in the guest only. Keep the requested modes in the
    # assertion so that silently disabling the preset cannot pass this test.
    if ! output=$(timeout 60 env -i PATH="$PATH" HOME="$HOME" "$qemu" -cpu "$cpu" \
            -E LD_PRELOAD="$library" -E FA_STATS=1 -E FA_POOL_GB=-1 \
            "${overrides[@]}" "$binary" --version 2>&1) ||
       ! grep -Eq "$en" <<<"$output" || ! grep -Fq "$radar" <<<"$output"; then
        echo "FAIL hooks on $cpu (${*:-preset}), expected energy on=$energy and $radar" >&2
        echo "$output" >&2
        exit 1
    fi
}

# Check both families on every CPU. Masking one feature must leave the other
# family installed. The unmasked run also rules out unsupported game layouts.
check Haswell-noTSX       1 1
check Haswell-noTSX,-avx2 0 1
check Haswell-noTSX,-avx2 0 1 FA_EN_OPT=0 FA_EN_SPARSE=2 FA_EN_WINDOW=0
check Haswell-noTSX,-avx2 0 1 FA_EN_OPT=0 FA_EN_SPARSE=0 FA_EN_WINDOW=3
check Haswell-noTSX,-bmi2 1 0
check Haswell-noTSX,-bmi2 1 0 FA_RADAR_OPT=2 FA_RADAR_SCAN=0
check Haswell-noTSX,-bmi2 1 0 FA_RADAR_OPT=0 FA_RADAR_SCAN=2
check Nehalem             0 0
echo "PASS portable energy and radar hooks with and without AVX2 and BMI2"
