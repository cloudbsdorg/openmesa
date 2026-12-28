# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The card programs of memory, threads and control: atomics, barriers and shared memory, shuffles and votes, local
and constant memory, cp.async, calls and loops."""
import math

from card_prog import Program, BLOCK, MASK32


def small_values(rng, n, words=1, wide=0):
    """Rows of words that are mostly small, so that the lanes of a warp share values."""
    return [[rng.randrange(8) if rng.randrange(4) else rng.getrandbits(32) for _ in range(words)]
            for _ in range(n)]


def random_rows(words):
    return lambda rng, n: [[rng.getrandbits(32) for _ in range(words)] for _ in range(n)]


def atomics():
    n = 4 * BLOCK * 4
    body = """\tatom.global.add.u32 %r8, [%rd3+0], %a0;
\tatom.global.min.u32 %r8, [%rd3+4], %a0;
\tatom.global.max.u32 %r8, [%rd3+8], %a0;
\tatom.global.or.b32 %r8, [%rd3+12], %a0;
\tatom.global.and.b32 %r8, [%rd3+16], %a0;
\tatom.global.xor.b32 %r8, [%rd3+20], %a0;
\tatom.global.add.u32 %r8, [%rd3+24], 1;
\tatom.global.max.s32 %r8, [%rd3+28], %a0;
\tmov.u32 %o0, %r5;
"""

    def scratch(rows):
        a = [r[0] for r in rows]
        s = lambda x: x - (1 << 32) if x >> 31 else x
        x = 0
        for v in a:
            x ^= v
        o = 0
        for v in a:
            o |= v
        an = MASK32
        for v in a:
            an &= v
        return [sum(a) & MASK32, min(a), max(a), o, an, x, len(a), max(a, key=s)]
    p = Program("atomics", body, 1, 1, random_rows(1), lambda r: [0], ["int"], n=n,
                scratch=[0, MASK32, 0, 0, MASK32, 0, 0, 0x80000000], ref_scratch=scratch)
    p.ref = None
    p.ref_all = lambda rows: [[i] for i in range(len(rows))]
    return p


SHARED_TILE = ".shared .align 4 .b8 tile[512];\n"
TILE_ADDR = """\tmov.u64 %rd8, tile;
\tmul.wide.u32 %rd9, %r4, 4;
\tadd.u64 %rd10, %rd8, %rd9;
"""


def shared_reverse():
    body = TILE_ADDR + """\tst.shared.b32 [%rd10], %a0;
\tbar.sync 0;
\tsub.u32 %r8, 127, %r4;
\tmul.wide.u32 %rd11, %r8, 4;
\tadd.u64 %rd12, %rd8, %rd11;
\tld.shared.b32 %o0, [%rd12];
"""

    def ref_all(rows):
        return [[rows[i - i % BLOCK + BLOCK - 1 - i % BLOCK][0]] for i in range(len(rows))]
    p = Program("shared_reverse", body, 1, 1, random_rows(1), None, ["int"], decls=SHARED_TILE)
    p.ref_all = ref_all
    return p


def shared_reduce():
    body = TILE_ADDR + """\tst.shared.b32 [%rd10], %a0;
\tbar.sync 0;
\tadd.u32 %r8, %r4, 1;
\tand.b32 %r8, %r8, 127;
\tmul.wide.u32 %rd11, %r8, 4;
\tadd.u64 %rd12, %rd8, %rd11;
\tld.shared.b32 %r9, [%rd12];
\tadd.u32 %o0, %a0, %r9;
\tbar.sync 0;
\tmov.u32 %r10, 64;
LOOP:
\tsetp.ge.u32 %p1, %r4, %r10;
\t@%p1 bra SKIP;
\tadd.u32 %r11, %r4, %r10;
\tmul.wide.u32 %rd13, %r11, 4;
\tadd.u64 %rd14, %rd8, %rd13;
\tld.shared.b32 %r12, [%rd14];
\tld.shared.b32 %r13, [%rd10];
\tadd.u32 %r13, %r13, %r12;
\tst.shared.b32 [%rd10], %r13;
SKIP:
\tbar.sync 0;
\tshr.u32 %r10, %r10, 1;
\tsetp.ne.u32 %p2, %r10, 0;
\t@%p2 bra LOOP;
\tld.shared.b32 %o1, [%rd8];
"""

    def ref_all(rows):
        out = []
        for i in range(len(rows)):
            base = i - i % BLOCK
            blk = [rows[base + k][0] for k in range(BLOCK)]
            out.append([(rows[i][0] + blk[(i % BLOCK + 1) % BLOCK]) & MASK32, sum(blk) & MASK32])
        return out
    p = Program("shared_reduce", body, 1, 2, random_rows(1), None, ["int", "int"], decls=SHARED_TILE)
    p.ref_all = ref_all
    return p


def warp_shuffle():
    body = """\tshfl.sync.idx.b32 %o0, %a0, 5, 0x1f, 0xffffffff;
