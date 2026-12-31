#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""regscope_diff.py NVPTX_COMPILE [COUNT [SEED]]: the registers of a block, tested against themselves.

PTX scopes a register by its block: an inner block may declare a name again.  Each random program is written twice from one abstract
program: once with the names the way a compiler writes them (a few short names, declared again in nested blocks and in blocks side by
side, with registers, numbered families, predicates, 64-bit registers, .param names of call sequences and .local arrays declared in
blocks) and once with every declaration given a name of its own.  The two texts mean the same, so the compiler must make the same code
for both; an inner declaration that overwrites an outer register makes different code.  The exit status is the number of programs
whose two codes differ (or that the compiler refuses)."""
import random
import subprocess
import sys
import tempfile

NAMES = ['%x', '%y', '%t', 'x', 'r']
KINDS = ['b32', 'b32', 'b32', 'b64', 'pred']


class Gen:
    def __init__(self, rng, unique):
        self.rng, self.unique, self.n, self.out = rng, unique, 0, []
        self.seen, self.made = set(), 0
        self.stores = 0

    def fresh(self, name, count=0):
        """The spelling of a new declaration.  In the text with unique names it is the name the compiler gives a declaration whose name
        was declared before in the function: "%x$2" for a register, "%r$3_" for the family %r<n> (the elements are %r$3_0, ...); the
        tool of the test and the compiler number them alike, in the order of the declarations.  Other objects (.param, .local) take
        _uN, which their own scopes keep apart."""
        elements = [f'{name}{i}' for i in range(count)] if count else [name]
        taken = any(e in self.seen for e in elements)
        self.seen.update(elements)
        if not self.unique:
            return name
        if name[0] in '%' and not name.startswith(('%param', '%buf', '%retval')) or name in ('x', 'r'):
            if not taken:
                return name
            self.made += 1
            return f'{name}${self.made}_' if count else f'{name}${self.made}'
        self.n += 1
        return f'{name}_u{self.n}'

    def emit(self, text):
        self.out.append(text)

    def store(self, reg, kind):
        off = 8 * self.stores
        self.stores += 1
        if kind == 'b32':
            self.emit(f'st.global.b32 [%d1+{off}],{reg};')
        elif kind == 'b64':
            self.emit(f'st.global.b64 [%d1+{off}],{reg};')
        else:
            self.emit(f'selp.b32 %w,1,2,{reg}; st.global.b32 [%d1+{off}],%w;')

    @staticmethod
    def live(visible):
        """The registers a use may name: one that a later declaration of the same spelling hides is left out in both texts."""
        return [v for i, v in enumerate(visible) if all(w[0] != v[0] for w in visible[i + 1:])]

    def init(self, reg, kind, visible):
        r = self.rng
        b32 = [v for v in visible if v[1] == 'b32']
        if kind == 'b32':
            if b32 and r.random() < 0.5:
                self.emit(f'add.u32 {reg},{r.choice(b32)[2]},{r.choice(b32)[2]};')
            else:
                self.emit(f'ld.global.b32 {reg},[%d1+{4 * r.randrange(64)}];')
        elif kind == 'b64':
            self.emit(f'ld.global.b64 {reg},[%d1+{8 * r.randrange(32)}];')
        else:
            self.emit(f'setp.lt.u32 {reg},%a,{r.randrange(1, 90)};')

    def declaration(self, visible, mine, taken):
        """One declaration of a block: a register or a family; its registers are set and added to mine."""
        r = self.rng
        kind, base = r.choice(KINDS), r.choice(NAMES)
        if base in taken or any(base + str(i) in taken for i in range(5)):
            return
        count = r.randrange(2, 5) if r.random() < 0.2 and kind != 'pred' else 0
        name = self.fresh(base, count)
        self.emit(f'.reg .{kind} {name}<{count}>;' if count else f'.reg .{kind} {name};')
        names = [f'{name}{i}' for i in range(count)] if count else [name]
        spellings = [base + (str(i) if count else '') for i in range(len(names))]
        taken.update([base] + spellings)
        for spelling, nm in zip(spellings, names):
            outer = [v for v in visible if v[0] not in spellings]
            self.init(nm, kind, self.live(outer + mine))
            mine.append((spelling, kind, nm))

    def store_some(self, entries, chance):
        for entry in self.live(entries):
            if self.rng.random() < chance:
                self.store(entry[2], entry[1])

    def block(self, visible, depth):
        r = self.rng
        self.emit('{')
        mine, taken = [], set()
        for _ in range(r.randrange(0, 3)):
            self.declaration(visible, mine, taken)
        if r.random() < 0.25:
            self.local_array()
        if r.random() < 0.25:
            self.call_sequence(self.live(visible + mine))
        self.store_some(mine, 0.8)
        for _ in range(r.randrange(0, 3) if depth < 4 else 0):
            self.block(visible + mine, depth + 1)
        self.store_some(visible + mine, 0.3)
        self.emit('}')

    def local_array(self):
        name = self.fresh('buf')
        v = self.rng.randrange(1, 1000)
        lv = self.fresh('%lv')
        self.emit(f'.local .align 4 .b8 {name}[16]; .reg .b32 {lv}; mov.u32 {lv},{v}; st.local.b32 [{name}+4],{lv}; ld.local.b32 {lv},[{name}+4];')
        self.emit(f'st.global.b32 [%d1+{8 * self.stores}],{lv};')
        self.stores += 1

    def call_sequence(self, visible):
        b32 = [v for v in visible if v[1] == 'b32']
        if not b32:
            return
        arg, ret = self.fresh('param0'), self.fresh('retval0')
        cr = self.fresh('%cr')
        self.emit(f'{{ .param .b32 {arg}; .param .b32 {ret}; st.param.b32 [{arg}],{self.rng.choice(b32)[2]};')
        self.emit(f'call.uni ({ret}), bump, ({arg});')
        self.emit(f'.reg .b32 {cr}; ld.param.b32 {cr},[{ret}]; st.global.b32 [%d1+{8 * self.stores}],{cr}; }}')
        self.stores += 1


def program(seed, unique):
    rng = random.Random(seed)
    g = Gen(rng, unique)
    g.emit('.version 8.7\n.target sm_120\n.address_size 64')
    g.emit('.func (.param .b32 rv) bump(.param .b32 av) { .reg .b32 %q; ld.param.b32 %q,[av]; add.u32 %q,%q,7; st.param.b32 [rv],%q; ret; }')
    g.emit('.visible .entry k(.param .u64 p)\n{')
    g.emit('.reg .b64 %d<2>; .reg .b32 %a; .reg .b32 %w; ld.param.u64 %d1,[p]; ld.global.b32 %a,[%d1];')
    for _ in range(rng.randrange(1, 4)):
        g.block([], 0)
    g.emit('ret;\n}')
    return '\n'.join(g.out)


def compile_ptx(nc, text):
    r = subprocess.run([nc, '--sm', '120'], input=text.encode(), capture_output=True)
    return r.returncode, r.stdout, r.stderr


HEAD = '.version 8.7\n.target sm_120\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n.reg .b64 %d<2>; ld.param.u64 %d1,[p];\n'


def fixture(body):
    return HEAD + body + '\nret;\n}\n'


# Cases that the random programs do not make (found by review): each is the text with the shadowed names and the text with the names the
# compiler gives, which must compile to the same code.
FIXTURES = [
    # an element of a renamed family is declared again as a scalar in a block inside it
    ('family element declared again as a scalar',
     '.reg .b32 %r<2>; ld.global.b32 %r0,[%d1]; ld.global.b32 %r1,[%d1+4];\n'
     '{ .reg .b32 %r<3>; ld.global.b32 %r0,[%d1+8]; ld.global.b32 %r1,[%d1+12]; ld.global.b32 %r2,[%d1+16];\n'
     '{ .reg .b32 %r2; ld.global.b32 %r2,[%d1+20]; st.global.b32 [%d1+24],%r2; }\n'
     'st.global.b32 [%d1+28],%r2; st.global.b32 [%d1+32],%r0; }\n'
     'st.global.b32 [%d1+36],%r1;',
     '.reg .b32 %r<2>; ld.global.b32 %r0,[%d1]; ld.global.b32 %r1,[%d1+4];\n'
     '{ .reg .b32 %r$1_<3>; ld.global.b32 %r$1_0,[%d1+8]; ld.global.b32 %r$1_1,[%d1+12]; ld.global.b32 %r$1_2,[%d1+16];\n'
     '{ .reg .b32 %r2$2; ld.global.b32 %r2$2,[%d1+20]; st.global.b32 [%d1+24],%r2$2; }\n'
     'st.global.b32 [%d1+28],%r$1_2; st.global.b32 [%d1+32],%r$1_0; }\n'
     'st.global.b32 [%d1+36],%r1;'),
    # the name that the compiler would give is already a name of the module
    ('the alias is a name of the module',
     '.reg .b32 %x; .reg .b32 %x$1; ld.global.b32 %x,[%d1]; ld.global.b32 %x$1,[%d1+4];\n'
     '{ .reg .b32 %x; ld.global.b32 %x,[%d1+8]; st.global.b32 [%d1+12],%x; }\n'
     'st.global.b32 [%d1+16],%x$1; st.global.b32 [%d1+20],%x;',
     '.reg .b32 %x; .reg .b32 %x$1; ld.global.b32 %x,[%d1]; ld.global.b32 %x$1,[%d1+4];\n'
     '{ .reg .b32 %x$2; ld.global.b32 %x$2,[%d1+8]; st.global.b32 [%d1+12],%x$2; }\n'
     'st.global.b32 [%d1+16],%x$1; st.global.b32 [%d1+20],%x;'),
    # a name shadowed twice, one block inside the other: each close gives back the alias it hid
    ('a name shadowed twice, each close gives back the one it hid',
     '.reg .b32 %x; ld.global.b32 %x,[%d1];\n'
     '{ .reg .b32 %x; ld.global.b32 %x,[%d1+4];\n'
     '{ .reg .b32 %x; ld.global.b32 %x,[%d1+8]; st.global.b32 [%d1+12],%x; }\n'
     'st.global.b32 [%d1+16],%x; }\n'
     'st.global.b32 [%d1+20],%x;',
     '.reg .b32 %x; ld.global.b32 %x,[%d1];\n'
     '{ .reg .b32 %x$1; ld.global.b32 %x$1,[%d1+4];\n'
     '{ .reg .b32 %x$2; ld.global.b32 %x$2,[%d1+8]; st.global.b32 [%d1+12],%x$2; }\n'
     'st.global.b32 [%d1+16],%x$1; }\n'
     'st.global.b32 [%d1+20],%x;'),
]


def same_code(a, b):
    """Both compiled, both made code (an image, not nothing), and it is the same."""
    return a[0] == 0 and b[0] == 0 and a[1].startswith(b'NVPTXIMG') and a[1] == b[1]


def control_failed(nc):
    """The control of the comparison: two programs that mean different things (another register is stored) must make different code."""
    one = fixture('.reg .b32 %r<2>; ld.global.b32 %r0,[%d1]; ld.global.b32 %r1,[%d1+4]; st.global.b32 [%d1+8],%r0;')
    other = fixture('.reg .b32 %r<2>; ld.global.b32 %r0,[%d1]; ld.global.b32 %r1,[%d1+4]; st.global.b32 [%d1+8],%r1;')
    a, b = compile_ptx(nc, one), compile_ptx(nc, other)
    for name, result in (('the first', a), ('the second', b)):
        if result[0] != 0 or not result[1].startswith(b'NVPTXIMG'):
            print(f'the control failed: {name} program did not compile to an image (exit {result[0]})')
            return 1
    if a[1] == b[1]:
        print('the control failed: two different programs made the same code')
        return 1
    return 0


def fixtures_failed(nc):
    bad = 0
    for name, shadowed, unique in FIXTURES:
        a, b = compile_ptx(nc, fixture(shadowed)), compile_ptx(nc, fixture(unique))
        if not same_code(a, b):
            bad += 1
            print(f'fixture "{name}": shadowed rc={a[0]} unique rc={b[0]} same code={a[1] == b[1]} {a[2][:100]!r} {b[2][:100]!r}')
    return bad


def main():
    nc = sys.argv[1]
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 300
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    bad = fixtures_failed(nc) + control_failed(nc)
    for i in range(count):
        a, b = program(seed * 100000 + i, False), program(seed * 100000 + i, True)
        ra, rb = compile_ptx(nc, a), compile_ptx(nc, b)
        if not same_code(ra, rb):
            bad += 1
            if bad <= 3:
                print(f'program {seed * 100000 + i}: shadowed rc={ra[0]} unique rc={rb[0]} same code={ra[1] == rb[1]} {ra[2][:120]!r} {rb[2][:120]!r}')
                keep = tempfile.mkdtemp(prefix='regscope-')
                open(f'{keep}/shadowed.ptx', 'w').write(a)
                open(f'{keep}/unique.ptx', 'w').write(b)
                print(f'  kept in {keep}')
    print(f'{count} programs, {bad} differ or are refused')
    return min(bad, 255)


if __name__ == '__main__':
    sys.exit(main())
