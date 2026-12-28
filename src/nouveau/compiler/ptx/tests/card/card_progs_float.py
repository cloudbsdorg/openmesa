# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The card programs of the float instructions: arithmetic with and without .ftz, conversions, the packed forms, the
approximations (against the bound of the manual) and the roots and quotients (against the host, exactly)."""
import math
from fractions import Fraction

import card_fref as fr
from card_fmt import F16, BF16, F32, decode, encode, flush, to_f32
from card_prog import Program, float_rows, SPECIAL_F32


def op(ptx, ref, cmp="bits"):
    """One result of a float program: the PTX with {d} for its register, the reference and the comparison."""
    return ptx, ref, cmp


def fprog(name, in_words, ops, needs_sm=80, note=""):
    """A program of float operations over %f1.. (the inputs), one result word for each op."""
    body = "".join("\tmov.b32 %%f%d, %%a%d;\n" % (i + 1, i) for i in range(in_words))
    for k, (ptx, _, _) in enumerate(ops):
        body += "\t" + ptx.replace("{d}", "%%f%d" % (8 + k)) + "\n\tmov.b32 %%o%d, %%f%d;\n" % (k, 8 + k)

    def ref(r):
        return [fn(*r) for _, fn, _ in ops]
    return Program(name, body, in_words, len(ops), lambda rng, n: float_rows(in_words)(rng, n), ref,
                   [c for _, _, c in ops], needs_sm=needs_sm, note=note)


def f32_arith():
    return fprog("f32_arith", 2, [
        op("add.f32 {d}, %f1, %f2;", fr.add), op("sub.f32 {d}, %f1, %f2;", fr.sub),
        op("mul.f32 {d}, %f1, %f2;", fr.mul), op("fma.rn.f32 {d}, %f1, %f2, %f1;", lambda a, b: fr.fma(a, b, a)),
        op("min.f32 {d}, %f1, %f2;", lambda a, b: fr.minmax(a, b, False)),
        op("max.f32 {d}, %f1, %f2;", lambda a, b: fr.minmax(a, b, True)),
        op("neg.f32 {d}, %f1;", lambda a, b: fr.neg(a)), op("abs.f32 {d}, %f2;", lambda a, b: b & 0x7fffffff)])


def f32_ftz():
    z = fr.ftz
    return fprog("f32_ftz", 2, [
        op("fma.rn.ftz.f32 {d}, %f1, %f2, %f1;", lambda a, b: z(fr.fma(z(a), z(b), z(a)))),
        op("sqrt.rn.ftz.f32 {d}, %f1;", lambda a, b: z(fr.sqrt(z(a)))),
        op("div.rn.ftz.f32 {d}, %f1, %f2;", lambda a, b: z(fr.div(z(a), z(b)))),
        op("abs.ftz.f32 {d}, %f1;", lambda a, b: z(a & 0x7fffffff)),
        op("neg.ftz.f32 {d}, %f2;", lambda a, b: z(fr.neg(b)))])


def f32_roots():
    return fprog("f32_roots", 2, [
        op("sqrt.rn.f32 {d}, %f1;", lambda a, b: fr.sqrt(a)), op("rcp.rn.f32 {d}, %f1;", lambda a, b: fr.rcp(a)),
        op("div.rn.f32 {d}, %f1, %f2;", fr.div), op("div.rn.f32 {d}, %f2, %f1;", lambda a, b: fr.div(b, a)),
        op("sqrt.rn.f32 {d}, %f2;", lambda a, b: fr.sqrt(b)), op("rcp.rn.f32 {d}, %f2;", lambda a, b: fr.rcp(b))],
        note="the correctly rounded forms: equal to the bit, NaN against any NaN")


def f32_approx():
    def ex2_ftz(a, b):
        return fr.ex2_true(flush(a))

    def lg2_ftz(a, b):
        return fr.lg2_true(flush(a))
    return fprog("f32_approx", 2, [
        op("ex2.approx.f32 {d}, %f1;", lambda a, b: fr.ex2_true(a), "ulp:2"),
        op("ex2.approx.ftz.f32 {d}, %f1;", ex2_ftz, "ulpf:2"),
        op("lg2.approx.f32 {d}, %f1;", lambda a, b: fr.lg2_true(a), "lg2:0"),
        op("lg2.approx.ftz.f32 {d}, %f1;", lg2_ftz, "lg2f:0"),
        op("rcp.approx.ftz.f32 {d}, %f1;", lambda a, b: fr.rcp(flush(a)), "ulpf:1"),
        op("ex2.approx.f32 {d}, %f2;", lambda a, b: fr.ex2_true(b), "ulp:2")],
        note="the bounds of the ISA: ex2 2 ulp, lg2 2^-22 (absolute in (0.5, 2), else relative), rcp 1 ulp")


def f32_cvt():
    def s32_of(rounding):
        return lambda a, b: fr.to_s32_sat(fr.val(a), rounding)

    def via_half(fmt):
        return lambda a, b: fr.reround(fr.reround(a, F32, fmt), fmt, F32)
    return fprog("f32_cvt", 2, [
        op("cvt.rn.f16.f32 %h1, %f1;\n\tcvt.f32.f16 {d}, %h1;", via_half(F16)),
        op("cvt.rn.bf16.f32 %h2, %f1;\n\tmov.b16 %h3, 0;\n\tmov.b32 %r8, {%h3, %h2};\n\tmov.b32 {d}, %r8;", via_half(BF16)),
        op("cvt.rzi.s32.f32 %r9, %f1;\n\tmov.b32 {d}, %r9;", s32_of("rzi"), "int"),
        op("cvt.rni.s32.f32 %r10, %f1;\n\tmov.b32 {d}, %r10;", s32_of("rni"), "int"),
        op("cvt.rmi.s32.f32 %r11, %f1;\n\tmov.b32 {d}, %r11;", s32_of("rmi"), "int"),
        op("cvt.rpi.s32.f32 %r12, %f1;\n\tmov.b32 {d}, %r12;", s32_of("rpi"), "int"),
        op("cvt.f64.f32 %fd1, %f1;\n\tcvt.rn.f32.f64 {d}, %fd1;", lambda a, b: a),
        op("cvt.rn.f32.s32 {d}, %a0;", lambda a, b: to_f32(a - (1 << 32) if a >> 31 else a))])


def f32_packed():
    def pack(fmt):
        return lambda a, b: fr.reround(a, F32, fmt) << 16 | fr.reround(b, F32, fmt)
    return fprog("f32_packed", 2, [
        op("cvt.rn.f16x2.f32 %r8, %f1, %f2;\n\tmov.b32 {d}, %r8;", pack(F16), "half2"),
        op("cvt.rn.bf16x2.f32 %r9, %f1, %f2;\n\tmov.b32 {d}, %r9;", pack(BF16), "half2:bf16")])


def f32x2():
    body = """\tmov.b64 %rd8, {%a0, %a1};
