# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
#
# tests/fuzz/gen.py: random valid PTX and an oracle for the space of every
# access (the generator and the interpreter of the review of the kinds, taken
# into the suite).  nvptx_fuzz_test.py runs it.
"""Random valid PTX with tables, a by-value parameter, frames, calls and branches.

Each load and store has a constant offset of its own (a marker, a multiple of
MARK).  An interpreter of the PTX, with real numeric addresses for each space,
runs the program for every input and notes the memory each marker really
reaches.  The final code of the compiler names, for the same marker, the one
memory it was built for.  A marker that reaches a memory it was not built for is
a silent wrong build.
"""
import collections, os, random, re, subprocess, sys

MARK = 0x100
MASK = (1 << 64) - 1
RUBBISH = 0x5a5a5a5a5a5a5a5a  # what a dead register is overwritten with
# where each space sits in the generic address space of the interpreter
GLOBAL, SHARED, LOCAL, TABLE, PARAM = 'global', 'shared', 'local', 'table', 'param'
BASE = {SHARED: 1 << 32, LOCAL: 0xff000000, TABLE: 0x7100000000, PARAM: 0x7300000000, GLOBAL: 0x7500000000}
G1, G2, OUT, SCR, PTRS = (BASE[GLOBAL] + i * 0x1000000 for i in range(5))
TA, TB = BASE[TABLE], BASE[TABLE] + 0x40
NSH = 64
# the slot of the frame a copy is made into, and the kinds of pointer a program
# that only copies a slot uses
COPY_SLOT = 32
COPY = ['sh', 'copy']


def width(op):
    """The number of bytes an access moves: one for a b8, four for a b32, eight for a b64."""
    last = op.split('.')[-1]
    return int(last[1:]) // 8 if last.startswith('b') else 8


def access_width(op):
    """The number of bytes an access moves: the width of one element times the
    number of the elements of a vector access."""
    n = 1
    for m in op.split('.'):
        if m.startswith('v') and m[1:].isdigit():
            n = int(m[1:])
    return width(op) * n



class Bad(Exception):
    pass


def where(a):
    for s in (SHARED, LOCAL):
        if BASE[s] <= a < BASE[s] + (1 << 20):
            return s
    for s in (TABLE, PARAM, GLOBAL):
        if BASE[s] <= a < BASE[s] + (1 << 32):
            return s
    raise Bad('address %x' % a)


