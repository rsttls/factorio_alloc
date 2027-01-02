#!/usr/bin/env python3
"""No caller of a function which we hook may rely on a register which our code may change.
Usage: hook_registers.py [-v] /path/to/factorio [...]   (directories or programs; needs the test
build, make -C tests build/libfa_test.so, objdump, and 2 GB in TMPDIR)

The compiler of the game knows which registers a function of the same unit touches (-fipa-ra,
LTO) and may keep a value in a caller-saved one across a call. The original function leaves it
alone, our C code does not have to. This asks the real game for all installed sites, looks at
every direct call and tail call of each hooked function, and follows the code after it until each
caller-saved register is written. A register which is read first was kept across the call.
-v also lists the registers which are in use at the sites in the middle of functions."""
import bisect, mmap, os, re, subprocess, sys, tempfile

here = os.path.dirname(os.path.realpath(__file__))
lib = os.environ.get('FA_TEST_LIB', here + '/build/libfa_test.so')
SAVED = {'bx', 'bp', 'sp', '12', '13', '14', '15'}
RETURN = {'ax', 'dx', 'x0', 'x1'}
REG = re.compile(r'\b(?:([re]?)(ax|bx|cx|dx|si|di|bp|sp)|([abcd])[lh]|(si|di|bp|sp)l|r(8|9|1[0-5])[dwb]?|[xyz]mm(\d+))\b')
LINE = re.compile(rb'^\s+([0-9a-f]+):\s+(.*)$')
PREFIX = re.compile(r'^(?:(?:bnd|notrack|data16|lock|rex\S*|cs|ds|rep\w*) )+')
TARGET = re.compile(r'^(?:0x)?([0-9a-f]+) <([^>]*)>')
NORETURN = re.compile(r'throw|abort|assert|terminate|Unwind_Resume|stack_chk|exit|panic|fatal|rethrow|unreachable|bad_\w+_access', re.I)
# The first operand is only written. Other instructions read it too
WRITES = re.compile(r'^(?:mov(?!hp|lp|hlps|lhps)\w*|lea|pop|set\w+|cvt\w+|sqrt\w+|round\w+|pshuf[dhl]w?|lddqu|bs[fr]|[lt]zcnt|popcnt|pabs\w|pmov\w+|pextr\w|extractps|v\w+|rorx|andn|bextr|bls\w+|s[ah][rl]x|stmxcsr|fn?st\w*)$')
READS = re.compile(r'^(?:cmp[bwlq]?|test|u?comis[sd]|bt|push|ptest|j\w+|call|ldmxcsr|prefetch\w*|nop\w*|fld\w*|fild\w*)$')


def regs(text):
    out = set()
    for m in REG.finditer(text):
        out.add(m[2] or m[3] and m[3] + 'x' or m[4] or m[5] or 'x' + m[6])
    return out - SAVED


def effects(op, args):
    """(registers read, registers written)"""
    ops = re.split(r',(?![^\[]*\])', args) if args else []
    first = ops[0] if ops else ''
    if (op in ('xor', 'pxor', 'xorps', 'xorpd', 'sub') or op.startswith('pcmpeq')) and len(ops) == 2 and ops[0] == ops[1]:
        return set(), regs(first)
    if op.startswith('vpxor') or op.startswith('vxorp'):
        if len(ops) == 3 and ops[1] == ops[2]: return set(), regs(first)
    if op == 'imul' and len(ops) == 3: return regs(ops[1]), regs(first)
    if op.startswith('nop') or op in ('ud2', 'endbr64', 'hlt'): return set(), set()
    read, write = set(), set()
    for o in ops[1:]: read |= regs(o)
    if '[' in first: read |= regs(first)
    elif first:
        if not WRITES.match(op): read |= regs(first)
        if not READS.match(op): write |= regs(first)
    if op in ('mul', 'imul', 'div', 'idiv') and len(ops) == 1:
        read |= {'ax'} | ({'dx'} if 'div' in op else set())
        write |= {'ax', 'dx'}
    elif op in ('cqo', 'cdq', 'cwd'): read, write = {'ax'}, {'dx'}
    elif op in ('cdqe', 'cwde', 'cbw'): read, write = {'ax'}, {'ax'}
    elif op in ('movs', 'stos', 'cmps', 'scas'): read |= {'cx', 'di'}
    elif op == 'cmpxchg': read |= {'ax'}; write |= {'ax'}
    elif op in ('xchg', 'xadd'): write |= regs(args)
    return read, write