\tmov.b64 %rd9, {%a1, %a0};
\tadd.rn.f32x2 %rd10, %rd8, %rd9;
\tmov.b64 {%o0, %o1}, %rd10;
\tmul.rn.f32x2 %rd11, %rd8, %rd9;
\tmov.b64 {%o2, %o3}, %rd11;
\tfma.rn.f32x2 %rd12, %rd8, %rd9, %rd8;
\tmov.b64 {%o4, %o5}, %rd12;
\tsub.rn.f32x2 %rd13, %rd8, %rd9;
\tmov.b64 {%o6, %o7}, %rd13;
"""

    def ref(r):
        a, b = r
        return [fr.add(a, b), fr.add(b, a), fr.mul(a, b), fr.mul(b, a), fr.fma(a, b, a), fr.fma(b, a, b),
                fr.sub(a, b), fr.sub(b, a)]
    return Program("f32x2", body, 2, 8, lambda rng, n: float_rows(2)(rng, n), ref, ["bits"] * 8, needs_sm=100)


def minmax3():
    def mm3(is_max, nan):
        def ref(a, b, c):
            if nan and (fr.is_nan_bits(a) or fr.is_nan_bits(b) or fr.is_nan_bits(c)):
                return fr.NAN
            return fr.minmax(fr.minmax(a, b, is_max), c, is_max)
        return ref
    return fprog("minmax3", 3, [
        op("max.f32 {d}, %f1, %f2, %f3;", mm3(True, False)), op("min.f32 {d}, %f1, %f2, %f3;", mm3(False, False)),
        op("max.NaN.f32 {d}, %f1, %f2, %f3;", mm3(True, True)), op("min.NaN.f32 {d}, %f1, %f2, %f3;", mm3(False, True))],
        needs_sm=100)


def f32_setp():
    def ref(r):
        a, b = r
        out = [0x3f800000 if fr.lt(a, b) else 0]
        ordered = not (fr.is_nan_bits(a) or fr.is_nan_bits(b))
        out.append(0x3f800000 if (ordered and fr.val(a) == fr.val(b)) else 0)
        out.append(0x3f800000 if not ordered else 0)
        out.append(0x3f800000 if (not ordered or fr.lt(a, b)) else 0)
        out.append(0x3f800000 if (ordered and not fr.lt(a, b)) else 0)
        out.append(0x3f800000 if fr.lt(fr.ftz(a), fr.ftz(b)) else 0)
        return out
    body = """\tmov.b32 %f1, %a0;