\tshfl.sync.up.b32 %o1, %a0, 1, 0, 0xffffffff;
\tshfl.sync.down.b32 %o2, %a0, 3, 0x1f, 0xffffffff;
\tshfl.sync.bfly.b32 %o3, %a0, 4, 0x1f, 0xffffffff;
\tand.b32 %r8, %a0, 1;
\tsetp.ne.u32 %p1, %r8, 0;
\tvote.sync.ballot.b32 %o4, %p1, 0xffffffff;
\tvote.sync.any.pred %p2, %p1, 0xffffffff;
\tvote.sync.all.pred %p3, %p1, 0xffffffff;
\tselp.u32 %r9, 1, 0, %p2;
\tselp.u32 %r10, 2, 0, %p3;
\tor.b32 %o5, %r9, %r10;
\tredux.sync.add.u32 %o6, %a0, 0xffffffff;
\tmatch.any.sync.b32 %o7, %a0, 0xffffffff;
"""

    def ref_all(rows):
        out = []
        for base in range(0, len(rows), 32):
            w = [rows[base + l][0] for l in range(32)]
            ball = sum((w[l] & 1) << l for l in range(32))
            flags = (1 if ball else 0) | (2 if ball == MASK32 else 0)
            tot = sum(w) & MASK32
            for l in range(32):
                m = sum(1 << k for k in range(32) if w[k] == w[l])
                out.append([w[5], w[l - 1] if l >= 1 else w[l], w[l + 3] if l + 3 < 32 else w[l], w[l ^ 4],
                            ball, flags, tot, m])
        return out
    p = Program("warp_shuffle", body, 1, 8, lambda rng, n: small_values(rng, n), None, ["int"] * 8, needs_sm=80)
    p.ref_all = ref_all
    return p


def local_memory():
    body = """\tmov.u64 %rd8, buf;
\tmov.u32 %r8, 0;
FILL:
\tmul.wide.u32 %rd9, %r8, 4;
\tadd.u64 %rd10, %rd8, %rd9;
\tadd.u32 %r9, %r8, 1;
\tmul.lo.u32 %r9, %r9, %a1;
\txor.b32 %r9, %r9, %a0;
\tst.local.b32 [%rd10], %r9;
\tadd.u32 %r8, %r8, 1;
\tsetp.lt.u32 %p1, %r8, 8;
\t@%p1 bra FILL;
\tand.b32 %r10, %a0, 7;
\tmul.wide.u32 %rd11, %r10, 4;
\tadd.u64 %rd12, %rd8, %rd11;
\tld.local.b32 %o0, [%rd12];
\tshr.u32 %r11, %a1, 4;
\tand.b32 %r11, %r11, 7;
\tmul.wide.u32 %rd13, %r11, 4;
\tadd.u64 %rd14, %rd8, %rd13;
\tld.local.b32 %o1, [%rd14];
\tst.local.b32 [%rd12], %a1;
\tld.local.b32 %o2, [%rd12];
\tld.local.b32 %o3, [%rd14];
"""

    def ref(r):
        a0, a1 = r
        buf = [(((i + 1) * a1) & MASK32) ^ a0 for i in range(8)]
        i0, i1 = a0 & 7, (a1 >> 4) & 7
        o0, o1 = buf[i0], buf[i1]
        buf[i0] = a1
        return [o0, o1, buf[i0], buf[i1]]
    return Program("local_memory", body, 2, 4, random_rows(2), ref, ["int"] * 4, decls="", funcs="",
                   note="a local array with dynamic indices, in a loop")


def local_with_decl():
    p = local_memory()
    p.decls = ""
    p.body = "\t.local .align 4 .b8 buf[32];\n" + p.body
    return p


def const_tables():
    decls = """.const .align 4 .b32 tabA[8] = {11, 22, 33, 44, 55, 66, 77, 88};
.const .align 4 .b32 tabB[8] = {101, 202, 303, 404, 505, 606, 707, 808};
.global .align 4 .b32 gtab[4] = {7, 14, 21, 28};
"""
    body = """\tmov.u64 %rd8, tabA;