class Code:
    """The disassembly of the whole program, read by function"""
    def __init__(self, path):
        self.map = mmap.mmap(os.open(path, os.O_RDONLY), 0, access=mmap.ACCESS_READ)
        self.at, self.name, self.pos = [], [], []
        for m in re.finditer(rb'(?m)^([0-9a-f]{16}) <([^\n]*)>:$', self.map):
            self.at.append(int(m[1], 16)); self.name.append(m[2].decode()); self.pos.append(m.end() + 1)
        self.cache, self.enter = {}, {}

    def function(self, addr):
        k = bisect.bisect_right(self.at, addr) - 1
        if k not in self.cache:
            end = self.map.find(b'\n\n', self.pos[k])
            code, order = {}, []
            for line in self.map[self.pos[k]:end if end > 0 else len(self.map)].split(b'\n'):
                m = LINE.match(line)
                if not m: continue
                text = PREFIX.sub('', m[2].decode().split('#')[0].strip())
                op, _, args = text.partition(' ')
                code[int(m[1], 16)] = [op, args.strip(), None]
                order.append(int(m[1], 16))
            for a, b in zip(order, order[1:]): code[a][2] = b
            self.cache[k] = code
        return self.name[k], self.cache[k]

    def entry(self, addr, depth):
        """Registers which a called function reads before it writes them, its arguments"""
        if addr not in self.enter:
            self.enter[addr] = set()
            if self.function(addr)[0].endswith('z'): return set()    # variadic, it saves all argument registers
            self.enter[addr] = set(self.live(addr, depth - 1)) if depth else set()
        return self.enter[addr]

    def live(self, start, depth=2, after_call=False):
        """{register: address of the first read} for what is read before it is written"""
        _, code = self.function(start)
        out, seen, work = {}, {}, [(start, frozenset(RETURN if after_call else ()))]
        while work:
            at, done = work.pop()
            while at in code:
                if at in seen and seen[at] <= done: break
                seen[at] = done = (seen[at] & done) if at in seen else done
                op, args, after = code[at]
                if op == 'ret' or op == 'ud2' or op == 'hlt': break
                jump = op[0] == 'j' or op == 'call'
                to = TARGET.match(args) if jump else None
                if jump and not to: reads, writes = regs(args), set()
                elif op == 'call' or to and int(to[1], 16) not in code:
                    if NORETURN.search(to[2]): reads, writes = set(), set()
                    else: reads, writes = self.entry(int(to[1], 16), depth), set()
                elif jump: reads, writes = set(), set()
                else: reads, writes = effects(op, args)
                for r in reads - done: out.setdefault(r, at)
                done = done | writes
                if op == 'call':
                    if to and NORETURN.search(to[2]): break
                    # What the next function returns or may change is not ours any more
                    done = frozenset(done | RETURN | {'cx', 'si', 'di', '8', '9', '10', '11'} | {f'x{i}' for i in range(16)})
                if jump and op != 'call':
                    if to and int(to[1], 16) in code: work.append((int(to[1], 16), done))
                    if op == 'jmp': break
                at = after
        return out


def main():
    argv = sys.argv[1:]
    verbose = '-v' in argv
    fail = 0
    for root in [a for a in argv if a != '-v'] or sys.exit(__doc__):
        exe = os.path.realpath(root if os.path.isfile(root) else root + '/bin/x64/factorio')
        sites = installed(exe)
        with tempfile.TemporaryDirectory() as tmp:
            dump = os.environ.get('FA_DUMP') or tmp + '/dump'
            if not os.path.exists(dump):
                with open(dump, 'wb') as out:
                    subprocess.run(['objdump', '-d', '-M', 'intel', '--no-show-raw-insn', exe], stdout=out, check=True)
            code = Code(dump)
            starts = {a: n for a, n in zip(code.at, code.name)}
            hooked = {a: f for a, (_, f) in sites.items() if a in starts}
            calls = {}
            for m in re.finditer(rb'(?m)^\s+([0-9a-f]+):\s+(?:bnd )?(call|jmp)\s+(?:0x)?([0-9a-f]+) <[^+>]*>', code.map):
                to = int(m[3], 16)
                if to in hooked: calls.setdefault(to, []).append((int(m[1], 16), m[2] == b'jmp'))
            todo, count, bad, loud = list(hooked), 0, [], {}
            origin = {a: a for a in hooked}
            tails = {}
            for f in hooked:
                for at, tail in calls.get(f, []):
                    name, body = code.function(at)
                    if tail:
                        if at in body: tails.setdefault(f, set()).add(name)
                        continue
                    count += 1
                    after = body[at][2]
                    if after is None: continue
                    for r, where in code.live(after, after_call=True).items():
                        bad.append((f, at, name, r, where, body.get(where)))
                    got = code.live(after)
                    for r in RETURN & set(got): loud.setdefault(f, {}).setdefault(r, []).append(at)
            print(f'{exe}: {len(hooked)} hooked functions, {count} direct calls, {len(bad)} registers kept across them, '
                  f'{sum(map(len, tails.values()))} tail calls')
            for f, at, name, r, where, ins in bad[:60]:
                print(f'  FAIL {hooked[f]}: {name[:80]} calls {starts[f][:80]} at {at:#x} and reads {r} at {where:#x}: {ins and " ".join(ins[:2])}')
            if verbose:
                for f, got in loud.items():
                    if 'x0' in got or 'x1' in got or 'dx' in got:
                        print(f'  returns {hooked[f]} {starts[f][:90]}: ' + ', '.join(f'{r} {len(a)}x ({a[0]:#x})' for r, a in got.items()))
                for f, t in tails.items(): print(f'  tail calls {hooked[f]} {starts[f][:80]}: {sorted(t)[:4]}')
                for a, (n, f) in sorted(sites.items()):
                    if a not in hooked:
                        print(f'  inside {f} {a:#x} len {n}: in use ' + ' '.join(sorted(code.live(a))))
            fail |= bool(bad or count < 100)
    print('FAIL hook_registers' if fail else 'PASS hook_registers')
    sys.exit(fail)


def installed(exe):
    with tempfile.TemporaryDirectory() as home:
        env = dict(HOME=home, PATH=os.environ['PATH'], LD_PRELOAD=lib, FA_POOL_GB='-1', FA_STATS='2',
                   FA_ALL_OPT='1', FA_TEST_HOOK_SITES='1')
        env.update(a.split('=', 1) for a in os.environ.get('FLAGS', '').split())
        out = subprocess.run([exe, '--version'], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             timeout=60).stdout.decode(errors='replace')
    sites = {int(a, 16): (int(n), f) for a, n, f in re.findall(r'\[FA HOOK SITE\] (\w+) (\d+) \d+ (\S+)', out)}
    return sites or sys.exit(f'FAIL {exe} reports no sites, is {lib} the test build?')


main()
