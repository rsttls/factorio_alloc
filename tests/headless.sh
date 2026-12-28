#!/usr/bin/env bash
# Opt-in Linux correctness checks. Keep the official download private and transient.
set -euo pipefail
cd "$(dirname "$0")" || exit 1
umask 077
ulimit -c 0
portable=${1:-../libfactorio_alloc_portable.so}
qemu=${QEMU_X86_64:-$(command -v qemu-x86_64 || command -v qemu-x86_64-static || true)}
if [[ -z $qemu ]]; then
    echo "SKIP portable energy and radar CPU checks (install qemu-user to enable)"
fi

for flag in avx2 bmi2; do
    if ! grep -qw "$flag" /proc/cpuinfo; then
        echo "Headless scenarios require $flag" >&2
        exit 1
    fi
done

read -r digest archive < headless.sha256
version=${archive%.tar.xz}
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
./factorio.sh "$binary"