\tmov.u64 %rd9, tabB;
\tand.b32 %r8, %a0, 7;
\tand.b32 %r9, %a1, 1;
\tsetp.ne.u32 %p1, %r9, 0;
\tselp.u64 %rd10, %rd9, %rd8, %p1;
\tmul.wide.u32 %rd11, %r8, 4;
\tadd.u64 %rd12, %rd10, %rd11;
\tld.global.b32 %o0, [%rd12];
\tld.const.b32 %o1, [tabA+8];
\tld.const.b32 %o2, [%rd8+%d];
\tand.b32 %r10, %a1, 3;
\tmul.wide.u32 %rd13, %r10, 4;
\tmov.u64 %rd14, gtab;
\tadd.u64 %rd15, %rd14, %rd13;
\tld.global.b32 %o3, [%rd15];
"""
    body = body.replace("[%rd8+%d]", "[%rd8+12]")
    tabA = [11, 22, 33, 44, 55, 66, 77, 88]
    tabB = [101, 202, 303, 404, 505, 606, 707, 808]
    gtab = [7, 14, 21, 28]

    def ref(r):
        a0, a1 = r
        t = tabB if a1 & 1 else tabA
        return [t[a0 & 7], tabA[2], tabA[3], gtab[a1 & 3]]
    return Program("const_tables", body, 2, 4, random_rows(2), ref, ["int"] * 4, decls=decls,
                   note="a select of the addresses of two tables, read through the address")


def cp_async():
    def rows(rng, n):
        return [[rng.getrandbits(32) for _ in range(4)] + [rng.getrandbits(32)] + [0, 0, 0] for _ in range(n)]
    body = """\tmov.u64 %rd8, sh;
\tmul.wide.u32 %rd9, %r4, 16;
\tadd.u64 %rd10, %rd8, %rd9;
\trem.u32 %r8, %a4, 17;
\tcp.async.cg.shared.global [%rd10], [%rd4], 16, %r8;
\tcp.async.commit_group;
\tcp.async.wait_all;
\tld.shared.b32 %o0, [%rd10];
\tld.shared.b32 %o1, [%rd10+4];
\tld.shared.b32 %o2, [%rd10+8];
\tld.shared.b32 %o3, [%rd10+12];
\tsetp.eq.u32 %p1, %r8, 16;
\tcp.async.ca.shared.global [%rd10], [%rd4+16], 4, %p1;
\tcp.async.wait_group 0;
\tld.shared.b32 %o4, [%rd10];
"""

    def ref(r):
        size = r[4] % 17
        data = b"".join(w.to_bytes(4, "little") for w in r[:4])
        kept = data[:size] + bytes(16 - size)
        words = [int.from_bytes(kept[i:i + 4], "little") for i in range(0, 16, 4)]
        return words + [0 if size == 16 else r[4]]
    p = Program("cp_async", body, 8, 5, rows, ref, ["int"] * 5, decls=".shared .align 16 .b8 sh[2048];\n",
                note="cp.async.cg with src-size, then .ca of the next word with ignore-src (zero when the first copy was whole)")
    return p


def calls():
    funcs = """.func (.param .b32 rv) addmul(.param .b32 x, .param .b32 y)
{
\t.reg .b32 %t<4>;
\tld.param.b32 %t0, [x];
\tld.param.b32 %t1, [y];
\tmad.lo.u32 %t2, %t0, %t1, %t0;
\tst.param.b32 [rv+0], %t2;
\tret;
}
.func (.param .b32 rv) twice(.param .b32 x, .param .b32 y)
{
\t.reg .b32 %t<6>;
\t.param .b32 pa;
\t.param .b32 pb;
\t.param .b32 pr;
\tld.param.b32 %t0, [x];
\tld.param.b32 %t1, [y];
\tst.param.b32 [pa+0], %t0;
\tst.param.b32 [pb+0], %t1;
\tcall.uni (pr), addmul, (pa, pb);
\tld.param.b32 %t2, [pr+0];
\tst.param.b32 [pa+0], %t2;
\tcall.uni (pr), addmul, (pa, pb);
\tld.param.b32 %t3, [pr+0];
\tst.param.b32 [rv+0], %t3;
\tret;
}
"""
    body = """\t{
\t.param .b32 pa;
\t.param .b32 pb;
\t.param .b32 pr;
\tst.param.b32 [pa+0], %a0;
\tst.param.b32 [pb+0], %a1;
\tcall.uni (pr), addmul, (pa, pb);
\tld.param.b32 %o0, [pr+0];
\tcall.uni (pr), twice, (pa, pb);
\tld.param.b32 %o1, [pr+0];
\t}
"""

    def ref(r):
        a, b = r
        f = lambda x, y: (x * y + x) & MASK32
        return [f(a, b), f(f(a, b), b)]
    return Program("calls", body, 2, 2, random_rows(2), ref, ["int"] * 2, funcs=funcs)


def loops():
    body = """\tmov.u32 %r8, %a0;