\tmov.b32 %f2, %a1;
\tsetp.lt.f32 %p1, %f1, %f2;
\tselp.f32 %f8, 0f3f800000, 0f00000000, %p1;
\tsetp.eq.f32 %p1, %f1, %f2;
\tselp.f32 %f9, 0f3f800000, 0f00000000, %p1;
\tsetp.nan.f32 %p1, %f1, %f2;
\tselp.f32 %f10, 0f3f800000, 0f00000000, %p1;
\tsetp.ltu.f32 %p1, %f1, %f2;
\tselp.f32 %f11, 0f3f800000, 0f00000000, %p1;
\tsetp.ge.f32 %p1, %f1, %f2;
\tselp.f32 %f12, 0f3f800000, 0f00000000, %p1;
\tsetp.lt.ftz.f32 %p1, %f1, %f2;
\tselp.f32 %f13, 0f3f800000, 0f00000000, %p1;
\tmov.b32 %o0, %f8;
\tmov.b32 %o1, %f9;
\tmov.b32 %o2, %f10;
\tmov.b32 %o3, %f11;
\tmov.b32 %o4, %f12;
\tmov.b32 %o5, %f13;
"""
    return Program("f32_setp", body, 2, 6, lambda rng, n: float_rows(2)(rng, n), ref, ["bits"] * 6)


def unit_error():
    """The error of the unit: rsqrt.approx, rcp.approx, ex2 and lg2 over a dense sweep (card_compare.py prints the largest)."""
    n = 64 * 1024

    def rows(rng, count):
        out = []
        for k in range(count):
            exp = 127 - 100 + k % 201
            man = (k * 129 + rng.getrandbits(7)) & 0x7fffff
            y = -125.0 + 250.0 * ((k * 40503) % count) / count
            out.append([exp << 23 | man, to_f32_float(y)])
        return out
    body = """\tmov.b32 %f1, %a0;
\tmov.b32 %f2, %a1;
\trsqrt.approx.f32 %f8, %f1;
\trcp.approx.f32 %f9, %f1;
\tex2.approx.f32 %f10, %f2;
\tlg2.approx.f32 %f11, %f1;
\tmov.b32 %o0, %f8;
\tmov.b32 %o1, %f9;
\tmov.b32 %o2, %f10;
\tmov.b32 %o3, %f11;
"""
    return Program("unit_error", body, 2, 4, rows, lambda r: [to_f32_float(1.0 / math.sqrt(host_f(r[0]))), to_f32_float(1.0 / host_f(r[0])),
                   to_f32_float(2.0 ** host_f(r[1])), to_f32_float(math.log2(host_f(r[0])))],
                   ["meas:rsqrt:0", "meas:rcp:0", "meas:ex2:1", "meas:lg2:0"], n=n,
                   note="measures the unit: no word of it fails; the largest error in each direction is printed")


def host_f(bits):
    return fr.host_value(bits)


def to_f32_float(x):
    return to_f32(Fraction(x))


PROGRAMS = [unit_error, f32_arith, f32_ftz, f32_roots, f32_approx, f32_cvt, f32_packed, f32x2, minmax3, f32_setp]