class Gen:
    """One program.  The pointers of a pool are all valid; `sp` is the set of memories one may name."""

    def __init__(self, rnd, flavour):
        self.r, self.f = rnd, flavour
        self.lines, self.funcs, self.n = [], [], collections.Counter(rd=6, r=2)
        self.mark = 0
        self.ptrs, self.ints = [], []      # (register, set of memories) and small multiples of 4
        self.meta = {}                     # marker -> description
        self.slots, self.depth = [], 0

    def new(self, k):
        self.n[k] += 1
        return '%%%s%d' % (k, self.n[k])

    def e(self, op, dst, *src, g=None):
        self.lines.append(('i', g, op, dst, src))

    def marker(self, what):
        self.mark += 1
        self.meta[self.mark] = what
        return self.mark * MARK

    def ptr(self, want=None):
        c = [p for p in self.ptrs if want is None or want(p[1])]
        return self.r.choice(c) if c else None

    def int(self):
        return self.r.choice(self.ints)

    def add(self, reg, sp):
        self.ptrs.append((reg, frozenset(sp)))

    def cond(self):
        p, r = self.new('p'), self.new('r')
        self.e('and.b32', r, '%r1', str(1 << self.r.randrange(3)))
        self.e(self.r.choice(('setp.eq.u32', 'setp.ne.u32')), p, r, '0')
        return p

    # ---- where pointers come from
    def source(self, kind=None):
        r, d = self.r, self.new('rd')
        k = kind if kind else r.choice(('g', 'g', 'loaded', 'sh', 'tab', 'tab', 'tab', 'par', 'loc', 'argsh'))
        if k not in self.f and k != 'g':
            k = 'g'
        if k == 'g':
            self.e('mov.b64', d, r.choice(('%rd1', '%rd2')))
            sp = {GLOBAL}
        elif k == 'loaded':
            self.e('ld.global.b64', d, ('[]', '%rd4', 8 * r.randrange(2)))
            sp = {GLOBAL}
        elif k == 'argsh':
            # a kernel argument that is an offset into the shared window, made generic
            self.e('cvta.shared.u64', d, '%rd5')
            sp = {SHARED}
        elif k == 'sh':
            t = self.new('rd')
            self.e('mov.b64', t, 'sh')
            self.e('cvta.shared.u64', d, t)
            sp = {SHARED}
        elif k == 'tab':
            self.e('mov.b64', d, r.choice(('ta', 'tb')))
            if r.random() < .3:
                d2 = self.new('rd')
                self.e(r.choice(('cvta.global.u64', 'cvta.to.global.u64')), d2, d)
                d = d2
            sp = {TABLE}
        elif k == 'par':
            t = self.new('rd')
            self.e('mov.b64', t, 'k_s')
            self.e('cvta.param.u64', d, t)
            sp = {PARAM}
        else:
            t = self.new('rd')
            self.e('mov.b64', t, r.choice(('la', 'lb')))
            self.e('cvta.local.u64', d, t)
            sp = {LOCAL}
        self.add(d, sp)
        return (d, sp)

    # ---- what is done with them
    def wide(self):
        """cvt of a 64-bit register to a 32-bit type: the low bits."""
        d = self.new('r')

        self.e('cvt.u32.u64', d, '%rd5')
        self.use(d)

    def counts(self):
        """clz, popc and bfind of a register."""
        d = self.new('r')
        x = self.r.choice(('%r1', '%r2'))

        self.e(self.r.choice(('clz.b32', 'popc.b32', 'bfind.u32', 'bfind.s32')), d, x)
        self.use(d)

    def perm(self):
        """prmt of three registers."""
        d = self.new('r')
        mode = self.r.choice(('', '.f4e', '.b4e', '.rc8', '.ecl', '.ecr', '.rc16'))
        a = self.r.choice(('%r1', '%r2'))
        b = self.r.choice(('%r1', '%r2'))
        c = self.r.choice(('%r1', '%r2'))

        self.e('prmt.b32' + mode, d, a, b, c)
        self.use(d)

    def parvec(self):
        """A vector load of the parameter space: the parameter k_s."""
        # the whole access is at most 128 bits (the ISA)
        n, bits = self.r.choice(((2, 64), (4, 32)))
        regs = [self.new('r' if bits == 32 else 'rd') for _ in range(n)]

        vec = '{%s}' % ', '.join(regs)

        self.e('ld.param.v%d.b%d' % (n, bits), vec, ('[]', 'k_s', 0))
        for r in regs:
            self.use(r)

    def step(self):
        r = self.r
        ops = [self.source, self.offset, self.offset, self.select, self.branch, self.load, self.load, self.load,
               self.guarded, self.spill, self.spill2, self.gmem, self.call, self.diff, self.cross, self.cross, self.minmax, self.index,
               self.copy, self.counts, self.perm, self.parvec, self.wide]
        if r.random() < .15:
            ops += [self.halves, self.mask, self.store]
        if self.depth == 0:
            ops += [self.loop]
        r.choice(ops)()

    def offset(self):
        p, d = self.ptr(), self.new('rd')
        o = self.int() if self.r.random() < .6 else str(4 * self.r.randrange(4))
        a, b = (p[0], o) if self.r.random() < .7 or not o.startswith('%') else (o, p[0])
        self.e(self.r.choice(('add.s64', 'add.u64')), d, a, b)
        self.add(d, p[1])
        if self.r.random() < .3:
            d2 = self.new('rd')
            self.e('sub.s64', d2, d, o)
            self.add(d2, p[1])

    def index(self):
        d, k = self.new('rd'), self.r.randrange(3)
        if k == 0:
            self.e('mov.b64', d, '%rd5')
        elif k == 1:
            self.e('cvt.u64.u32', d, '%r2')
        else:
            t = self.new('rd')
            self.e('mov.b64', t, '%rd5')
            self.e('and.b64', d, t, '12')
        self.ints.append(d)

    def select(self):
        a, b, p, d = self.ptr(), self.ptr(), self.cond(), self.new('rd')
        self.e('selp.b64', d, a[0], b[0], p)
        self.add(d, a[1] | b[1])

    def minmax(self):
        a, d = self.ptr(), self.new('rd')
        b = self.ptr(lambda s: s == a[1])
        self.e(self.r.choice(('min.u64', 'max.u64')), d, a[0], b[0])
        self.add(d, a[1] | b[1])

    def guarded(self):
        a, b, d = self.ptr(), self.ptr(), self.new('rd')
        self.e('mov.b64', d, a[0])
        self.e('mov.b64', d, b[0], g=self.cond())
        self.add(d, a[1] | b[1])

    def label(self):
        self.n['L'] += 1
        return 'L%d' % self.n['L']

    def branch(self):
        a, b, p, d = self.ptr(), self.ptr(), self.cond(), self.new('rd')
        l1, l2 = self.label(), self.label()
        self.e('bra', None, l1, g=p)
        self.e('mov.b64', d, a[0])
        if self.depth < 2 and self.r.random() < .4:
            self.nested()
        self.e('bra', None, l2)
        self.lines.append(('l', l1))
        self.e('mov.b64', d, b[0])
        self.lines.append(('l', l2))
        self.add(d, a[1] | b[1])

    def nested(self):
        keep = (list(self.ptrs), list(self.ints), list(self.slots))
        self.depth += 1
        for _ in range(self.r.randrange(1, 4)):
            self.step()
        self.depth -= 1
        self.ptrs, self.ints, self.slots = keep

    def loop(self):
        a, b, d, n, p = self.ptr(), self.ptr(), self.new('rd'), self.new('r'), self.new('p')
        l = self.label()
        self.e('mov.b64', d, a[0])
        self.e('mov.b32', n, '0')
        self.lines.append(('l', l))
        self.add(d, a[1] | b[1])
        self.load((d, a[1] | b[1]))
        self.nested()
        self.e('mov.b64', d, b[0])
        self.e('add.u32', n, n, '1')
        self.e('setp.lt.u32', p, n, '2')
        self.e('bra', None, l, g=p)

    # ---- memory that holds pointers
    def slot(self):
        """The registers of a slot of the frame: one name, or two for the same bytes."""
        o = 8 * self.r.randrange(4)
        t = self.new('rd')
        self.e('mov.b64', t, 'fr')
        return t, o

    def spill(self):
        p, d = self.ptr(), self.new('rd')
        t, o = self.slot()
        self.e('st.local.b64', None, ('[]', t, o), p[0])
        if self.r.random() < .4:                    # a second store, guarded
            q = self.ptr()
            self.e('st.local.b64', None, ('[]', t, o), q[0], g=self.cond())
            p = (p[0], p[1] | q[1])
        if self.r.random() < .3:
            self.load()
        self.e('ld.local.b64', d, ('[]', t, o))
        self.add(d, p[1])

    def spill2(self):
        """A slot written through a second name of its address."""
        p, q, d, t2 = self.ptr(), self.ptr(), self.new('rd'), self.new('rd')
        t, o = self.slot()
        g = self.cond() if self.r.random() < .5 else None
        self.e('st.local.b64', None, ('[]', t, o), p[0])
        if self.r.random() < .3:
            t3 = self.new('rd')
            self.e('cvta.local.u64', t3, t)
            self.e('add.u64', t2, t3, str(o))
            self.e('st.b64', None, ('[]', t2, 0), q[0], g=g)
        else:
            self.e('add.u64', t2, t, str(o))
            self.e('st.local.b64', None, ('[]', t2, 0), q[0], g=g)
        self.e('ld.local.b64', d, ('[]', t, o))
        self.add(d, (p[1] | q[1]) if g else q[1])

    def gmem(self):
        p, d, o = self.ptr(), self.new('rd'), 8 * self.r.randrange(4)
        self.e('st.global.b64', None, ('[]', '%rd6', o), p[0])
        self.e('ld.global.b64', d, ('[]', '%rd6', o))
        self.add(d, p[1])

    def copy(self):
        """A copy of a slot of the frame, a byte at a time or four bytes at a time.

        The copy is made through an address inside the frame, so the compiler
        does not see the slot it copies: the address the copy holds must not be
        built as ordinary memory."""
        p = self.ptr(lambda s: SHARED in s and GLOBAL not in s) or self.ptr(lambda s: SHARED in s)
        if not p:
            return None
        t, o = self.slot()
        self.e('st.local.b64', None, ('[]', t, o), p[0])
        t2, t3, t4 = self.new('rd'), self.new('rd'), self.new('rd')
        self.e('cvta.local.u64', t2, t)
        self.e('add.u64', t3, t2, str(o))
        self.e('add.u64', t4, t2, str(COPY_SLOT))
        piece = self.r.choice((1, 4))
        for i in range(0, 8, piece):
            a, b, r = self.new('rd'), self.new('rd'), self.new('r')
            self.e('add.u64', a, t3, str(i))
            self.e('ld.b%d' % (piece * 8), r, ('[]', a, 0))
            self.e('add.u64', b, t4, str(i))
            self.e('st.b%d' % (piece * 8), None, ('[]', b, 0), r)
        d = self.new('rd')
        self.e('ld.local.b64', d, ('[]', t, COPY_SLOT))
        self.add(d, p[1])
        return (d, p[1])
    # ---- calls
    def call(self):
        r, f = self.r, 'f%d' % (len(self.funcs) + 1)
        k = r.choice(('id', 'two', 'store', 'read'))
        a, b, d = self.ptr(), self.ptr(), self.new('rd')
        if k == 'id':
            self.funcs.append((f, 'id', None))
            self.lines.append(('c', f, 'id', d, (a[0],)))
            self.add(d, a[1])
        elif k == 'two':
            self.funcs.append((f, 'two', None))
            self.lines.append(('c', f, 'two', d, (a[0], b[0], '%r1')))
            self.add(d, a[1] | b[1])
        elif k == 'store':
            t, o = self.slot()
            t2, t3 = self.new('rd'), self.new('rd')
            self.e('st.local.b64', None, ('[]', t, o), a[0])
            self.e('cvta.local.u64', t2, t)
            self.e('add.u64', t3, t2, str(o))
            self.funcs.append((f, 'store', None))
            self.lines.append(('c', f, 'store', None, (t3, b[0])))
            self.e('ld.local.b64', d, ('[]', t, o))
            self.add(d, b[1])
        else:
            sp, m = self.space(a[1]), self.marker('load in a function')
            self.funcs.append((f, 'read', (sp, m)))
            rr = self.new('r')
            self.lines.append(('c', f, 'read', rr, (a[0],)))
            self.use(rr)

    # ---- arithmetic on addresses
    def diff(self):
        """The distance of two addresses in one object, added to another pointer."""
        a = self.ptr()
        d1, d2, d3, q = self.new('rd'), self.new('rd'), self.new('rd'), self.ptr()
        self.e('add.s64', d1, a[0], self.int() if self.r.random() < .4 else str(4 * self.r.randrange(1, 4)))
        self.e('sub.s64', d2, d1, a[0])
        self.ints.append(d2)
        x = (q[0], d2) if self.r.random() < .6 else (d2, q[0])
        self.e('add.s64', d3, *x)
        self.add(d3, q[1])
        self.load((d3, q[1]))

    def cross(self):
        """add and sub with an address in each position: the distance of any two pointers, a negated
        address, and those results used again as the first or the second operand."""
        r, a, b = self.r, self.ptr(), self.ptr()
        n = lambda: self.new('rd')
        op = r.choice(('s64', 'u64'))
        k, d = r.randrange(6), n()
        if k == 0:                                  # b + (a - b), (a - b) + b
            t = n()
            self.e('sub.' + op, t, a[0], b[0])
            self.e('add.' + op, d, *((b[0], t) if r.random() < .5 else (t, b[0])))
        elif k == 1:                                # b - (b - a)
            t = n()
            self.e('sub.' + op, t, b[0], a[0])
            self.e('sub.' + op, d, b[0], t)
        elif k == 2:                                # x - (0 - a)
            t, o = n(), self.int()
            self.e('sub.' + op, t, '0', a[0])
            self.e('sub.' + op, d, o, t)
        elif k == 3:                                # (a + b) - b, (b + a) - b
            t = n()
            self.e('add.' + op, t, *((a[0], b[0]) if r.random() < .5 else (b[0], a[0])))
            self.e('sub.' + op, d, t, b[0])
        elif k == 4:                                # a - (b' - b), b' inside the object of b
            t, u, v, c = n(), n(), n(), 4 * r.randrange(1, 4)
            self.e('add.' + op, t, b[0], str(c))
            self.e('sub.' + op, u, b[0], t)
            self.e('sub.' + op, d, a[0], u)
        else:                                       # (b - b') + (a + c)
            t, u, v, c = n(), n(), n(), 4 * r.randrange(1, 4)
            self.e('add.' + op, t, b[0], str(c))
            self.e('sub.' + op, u, b[0], t)
            self.e('add.' + op, v, a[0], str(c))
            self.e('add.' + op, d, *((u, v) if r.random() < .5 else (v, u)))
        self.add(d, a[1])
        self.load((d, a[1]))

    def halves(self):
        p, d, a, b = self.ptr(), self.new('rd'), self.new('r'), self.new('r')
        self.e('mov.b64', '{%s, %s}' % (a, b), p[0])
        self.e('mov.b64', d, '{%s, %s}' % (a, b))
        self.add(d, p[1])

    def mask(self):
        p, d = self.ptr(), self.new('rd')
        self.e('and.b64', d, p[0], '-4')
        self.add(d, p[1])

    # ---- accesses with a marker
    def space(self, sp):
        """The space the access may name: '' or, when every memory allows it, .global."""
        if sp <= {GLOBAL, TABLE} and self.r.random() < .6:
            return '.global'
        return ''

    def use(self, reg):
        self.n['out'] += 1
        self.e('st.global.b32', None, ('[]', '%rd3', 4 * self.n['out']), reg)

    def load(self, p=None):
        p = p or self.ptr()
        d = self.new('r')
        self.e('ld%s.b32' % self.space(p[1]), d, ('[]', p[0], self.marker('load')))
        self.use(d)

    def store(self):
        p = self.ptr(lambda s: s <= {GLOBAL, SHARED, LOCAL})
        if p:
            self.e('st%s.b32' % self.space(p[1]), None, ('[]', p[0], self.marker('store')), '%r1')

    def build(self, size):
        self.ints = ['%rd5']
        for _ in range(3):
            self.source()
        for _ in range(size):
            self.step()
        self.load()
        return self

    def build_copy(self):
        """A program that copies a slot of the frame and uses the copy: the copy
        of a struct that holds the address of a shared object."""
        self.ints = ['%rd5']
        self.source('sh')
        c = self.copy()
        self.load(c if c else None)
        return self