\tmov.u32 %r9, %a1;
\tmov.u32 %r10, 0;
\tor.b32 %r9, %r9, 1;
GCD:
\tsetp.eq.u32 %p1, %r9, 0;
\t@%p1 bra DONE;
\trem.u32 %r11, %r8, %r9;
\tmov.u32 %r8, %r9;
\tmov.u32 %r9, %r11;
\tadd.u32 %r10, %r10, 1;
\tbra GCD;
DONE:
\tmov.u32 %o0, %r8;
\tmov.u32 %o1, %r10;
"""

    def ref(r):
        a, b = r[0], r[1] | 1
        steps = 0
        while b:
            a, b = b, a % b
            steps += 1
        return [a, steps]
    return Program("loops", body, 2, 2, random_rows(2), ref, ["int"] * 2, note="Euclid's loop with data dependent exits")


def recursion():
    """A function that calls itself with a constant argument (clang's cn_ph_bitsi, a recursion of depth two), and two functions
    that call one another with constants (depth three): built as copies of one another, never on a stack."""
    funcs = """
.func (.param .b64 rv) f(.param .b32 x)
{
\t.reg .pred %t<4>;
\t.reg .b32 %u<9>;
\t.reg .b64 %w<11>;
\tld.param.b32 %u1, [x];
\tsetp.gt.s32 %t1, %u1, 0;
\t@%t1 bra POS;
\tsetp.gt.s32 %t3, %u1, -63;
\tmov.b64 %w10, 0;
\t@!%t3 bra OUT;
\tsub.s32 %u7, 1, %u1;
\tcvt.u64.u32 %w1, %u7;
\t{
\t.param .b32 q0;
\t.param .b64 qr;
\tst.param.b32 [q0], 1;
\tcall.uni (qr), f, (q0);
\tld.param.b64 %w9, [qr];
\t}
\tcvt.u32.u64 %u8, %w1;
\tshr.u64 %w10, %w9, %u8;
\tbra OUT;
POS:
\tcvt.u64.u32 %w10, %u1;
\tmul.lo.u64 %w10, %w10, 3;
OUT:
\tst.param.b64 [rv], %w10;
\tret;
}
.func (.param .b32 rv) g(.param .b32 k)
{
\t.reg .pred %t<2>;
\t.reg .b32 %u<6>;
\tld.param.b32 %u1, [k];
\tsetp.eq.s32 %t1, %u1, 0;
\t@%t1 bra BASE;
\tsub.s32 %u2, %u1, 1;
\t{
\t.param .b32 a0;
\t.param .b32 ar;
\tst.param.b32 [a0], %u2;
\tcall.uni (ar), h, (a0);
\tld.param.b32 %u3, [ar];
\t}
\tst.param.b32 [rv], %u3;
\tret;
BASE:
\tmov.b32 %u4, 1;
\tst.param.b32 [rv], %u4;
\tret;
}
.func (.param .b32 rv) h(.param .b32 k)
{
\t.reg .pred %t<2>;
\t.reg .b32 %u<6>;
\tld.param.b32 %u1, [k];
\tsetp.eq.s32 %t1, %u1, 0;
\t@%t1 bra BASE;
\tsub.s32 %u2, %u1, 1;
\t{
\t.param .b32 a0;
\t.param .b32 ar;
\tst.param.b32 [a0], %u2;
\tcall.uni (ar), g, (a0);
\tld.param.b32 %u3, [ar];
\t}
\tst.param.b32 [rv], %u3;
\tret;
BASE:
\tmov.b32 %u4, 0;
\tst.param.b32 [rv], %u4;
\tret;
}
"""
    body = """\t{
\t.param .b32 p0;
\t.param .b64 pr;
\tst.param.b32 [p0], %a0;
\tcall.uni (pr), f, (p0);
\tld.param.b64 %rd8, [pr];
\t}
\tmov.b64 {%o0, %o1}, %rd8;
\t{
\t.param .b32 p1;
\t.param .b32 p1r;
\tmov.b32 %r8, 2;
\tst.param.b32 [p1], %r8;
\tcall.uni (p1r), g, (p1);
\tld.param.b32 %r9, [p1r];
\t}
\tadd.u32 %o2, %r9, %a0;
"""

    def rows(rng, n):
        small = [[x & MASK32] for x in range(-80, 81)]
        return (small + [[rng.getrandbits(32)] for _ in range(n)])[:n]

    def ref(r):
        x = r[0] - (1 << 32) if r[0] >> 31 else r[0]
        f = 3 * r[0] if x > 0 else ((3 >> (1 - x)) if x > -63 else 0)
        return [f & MASK32, f >> 32, (1 + r[0]) & MASK32]
    return Program("recursion", body, 1, 3, rows, ref, ["int"] * 3, funcs=funcs,
                   note="a recursion of depth two (constant inner argument) and two functions that call one another, built as copies")


PROGRAMS = [atomics, shared_reverse, shared_reduce, warp_shuffle, local_with_decl, const_tables, cp_async, calls, loops, recursion]
