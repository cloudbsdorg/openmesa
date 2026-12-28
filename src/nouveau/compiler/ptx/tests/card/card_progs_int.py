# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The card programs of the integer instructions."""
from card_prog import Program, MASK32, int_rows


def s32(x):
    x &= MASK32
    return x - (1 << 32) if x >> 31 else x


def int_arith():
    def ref(r):
        a, b = r
        return [(a + b) & MASK32, (a - b) & MASK32, (a * b) & MASK32, (s32(a) * s32(b) + a) & MASK32,
                min(s32(a), s32(b)) & MASK32, max(a, b), abs(s32(a)) & MASK32, -b & MASK32]
    body = """\tadd.u32 %o0, %a0, %a1;
\tsub.u32 %o1, %a0, %a1;
\tmul.lo.u32 %o2, %a0, %a1;
\tmad.lo.s32 %o3, %a0, %a1, %a0;
\tmin.s32 %o4, %a0, %a1;
\tmax.u32 %o5, %a0, %a1;
\tabs.s32 %o6, %a0;
\tneg.s32 %o7, %a1;
"""
    return Program("int_arith", body, 2, 8, lambda rng, n: int_rows(2)(rng, n), ref, ["int"] * 8)


def int_hilo():
    def ref(r):
        a, b = r
        return [(a * b) >> 32, (s32(a) * s32(b) >> 32) & MASK32, (a * b) & MASK32,
                (a * b + b) & MASK32, ((a * b >> 32) + a) & MASK32, a ^ b, a & ~b & MASK32, (a | b) & MASK32]
    body = """\tmul.hi.u32 %o0, %a0, %a1;
\tmul.hi.s32 %o1, %a0, %a1;
\tmul.lo.u32 %o2, %a0, %a1;
\tmad.lo.u32 %o3, %a0, %a1, %a1;
\tmad.hi.u32 %o4, %a0, %a1, %a0;
\txor.b32 %o5, %a0, %a1;
\tnot.b32 %r9, %a1;
\tand.b32 %o6, %a0, %r9;
\tor.b32 %o7, %a0, %a1;
"""
    return Program("int_hilo", body, 2, 8, lambda rng, n: int_rows(2)(rng, n), ref, ["int"] * 8)


def int_bits():
    # PTX ISA 9.7.9.8 (shl) and 9.7.9.9 (shr): "Shift amounts greater than the register width N are clamped to N."
    # So a count of 32 or more shifts every bit out (shl, shr.u32), or fills with the sign (shr.s32).
    def shl(a, b):
        return (a << b) & MASK32 if b < 32 else 0

    def ref(r):
        a, b = r
        shr_u = a >> b if b < 32 else 0
        shr_s = (s32(a) >> min(b, 31)) & MASK32
        bfind = a.bit_length() - 1 if a else MASK32
        return [shl(a, b), shr_u, shr_s, bin(a).count("1"), 32 - a.bit_length(), bfind,
                bfe_u32(a, 8, 12), (a if a & 1 else b)]
    body = """\tshl.b32 %o0, %a0, %a1;
\tshr.u32 %o1, %a0, %a1;
\tshr.s32 %o2, %a0, %a1;
\tpopc.b32 %o3, %a0;
\tclz.b32 %o4, %a0;
\tbfind.u32 %o5, %a0;
\tbfe.u32 %o6, %a0, 8, 12;
\tand.b32 %r10, %a0, 1;
\tsetp.ne.u32 %p1, %r10, 0;
\tselp.b32 %o7, %a0, %a1, %p1;
"""
    return Program("int_bits", body, 2, 8, lambda rng, n: int_rows(2)(rng, n), ref, ["int"] * 8)


def bfe_u32(a, pos, length):
    """bfe.u32 of the ISA: pos and length are taken as 8 bits; a field beyond bit 31 reads zeros."""
    pos &= 0xff
    length &= 0xff
    if length == 0 or pos > 31:
        return 0
    return (a >> pos) & ((1 << min(length, 32 - pos)) - 1)