FUNC = {
 'id': '.func (.param .b64 rv) %s(.param .b64 a)\n{ .reg .b64 %%x<3>; ld.param.b64 %%x1,[a]; st.param.b64 [rv],%%x1; ret; }\n',
 'two': '.func (.param .b64 rv) %s(.param .b64 a, .param .b64 b, .param .b32 c)\n{ .reg .b64 %%x<4>; .reg .b32 %%y<3>; .reg .pred %%q<2>;\n'
        'ld.param.b64 %%x1,[a]; ld.param.b64 %%x2,[b]; ld.param.b32 %%y1,[c]; and.b32 %%y2,%%y1,1; setp.eq.u32 %%q1,%%y2,0;\n'
        '@%%q1 bra M1; st.param.b64 [rv],%%x1; ret; M1: st.param.b64 [rv],%%x2; ret; }\n',
 'store': '.func %s(.param .b64 a, .param .b64 v)\n{ .reg .b64 %%x<3>; ld.param.b64 %%x1,[a]; ld.param.b64 %%x2,[v]; st.b64 [%%x1],%%x2; ret; }\n',
}


def text_op(o):
    return '[%s+%d]' % (o[1], o[2]) if isinstance(o, tuple) else o


def text(g):
    t = ['.version 8.0', '.target sm_80', '.address_size 64',
         '.global .align 4 .b32 ta[16] = {%s};' % ','.join(str(i + 1) for i in range(16)),
         '.global .align 4 .b32 tb[16] = {%s};' % ','.join(str(i + 101) for i in range(16)),
         '.shared .align 8 .b8 sh[%d];' % 16384]
    for f, k, x in g.funcs:
        if k == 'read':
            t.append('.func (.param .b32 rv) %s(.param .b64 a)\n{ .reg .b64 %%x<2>; .reg .b32 %%y<2>; ld.param.b64 %%x1,[a]; '
                     'ld%s.b32 %%y1,[%%x1+%d]; st.param.b32 [rv],%%y1; ret; }' % (f, x[0], x[1]))
        else:
            t.append(FUNC[k] % f)
    t.append('.visible .entry k(.param .u64 k_g1, .param .u64 k_g2, .param .u64 k_out, .param .u64 k_ptrs,\n'
             '  .param .u64 k_i, .param .u64 k_scr, .param .u32 k_c, .param .u32 k_j, .param .align 8 .b8 k_s[16])\n{')
    n = g.n
    t.append('.reg .pred %%p<%d>; .reg .b32 %%r<%d>; .reg .b64 %%rd<%d>;' % (n['p'] + 1, n['r'] + 1, n['rd'] + 1))
    t.append('.local .align 8 .b8 la[16384]; .local .align 8 .b8 lb[16384]; .local .align 8 .b8 fr[64];')
    for i, p in enumerate(('g1', 'g2', 'out', 'ptrs', 'i', 'scr')):
        t.append('ld.param.b64 %%rd%d,[k_%s];' % (i + 1, p))
    t.append('ld.param.b32 %r1,[k_c]; ld.param.b32 %r2,[k_j];')
    for s in g.lines:
        if s[0] == 'l':
            t.append(s[1] + ':')
        elif s[0] == 'c':
            _, f, k, d, args = s
            b = ['{']
            for i, a in enumerate(args):
                ty = '.b32' if a.startswith('%r') and not a.startswith('%rd') else '.b64'
                b.append('.param %s p%d; st.param%s [p%d],%s;' % (ty, i, ty, i, a))
            al = '(%s)' % ', '.join('p%d' % i for i in range(len(args)))
            if d:
                ty = '.b64' if d.startswith('%rd') else '.b32'
                b.append('.param %s r0; call (r0), %s, %s; ld.param%s %s,[r0]; }' % (ty, f, al, ty, d))
            else:
                b.append('call %s, %s; }' % (f, al))
            t.append(' '.join(b))
        else:
            _, gd, op, d, src = s
            ops = ([d] if d else []) + [text_op(o) for o in src]
            t.append('%s%s %s;' % ('@%s ' % gd if gd else '', op, ', '.join(ops)))
    t.append('ret;\n}')
    return '\n'.join(t) + '\n'


