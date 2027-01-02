#!/usr/bin/env bash
# Every hook and patch of a preset in a real game binary, nothing is simulated.
# 1. All of them must be installed, and no feature may switch itself off.
# 2. With the test build, refuse each site in turn. The feature must then switch
#    itself off completely. One which stays on with a missing hook can miss a change
#    in the game, which is how FA_CB_SKIP ignored edits.
# The test build is needed for both parts: make -C tests
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
(( $# )) || { echo "usage: $0 /path/to/factorio [/path/to/another ...]" >&2; exit 2; }
lib=$(realpath "${FA_TEST_LIB:-$(dirname "$0")/build/libfa_test.so}")
step=${FA_TEST_STEP:-1}
read -ra preset <<<"${FA_TEST_PRESET:-FA_ALL_OPT=1}"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
fail=0

# hooks FAIL_SITE: prints the report about the hooks, fails if the game crashed
hooks() {
    timeout 60 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 FA_STATS=2 "${preset[@]}" \
        FA_TEST_FAIL_HOOK="$1" LD_PRELOAD="$lib" "$exe" --version >"$tmp/log.$1" 2>&1 || return 1
    grep -q '^Version: 2\.1\.28' "$tmp/log.$1" && grep -a '^\[FA HOOKS\]' "$tmp/log.$1"
}

for root in "$@"; do
    exe=$(realpath "$root/bin/x64/factorio")
    if ! all=$(hooks 0); then
        echo "FAIL $exe does not start:"; tail -5 "$tmp/log.0"; exit 1
    fi
    if grep -E 'missing|switched itself off|not recognized' <<<"$all"; then
        echo "FAIL $exe, the preset is not installed completely"
        fail=1
    fi
    read -r h p < <(sed -nE 's/.* total hooks ([0-9]+)\/[0-9]+ patches ([0-9]+)\/.*/\1 \2/p' <<<"$all")
    n=$(( h + p )) tried=0 stuck=0
    (( n > 0 )) || { echo "FAIL $exe, no hooks"; exit 1; }
    for (( i = 1; i <= n; i += step )); do
        tried=$((tried + 1))
        if ! got=$(hooks $i); then
            echo "FAIL $exe crashes if site $i is refused"; fail=1; continue
        fi
        if ! grep -q 'missing' <<<"$got"; then
            echo "FAIL site $i was refused, but nothing is reported"; fail=1
        fi
        if grep -q 'ON WITH MISSING' <<<"$got"; then
            stuck=$((stuck + 1)); fail=1
            grep -A1 'ON WITH MISSING' <<<"$got" | sed "s/^/  site $i: /"
        fi
    done
    echo "$exe: $h hooks and $p patches, refused $tried of them one by one, $stuck left a feature on"
done
(( fail == 0 )) && echo "PASS hook_failures"
exit $fail