def int_div():
    def rows(rng, n):
        out = [r for r in int_rows(2)(rng, 6 * n) if r[1] != 0 and not (r[0] == 0x80000000 and r[1] == MASK32)]
        return out[:n]

    def ref(r):
        a, b = r
        sa, sb = s32(a), s32(b)
        q = abs(sa) // abs(sb) * (1 if (sa < 0) == (sb < 0) else -1)
        return [a // b, a % b, q & MASK32, (sa - q * sb) & MASK32]
    body = """\tdiv.u32 %o0, %a0, %a1;
\trem.u32 %o1, %a0, %a1;
\tdiv.s32 %o2, %a0, %a1;
\trem.s32 %o3, %a0, %a1;
"""
    return Program("int_div", body, 2, 4, rows, ref, ["int"] * 4)


def int_wide():
    def ref(r):
        a, b = r
        w = (a * b)
        sw = (s32(a) * s32(b)) & ((1 << 64) - 1)
        s = ((a << 32 | b) + (b << 32 | a)) & ((1 << 64) - 1)
        d = ((a << 32 | b) - (b << 32 | a)) & ((1 << 64) - 1)
        return [w & MASK32, w >> 32, sw & MASK32, sw >> 32, s & MASK32, s >> 32, d & MASK32, d >> 32]
    body = """\tmul.wide.u32 %rd8, %a0, %a1;
\tmov.b64 {%o0, %o1}, %rd8;
\tmul.wide.s32 %rd9, %a0, %a1;
\tmov.b64 {%o2, %o3}, %rd9;
\tmov.b64 %rd10, {%a1, %a0};
\tmov.b64 %rd11, {%a0, %a1};
\tadd.u64 %rd12, %rd10, %rd11;
\tmov.b64 {%o4, %o5}, %rd12;
\tsub.u64 %rd13, %rd10, %rd11;
\tmov.b64 {%o6, %o7}, %rd13;
"""
    return Program("int_wide", body, 2, 8, lambda rng, n: int_rows(2)(rng, n), ref, ["int"] * 8)


def int_select():
    def ref(r):
        a, b = r
        return [a if s32(a) < s32(b) else b, a if a < b else b, a if a == b else 0, a if a != b else 1,
                a if s32(a) >= s32(b) else b, 1 if (a & b) == 0 else 0, a if (a >> 31) else b, (a ^ b) if a > b else (a | b)]
    body = """\tsetp.lt.s32 %p1, %a0, %a1;
\tselp.b32 %o0, %a0, %a1, %p1;
\tsetp.lt.u32 %p1, %a0, %a1;
\tselp.b32 %o1, %a0, %a1, %p1;
\tsetp.eq.u32 %p1, %a0, %a1;
\tselp.b32 %o2, %a0, 0, %p1;
\tsetp.ne.u32 %p1, %a0, %a1;
\tselp.b32 %o3, %a0, 1, %p1;
\tsetp.ge.s32 %p1, %a0, %a1;
\tselp.b32 %o4, %a0, %a1, %p1;
\tand.b32 %r8, %a0, %a1;
\tsetp.eq.u32 %p1, %r8, 0;
\tselp.b32 %o5, 1, 0, %p1;
\tsetp.lt.s32 %p1, %a0, 0;
\tselp.b32 %o6, %a0, %a1, %p1;
\txor.b32 %r9, %a0, %a1;
\tor.b32 %r10, %a0, %a1;
\tsetp.gt.u32 %p1, %a0, %a1;
\tselp.b32 %o7, %r9, %r10, %p1;
"""
    return Program("int_select", body, 2, 8, lambda rng, n: int_rows(2)(rng, n), ref, ["int"] * 8)


def int_perm():
    def prmt(a, b, sel):
        src = [(a >> (8 * i)) & 0xff for i in range(4)] + [(b >> (8 * i)) & 0xff for i in range(4)]
        out = 0
        for i in range(4):
            nib = (sel >> (4 * i)) & 0xf
            v = src[nib & 7]
            if nib & 8:
                v = 0xff if v & 0x80 else 0
            out |= v << (8 * i)
        return out

    def ref(r):
        a, b = r
        return [prmt(a, b, 0x3210), prmt(a, b, 0x0123), prmt(a, b, 0x7531), prmt(a, b, b & 0xffff),
                int.from_bytes(a.to_bytes(4, "little")[::-1], "little"), (a & 0xffff) | (b << 16) & MASK32,
                a >> 16 | (b & 0xffff0000), (a & 0xff) * 0x01010101 & MASK32]
    body = """\tprmt.b32 %o0, %a0, %a1, 0x3210;
\tprmt.b32 %o1, %a0, %a1, 0x0123;
\tprmt.b32 %o2, %a0, %a1, 0x7531;
\tand.b32 %r8, %a1, 0xffff;
\tprmt.b32 %o3, %a0, %a1, %r8;
\tmov.b32 {%h1, %h2}, %a0;
\tmov.b32 {%hb1, %hb2, %hb3, %hb4}, %a0;
\tmov.b32 %o4, {%hb4, %hb3, %hb2, %hb1};
\tmov.b32 {%h3, %h4}, %a1;
\tmov.b32 %o5, {%h1, %h3};
\tmov.b32 %o6, {%h2, %h4};
\tand.b32 %r9, %a0, 255;
\tmul.lo.u32 %o7, %r9, 0x01010101;
"""
    return Program("int_perm", body, 2, 8, lambda rng, n: int_rows(2)(rng, n), ref, ["int"] * 8)


PROGRAMS = [int_arith, int_hilo, int_bits, int_div, int_wide, int_select, int_perm]