SYM = {'ta': TA, 'tb': TB, 'sh': 0, 'la': 0x1000, 'lb': 0x6000, 'fr': 0x100, 'k_s': 0x40}


class Machine:
    """The interpreter: numeric addresses for every space, the memories each marker reaches."""

    def __init__(self, g, c, i, j, seen, dead=None):
        self.g, self.seen = g, seen
        self.dead = dead or {}  # a label to the registers the liveness calls dead there
        self.v = {'%rd1': G1, '%rd2': G2, '%rd3': OUT, '%rd4': PTRS, '%rd5': i, '%rd6': SCR,
                  '%r1': c, '%r2': j}
        self.mem = {}                    # one byte per address
        self.put(PTRS, G1 + 0x2000, 8)
        self.put(PTRS + 8, G2 + 0x3000, 8)
        self.put(BASE[PARAM] + SYM['k_s'], 0x0f1e2d3c4b5a6978, 8)
        self.put(BASE[PARAM] + SYM['k_s'] + 8, 0x8796a5b4c3d2e1f0, 8)
        self.lab = {s[1]: n for n, s in enumerate(g.lines) if s[0] == 'l'}
        self.kinds = {f: x for f, k, x in g.funcs}
        self.pc = 0

    def val(self, o):
        if o in self.v:
            return self.v[o]
        if o in SYM:
            return SYM[o]
        if o.startswith('%'):
            raise Bad('undefined ' + o)
        return int(o) & MASK

    def access(self, op, a, off):
        full = (a + off) & MASK
        if '.shared' in op:
            full = BASE[SHARED] + full
        elif '.local' in op:
            full = BASE[LOCAL] + full
        elif '.param' in op:
            full = BASE[PARAM] + full
        s = where(full)
        if '.global' in op and s not in (GLOBAL, TABLE):
            raise Bad('%s reaches %s' % (op, s))
        if off >= MARK and off % MARK == 0:
            self.seen[off // MARK].add(s)
        return full

    def call(self, s):
        _, f, k, d, args = s
        a = [self.val(x) for x in args]
        if k == 'id':
            self.v[d] = a[0]
        elif k == 'two':
            self.v[d] = a[1] if a[2] & 1 == 0 else a[0]
        elif k == 'store':
            self.put(self.access('st', a[0], 0), a[1], 8)
        else:
            self.access('ld' + self.kinds[f][0], a[0], self.kinds[f][1])
            self.v[d] = 7

    def put(self, addr, value, n):
        """Store the n bytes of a value at an address."""
        for i in range(n):
            self.mem[addr + i] = (value >> (8 * i)) & 0xff

    def value(self, addr, n):
        """The value of the n bytes at an address."""
        v = 0
        for i in range(n):
            v |= self.mem.get(addr + i, 0) << (8 * i)
        return v

    def load(self, op, d, src):
        x = self.access(op, self.val(src[0][1]), src[0][2])
        n = access_width(op)
        regs = re.findall(r'%rd\d+|%r\d+', d) if d.startswith('{') else []
        if regs:
            # a vector load: each element has its own offset and width
            eb = n // len(regs)
            if not any(x + i in self.mem for i in range(n)):
                raise Bad('load of nothing')
            v = self.value(x, n)
            for i, r in enumerate(regs):
                self.v[r] = (v >> (8 * i * eb)) & ((1 << (8 * eb)) - 1)
            return
        default = 7 if d.startswith('%r') and not d.startswith('%rd') else None
        v = self.value(x, n) if any(x + i in self.mem for i in range(n)) else default
        self.v[d] = v
        if self.v[d] is None:
            raise Bad('load of nothing')

    def cvt(self, op, d, src):
        """cvt: the value of the source in the type of the destination.  The
        ISA reads the low bits of a register wider than the type."""
        v = self.val(src[0])
        bits = 32 if '.32' in op.split('.')[1] else 64

        self.v[d] = v & ((1 << bits) - 1)

    def move(self, o, op, d, src):
        val, v = self.val, self.v
        if o == 'mov' and d.startswith('{'):
            a, b = re.findall(r'%r\d+', d)
            v[a], v[b] = val(src[0]) & 0xffffffff, val(src[0]) >> 32
        elif o == 'mov' and src[0].startswith('{'):
            a, b = re.findall(r'%r\d+', src[0])
            v[d] = val(a) | val(b) << 32
        elif o in ('mov', 'cvt'):
            v[d] = val(src[0])
        else:
            sp = [x for x in (SHARED, LOCAL, PARAM) if x in op.split('.')]
            v[d] = val(src[0]) + (BASE[sp[0]] if sp else 0)

    def alu(self, o, op, d, src):
        a, b = self.val(src[0]), self.val(src[1])
        ops = {'add': lambda: (a + b) & (MASK if '64' in op else 0xffffffff),
               'sub': lambda: (a - b) & MASK, 'and': lambda: a & b, 'min': lambda: min(a, b),
               'max': lambda: max(a, b), 'selp': lambda: a if self.val(src[2]) else b,
               'setp': lambda: int({'eq': a == b, 'ne': a != b, 'lt': a < b}[op.split('.')[1]])}
        if o not in ops:
            raise Bad(op)
        self.v[d] = ops[o]()

    def count(self, o, op, d, src):
        """clz, popc and bfind: the counts of the ISA."""
        bits = 64 if '64' in op else 32
        x = self.val(src[0]) & ((1 << bits) - 1)
        if o == 'clz':
            v = bits - x.bit_length()
        elif o == 'popc':
            v = bin(x).count('1')
        else:
            msb = bits - 1
            if '.s' in op and (x & (1 << msb)):
                x = ~x & ((1 << bits) - 1)
            v = msb
            while v >= 0 and not (x & (1 << v)):
                v -= 1
            if v < 0:
                v = 0xffffffff
            elif 'shiftamt' in op:
                v = msb - v
        self.v[d] = v

    def permute(self, op, d, src):
        """prmt: the permutation of the bytes of two registers."""
        a, b, c = self.val(src[0]), self.val(src[1]), self.val(src[2])
        # Formulas and not the table of the manual (9.7.10.7), which the compiler
        # holds: a slip in a copied row would be the same on both sides.  n is
        # the two low bits of the control, k the byte of the result from the low end.
        picks = {
            '.f4e': lambda n, k: n + k,                  # the bytes from n on
            '.b4e': lambda n, k: (n - k) % 8,            # from n down, through 0 to 7
            '.rc8': lambda n, k: n,                      # one byte four times
            '.ecl': max,                                 # the low bytes are held at n
            '.ecr': min,                                 # the high bytes are held at n
            '.rc16': lambda n, k: 2 * (n & 1) + (k & 1),  # one half twice
        }
        pick = next((f for m, f in picks.items() if m in op), None)
        src_bytes = [(a >> (8 * i)) & 0xff for i in range(4)]
        src_bytes += [(b >> (8 * i)) & 0xff for i in range(4)]
        r = 0
        for k in range(4):
            if pick:
                byte = src_bytes[pick(c & 3, k)]
            else:
                sel = (c >> (4 * k)) & 0xf
                byte = src_bytes[sel & 7]
                if sel & 8:
                    byte = 0xff if byte & 0x80 else 0
            r |= byte << (8 * k)
        self.v[d] = r

    def insn(self, s):
        _, gd, op, d, src = s
        if gd and not self.val(gd):
            return
        o = op.split('.')[0]
        if o == 'bra':
            self.pc = self.lab[src[0]]
        elif o == 'ld':
            self.load(op, d, src)
        elif o == 'st':
            x = self.access(op, self.val(src[0][1]), src[0][2])
            self.put(x, self.val(src[1]), width(op))
        elif o == 'cvt':
            self.cvt(op, d, src)
        elif o in ('mov', 'cvta'):
            self.move(o, op, d, src)
        elif o in ('clz', 'popc', 'bfind'):
            self.count(o, op, d, src)
        elif o == 'prmt':
            self.permute(op, d, src)
        else:
            self.alu(o, op, d, src)

    def go(self):
        steps = 0
        while self.pc < len(self.g.lines):
            s = self.g.lines[self.pc]
            self.pc += 1
            steps += 1
            if steps > 20000:
                raise Bad('no end')
            if s[0] == 'c':
                self.call(s)
            elif s[0] == 'l':
                self.discard(s[1])
            else:
                self.insn(s)

    def discard(self, label):
        """At a label a register that is dead there holds rubbish from now on."""
        for reg in self.dead.get(label, ()):
            if reg not in self.v:
                continue
            if reg.startswith('%p'):
                self.v[reg] = 0 if self.v[reg] else 1
            else:
                self.v[reg] = (~self.v[reg] ^ RUBBISH) & MASK


def run(g, c, i, j, seen, dead=None):
    """Interpret the program: the memories each marker reaches go to `seen`."""
    Machine(g, c, i, j, seen, dead).go()


def emitted(err):
    """The memory each marker was built for, from the final code."""
    out = collections.defaultdict(set)
    for l in err.split('\n'):
        if '// delay' not in l:
            continue
        m = re.search(r'\b(ld|st|atom\S*)\.(global|shared|local)\b.*?\[(.*?)\]', l) or re.search(r'(c)\[0x([01])\]\[(.*?)\]', l)
        if not m:
            continue
        kind = {'0': PARAM, '1': TABLE}.get(m.group(2), m.group(2))
        off = [int(x, 0) for x in re.findall(r'(?<![\w.])[+]?(-?0x[0-9a-f]+|-?\d+)(?![\w.])', m.group(3))]
        k = max(off) % 0x4000 // MARK if off else 0
        if k:
            out[k].add(kind)
    return out


def judge(g, nc, env):
    seen = collections.defaultdict(set)
    try:
        for c in range(8):
            for i in (0, 4, 12):
                run(g, c, i, 8, seen)
    except (Bad, KeyError, TypeError):
        return None
    r = subprocess.run([nc, '--sm', '80'], input=text(g).encode(), capture_output=True, env=env, timeout=120)
    if r.returncode:
        return None
    em = emitted(r.stderr.decode(errors='replace'))
    return [(k, sorted(s), sorted(em[k])) for k, s in seen.items() if k in em and (len(em[k]) > 1 or s - em[k])]


def reduce(g, nc, env):
    """Take statements out while a marker is still wrong."""
    again = True
    while again:
        again = False
        for n in range(len(g.lines) - 1, -1, -1):
            keep = g.lines
            g.lines = keep[:n] + keep[n + 1:]
            if judge(g, nc, env):
                again = True
            else:
                g.lines = keep
    return g
