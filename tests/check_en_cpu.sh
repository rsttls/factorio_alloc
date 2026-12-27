#!/usr/bin/env bash
# Exercise the real installer with the same game and portable library on each CPU.
set -euo pipefail
ulimit -c 0
binary=$(realpath "${1:?pass the path to bin/x64/factorio}")
library=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc_portable.so}")
qemu=${QEMU_X86_64:-$(command -v qemu-x86_64 || echo qemu-x86_64-static)}

check() {
    local cpu=$1 active=$2 opt=${3:-1} sparse=${4:-1} window=${5:-1} output
    local overrides=()
    if (( $# > 2 )); then
        overrides=(-E FA_EN_OPT="$opt" -E FA_EN_SPARSE="$sparse" -E FA_EN_WINDOW="$window")
    fi
    # Set LD_PRELOAD in the guest only. Keep the requested modes in the
    # assertion so that silently disabling the preset cannot pass this test.
    if ! output=$(timeout 60 env -i PATH="$PATH" HOME="$HOME" "$qemu" -cpu "$cpu" \
            -E LD_PRELOAD="$library" -E FA_STATS=1 -E FA_POOL_GB=-1 \
            "${overrides[@]}" "$binary" --version 2>&1) ||
       ! grep -Eq "all=1 en=$opt\(on=$active\) ensp=$sparse\(on=$active,th=[0-9]+\) enw=$window\(on=$active," <<<"$output"; then
        echo "FAIL energy hooks on $cpu (requested $opt/$sparse/$window, expected on=$active)" >&2
        echo "$output" >&2
        exit 1
    fi
}

# Positive control rules out missing symbols or an unsupported game layout.
check Haswell-noTSX       1
check Haswell-noTSX,-avx2 0
# Sparse replay and windows can also request the shared hooks independently.
check Haswell-noTSX,-avx2 0 0 2 0
check Haswell-noTSX,-avx2 0 0 0 3
check Nehalem             0
echo "PASS portable energy hooks with AVX2, without AVX2 and without AVX"
