# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The card programs of the .param objects of a call: an object stored whole and read with another width or offset (in the
function that declares it and in the function it is passed to), and the copies of a recursion that share an object."""
from card_prog import Program, MASK32, int_rows


def param_width():
    """A word stored in an object of a call and read as halves; the callee reads the low half of its argument, the caller the
    high half of the result."""
    funcs = """
.func (.param .b32 rv) lowhalf(.param .b32 a)
{
\t.reg .b32 %u<3>;
\t.reg .b16 %hh<2>;
\tld.param.b16 %hh1, [a];
\tcvt.u32.u16 %u1, %hh1;
\tst.param.b32 [rv], %u1;
\tret;
}
.func (.param .b32 rv) same(.param .b32 a)
{
\t.reg .b32 %u<3>;
\tld.param.b32 %u1, [a];
\tst.param.b32 [rv], %u1;
\tret;
}
"""
    body = """\t{
\t.param .b32 q;
\tst.param.b32 [q], %a0;
\tld.param.b16 %h1, [q];
\tcvt.u32.u16 %o0, %h1;
\tld.param.b16 %h2, [q+2];
\tcvt.u32.u16 %o1, %h2;
\t}
\t{
\t.param .b32 q;
\t.param .b32 r;
\tst.param.b32 [q], %a0;
\tcall.uni (r), lowhalf, (q);
\tld.param.b32 %o2, [r];
\t}
\t{
\t.param .b32 q;
\t.param .b32 r;
\tst.param.b32 [q], %a0;
\tcall.uni (r), same, (q);
\tld.param.b16 %h3, [r+2];
\tcvt.u32.u16 %o3, %h3;
\t}
\t{
\t.param .b32 q;
\tst.param.b32 [q], %a0;
\tld.param.b32 %o4, [q];
\t}
"""
    return Program("param_width", body, 1, 5, lambda rng, n: int_rows(1)(rng, n),
                   lambda r: [r[0] & 0xffff, r[0] >> 16, r[0] & 0xffff, r[0] >> 16, r[0]], ["int"] * 5, funcs=funcs,
                   note="an object of a call stored whole and read as halves, in one function and through a call")


def recursion_shared():
    """h(x) = 10 * x for x <= 1, else h(1) + x: the copy stores 1 in its object q for its call, the inner copy stores in the
    same q, and the outer copy reads only the result of its call."""
    funcs = """
.func (.param .b32 rv) h(.param .b32 x)
{
\t.reg .pred %t<2>;
\t.reg .b32 %u<6>;
\tld.param.b32 %u1, [x];
\tsetp.le.s32 %t1, %u1, 1;
\t@%t1 bra BASE;
\t{
\t.param .b32 q;
\t.param .b32 qr;
\tst.param.b32 [q], 1;
\tcall.uni (qr), h, (q);
\tld.param.b32 %u2, [qr];
\t}
\tadd.s32 %u3, %u2, %u1;
\tst.param.b32 [rv], %u3;
\tret;
BASE:
\tmul.lo.s32 %u4, %u1, 10;
\tst.param.b32 [rv], %u4;
\tret;
}
"""
    body = """\t{
\t.param .b32 p0;
\t.param .b32 pr;
\tst.param.b32 [p0], %a0;
\tcall.uni (pr), h, (p0);
\tld.param.b32 %o0, [pr];
\t}
"""

    def ref(r):
        x = r[0] - (1 << 32) if r[0] >> 31 else r[0]
        return [(10 * x if x <= 1 else 10 + x) & MASK32]
    return Program("recursion_shared", body, 1, 1, lambda rng, n: int_rows(1)(rng, n), ref, ["int"], funcs=funcs,
                   note="copies of a recursion that share the object of their call: the outer copy reads only its result")


def recursion_frames():
    """h(x, y) = y for x <= 0, else h(x - 1, y) + (x - 1): each copy has objects of its own.  The copy reads its argument object q
    after the call (the called copy stored in its own), and stores 7 in the object that received the result after it stored its
    own result (the called copy did that too, to its caller's object of its own)."""
    funcs = """
.func (.param .b32 rv) h(.param .b32 x, .param .b32 y)
{
\t.reg .pred %t<2>;
\t.reg .b32 %u<8>;
\tld.param.b32 %u1, [x];
\tld.param.b32 %u2, [y];
\tsetp.le.s32 %t1, %u1, 0;
\t@%t1 bra BASE;
\t{
\t.param .b32 q;
\t.param .b32 qy;
\t.param .b32 r;
\tsub.s32 %u3, %u1, 1;
\tst.param.b32 [q], %u3;
\tst.param.b32 [qy], %u2;
\tcall.uni (r), h, (q, qy);
\tld.param.b32 %u4, [r];
\tld.param.b32 %u5, [q];
\tadd.s32 %u6, %u4, %u5;
\tst.param.b32 [rv], %u6;
\tst.param.b32 [r], 7;
\tret;
\t}
BASE:
\tst.param.b32 [rv], %u2;
\tret;
}
"""
    body = """\t{
\t.param .b32 p0;
\t.param .b32 p1;
\t.param .b32 pr;
\tmov.b32 %r8, 2;
\tst.param.b32 [p0], %r8;
\tst.param.b32 [p1], %a0;
\tcall.uni (pr), h, (p0, p1);
\tld.param.b32 %o0, [pr];
\t}
\t{
\t.param .b32 p0;
\t.param .b32 p1;
\t.param .b32 pr;
\tmov.b32 %r8, 1;
\tst.param.b32 [p0], %r8;
\tst.param.b32 [p1], %a0;
\tcall.uni (pr), h, (p0, p1);
\tld.param.b32 %o1, [pr];
\t}
"""
    return Program("recursion_frames", body, 1, 2, lambda rng, n: int_rows(1)(rng, n),
                   lambda r: [(r[0] + 1) & MASK32, r[0]], ["int"] * 2, funcs=funcs,
                   note="copies of a recursion with objects of their own: read after the call, store after the result")


PROGRAMS = [param_width, recursion_shared, recursion_frames]
