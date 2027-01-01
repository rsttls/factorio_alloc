#!/usr/bin/env python3
"""No code of the game may jump into the middle of the bytes which a hook or patch replaces.
Usage: hook_targets.py /path/to/factorio [...]   (directories or programs; needs the test build,
make -C tests build/libfa_test.so, and objdump)

A hook overwrites the first bytes of a function and runs them elsewhere. A loop or a tail call
which jumps back behind the first byte would land in the middle of our jump. This asks the real
game for all installed sites and compares them with the targets of all direct branches in the
program and of the jump tables which the functions with a site use. A jump is harmless only if it
is itself in code which the hook skips, and nothing outside leads into that code."""
import bisect, os, re, struct, subprocess, sys, tempfile

here = os.path.dirname(os.path.realpath(__file__))
lib = os.environ.get('FA_TEST_LIB', here + '/build/libfa_test.so')
BRANCH = re.compile(r'^\s*([0-9a-f]+):\s+(?:(?:bnd|notrack|data16|\{[^}]*\})\s+)*(call|j[a-z]+|loop\w*|xbegin)\w*(?:,p[nt])?\s+(?:0x)?([0-9a-f]+)\b')
INSN = re.compile(r'^\s*([0-9a-f]+):\s')
LEA = re.compile(r'lea .*\(%rip\).*#\s*(?:0x)?([0-9a-f]+)')
fail = 0


def installed(exe):
    with tempfile.TemporaryDirectory() as home:
        env = dict(HOME=home, PATH=os.environ['PATH'], LD_PRELOAD=lib, FA_POOL_GB='-1', FA_STATS='2',
                   FA_ALL_OPT='1', FA_TEST_HOOK_SITES='1')
        env.update(a.split('=', 1) for a in os.environ.get('FLAGS', '').split())
        out = subprocess.run([exe, '--version'], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             timeout=60).stdout.decode(errors='replace')
    sites = {}
    for a, n, skipped, f in re.findall(r'\[FA HOOK SITE\] (\w+) (\d+) (\d+) (\S+)', out):
        old = sites.get(int(a, 16), (0, 1 << 30, ''))     # two features may patch the same place
        sites[int(a, 16)] = (max(int(n), old[0]), min(int(skipped), old[1]), (old[2] + ' ' + f).strip())
    total = re.search(r'total hooks (\d+)/\d+ patches (\d+)/', out)
    if not sites or not total:
        sys.exit(f'FAIL {exe} reports no sites, is {lib} the test build?')
    return sites, int(total[1]) + int(total[2])


def reader(exe):
    f = open(exe, 'rb')
    head = f.read(64)
    off, size, n = struct.unpack_from('<Q', head, 32)[0], *struct.unpack_from('<HH', head, 54)
    f.seek(off)
    load = [struct.unpack_from('<IIQQQQ', f.read(size)) for _ in range(n)]
    load = [(va, po, fs) for t, _, po, va, _, fs in load if t == 1]

    def read(addr, length):
        for va, po, fs in load:
            if va <= addr and addr + length <= va + fs:
                f.seek(po + addr - va)
                return f.read(length)
        return b''
    return read


for root in sys.argv[1:] or sys.exit(__doc__):
    exe = os.path.realpath(root if os.path.isfile(root) else root + '/bin/x64/factorio')
    sites, total = installed(exe)
    syms = []
    for line in subprocess.run(['nm', '-nS', '--defined-only', exe], stdout=subprocess.PIPE, check=True).stdout.decode().splitlines():
        p = line.split(None, 3)
        if len(p) == 4 and p[2] in 'tTwW':
            syms.append((int(p[0], 16), int(p[1], 16), p[3]))
    starts = [s[0] for s in syms]
    functions = {}
    for a in sites:
        s = syms[bisect.bisect_right(starts, a) - 1]
        if not s[0] <= a < s[0] + s[1]:
            sys.exit(f'FAIL {exe}, site {a:#x} is in no function')
        functions[s[0]] = s
    order = sorted(sites)
    inside = {a + i: a for a in order for i in range(1, sites[a][0])}
    skipped = {a + i: a for a in order for i in range(1, sites[a][1])}
    fn_starts = sorted(functions)
    jumps, branches, tables, boundary = [], 0, set(), set()
    dump = subprocess.Popen(['objdump', '-d', '--no-show-raw-insn', exe], stdout=subprocess.PIPE, text=True, errors='replace')
    for line in dump.stdout:
        m = INSN.match(line)
        if not m:
            continue
        at = int(m[1], 16)
        if at in sites:
            boundary.add(at)
        b = BRANCH.match(line)
        if b:
            branches += 1
            to = int(b[3], 16)
            if to in inside or to in skipped:
                jumps.append((at, to, 'branch'))
        elif 'lea ' in line:
            k = bisect.bisect_right(fn_starts, at) - 1
            if k >= 0 and at < fn_starts[k] + functions[fn_starts[k]][1]:
                lea = LEA.search(line)
                if lea:
                    tables.add((int(lea[1], 16), fn_starts[k]))
    if dump.wait():
        sys.exit('FAIL objdump')
    read, entries = reader(exe), 0
    for base, fn in sorted(tables):
        for i in range(4096):       # offsets from the start of the table
            raw = read(base + 4 * i, 4)
            to = base + struct.unpack('<i', raw)[0] if len(raw) == 4 else 0
            if not fn < to < fn + functions[fn][1]:
                break
            entries += 1
            if to in inside or to in skipped:
                jumps.append((base + 4 * i, to, 'jump table'))
    # Skipped code is dead if all jumps into it come from itself
    alive = {skipped[to] for at, to, _ in jumps
             if to in skipped and not skipped[to] <= at < skipped[to] + sites[skipped[to]][1]}
    hits, dead = [], 0
    for at, to, kind in jumps:
        if to not in inside or inside[to] <= at < inside[to] + sites[inside[to]][0]:
            continue
        a = inside[to]
        if a not in alive and a <= at < a + sites[a][1]:
            dead += 1
        else:
            hits.append((at, to, kind))
    bad = [a for a in order if a not in boundary]
    print(f'{exe}: {len(sites)} sites in {len(functions)} functions, {branches} branches and {entries} jump table entries, '
          f'{len(hits)} lead into replaced bytes, {dead} more only from skipped code')
    for at, to, kind in hits[:20]:
        s = sites[inside[to]]
        print(f'  FAIL {kind} at {at:#x} leads to {to:#x}, {to - inside[to]} bytes into a site of {s[2]} in '
              f'{syms[bisect.bisect_right(starts, to) - 1][2][:100]}')
    for a in bad[:5]:
        print(f'  FAIL site {a:#x} of {sites[a][2]} is not the start of an instruction')
    if total != len(sites):
        print(f'  note: {total} installed, {total - len(sites)} of them at an address which another feature uses too')
    fail |= bool(hits or bad or branches < 1000000)
print('FAIL hook_targets' if fail else 'PASS hook_targets')
sys.exit(fail)
