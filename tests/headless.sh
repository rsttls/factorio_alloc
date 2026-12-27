#!/usr/bin/env bash
# Opt-in Linux correctness checks. Keep each official download private and transient.
set -uo pipefail
cd "$(dirname "$0")" || exit 1
umask 077
ulimit -c 0
portable=${1:-../libfactorio_alloc_portable.so}
qemu=${QEMU_X86_64:-$(command -v qemu-x86_64 || command -v qemu-x86_64-static)}
if [[ -z $qemu ]]; then
    echo "SKIP portable energy and radar CPU checks (install qemu-user to enable)"
fi

for flag in avx2 bmi2; do
    if ! grep -qw "$flag" /proc/cpuinfo; then
        echo "Headless scenarios require $flag" >&2
        exit 1
    fi
done

check_release() (
    set -e
    version=$1 digest=$2
    work=$(mktemp -d "${TMPDIR:-/tmp}/fa-headless.XXXXXXXX")
    trap 'rm -rf -- "$work"' EXIT
    trap 'exit 1' HUP INT TERM
    echo "== Factorio $version"
    curl -q --proto '=https' --fail --silent --show-error --location \
        --retry 3 --connect-timeout 20 --max-time 300 \
        "https://factorio.com/get-download/$version/headless/linux64" -o "$work/game.tar.xz"
    (cd "$work" && printf '%s  game.tar.xz\n' "$digest" | sha256sum --check --status) || {
        echo "Checksum mismatch for Factorio $version" >&2
        exit 1
    }
    tar -xJf "$work/game.tar.xz" -C "$work" factorio/bin/x64/factorio factorio/data
    binary="$work/factorio/bin/x64/factorio"
    "$binary" --version | grep -F "Version: $version ("
    if [[ -n $qemu ]]; then
        QEMU_X86_64="$qemu" ./check_cpu.sh "$binary" "$portable"
    fi
    FA_TEST_FACTORIO="$binary" ./run.sh opts | sed '/^  PASS /d'
    runner=legacy
    if "$binary" --help | grep -- --test-scenario >/dev/null; then runner=factorio; fi
    "./$runner.sh" "$binary"
)

# Run the remaining releases even if one download or test fails. An error
# inside check_release must still stop that release before the next step.
failed=()
count=0
while read -r digest archive; do
    version=${archive%.tar.xz}
    check_release "$version" "$digest" </dev/null
    status=$?
    if (( status != 0 )); then
        echo "FAIL Factorio $version" >&2
        failed+=("$version")
    fi
    ((count++))
done < headless.sha256
if (( !count || ${#failed[@]} )); then
    echo "Headless suite failed. Releases checked: $count. Failed: ${failed[*]}" >&2
    exit 1
fi
echo "PASS all $count headless releases"
