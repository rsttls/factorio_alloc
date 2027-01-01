#!/usr/bin/env bash
# Fails when a library fuses a multiplication and an addition. The game rounds after
# both, and the compiler decides per build and CPU, so results would depend on the build
set -u
[ $# -gt 0 ] || { echo "usage $0 LIB..."; exit 2; }
status=0
for lib in "$@"; do
    dump=$(objdump -d --no-show-raw-insn "$lib") || { echo "$lib could not be disassembled"; status=1; continue; }
    [[ $dump == *vmul[ps]d* ]] || { echo "$lib has no AVX multiplication, nothing to check"; continue; }
    bad=$(awk '/^[0-9a-f]+ </ { cur = $2 } /[ \t]vfn?m(add|sub)/ { n[cur]++ } END { for (f in n) printf " %s%d", f, n[f] }' <<<"$dump")
    if [ -n "$bad" ]; then echo "$lib uses FMA in$bad"; status=1; else echo "$lib ok"; fi
done
exit $status
