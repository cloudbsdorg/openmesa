# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The card programs of the float instructions: arithmetic with and without .ftz, conversions, the packed forms, the
approximations (against the bound of the manual) and the roots and quotients (against the host, exactly)."""
import math
from fractions import Fraction

import card_f8 as f8
import card_fref as fr
from card_fmt import F16, BF16, F32, decode, encode, flush, to_f32
from card_prog import BLOCK, Program, float_rows, SPECIAL_F32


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


NAN_BITS = 0x7fffffff


def unit_ref(fn, bits, inverse=False):
    """The value of the function of an f32 (bits), as the f32 it rounds to, NaN where the function has none: the bound is relative to it."""
    x = fr.host_value(bits)
    if isinstance(x, float) and math.isnan(x):
        return NAN_BITS
    try:
        y = fn(x)
        y = 1.0 / y if inverse else y
    except (ValueError, ZeroDivisionError, OverflowError):
        return NAN_BITS if x < 0 or x != x else (0x7f800000 if x == 0 else NAN_BITS)
    if math.isinf(y):
        return 0x7f800000 if y > 0 else 0xff800000
    return to_f32_float(y)


def f32_unit():
    """Track #3063: rsqrt .approx against the bound quoted from the ISA (exp_log.c), and sqrt, sin and cos .approx measured.  The tree keeps no
    text of the ISA, so the bounds of those three are not asserted: the largest error is printed in unit_error.txt for someone to read
    against the manual."""
    return fprog("f32_unit", 2, [
        op("rsqrt.approx.f32 {d}, %f1;", lambda a, b: unit_ref(math.sqrt, a, inverse=True), "rsqa:0"),
        op("sqrt.approx.f32 {d}, %f1;", lambda a, b: unit_ref(math.sqrt, a), "meas:sqrt:0"),
        op("sin.approx.f32 {d}, %f1;", lambda a, b: unit_ref(math.sin, a), "meas:sin:0"),
        op("cos.approx.f32 {d}, %f1;", lambda a, b: unit_ref(math.cos, a), "meas:cos:0")],
        note="rsqrt against 2^-22.9 (as quoted in exp_log.c); sqrt, sin and cos measured only (their bounds are unverified); "
             "tanh.approx is refused by the compiler (see #3068)",
        needs_sm=80)


def f32_directed():
    """Track #3063: div and rcp of f32 rounded toward zero, down and up (exact: equal to the bit)."""
    return fprog("f32_directed", 2, [
        op("div.rz.f32 {d}, %f1, %f2;", lambda a, b: fr.div_dir(a, b, "rz")), op("div.rm.f32 {d}, %f1, %f2;", lambda a, b: fr.div_dir(a, b, "rm")),
        op("div.rp.f32 {d}, %f1, %f2;", lambda a, b: fr.div_dir(a, b, "rp")), op("rcp.rz.f32 {d}, %f1;", lambda a, b: fr.rcp_dir(a, "rz")),
        op("rcp.rm.f32 {d}, %f2;", lambda a, b: fr.rcp_dir(b, "rm")), op("rcp.rp.f32 {d}, %f1;", lambda a, b: fr.rcp_dir(a, "rp"))],
        note="the directed roundings: equal to the bit, NaN against any NaN")


def f32_directed_roots():
    """Track #3063: sqrt of f32 rounded toward zero, down and up, and the quotient, reciprocal and root with .ftz."""
    z = fr.ftz
    return fprog("f32_directed_roots", 2, [
        op("sqrt.rz.f32 {d}, %f1;", lambda a, b: fr.sqrt_dir(a, "rz")), op("sqrt.rm.f32 {d}, %f2;", lambda a, b: fr.sqrt_dir(b, "rm")),
        op("sqrt.rp.f32 {d}, %f1;", lambda a, b: fr.sqrt_dir(a, "rp")),
        op("div.rz.ftz.f32 {d}, %f1, %f2;", lambda a, b: z(fr.div_dir(z(a), z(b), "rz"))),
        op("rcp.rp.ftz.f32 {d}, %f1;", lambda a, b: z(fr.rcp_dir(z(a), "rp"))),
        op("sqrt.rm.ftz.f32 {d}, %f1;", lambda a, b: z(fr.sqrt_dir(z(a), "rm")))],
        note="the directed roundings with and without .ftz: equal to the bit, NaN against any NaN")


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


def fr_bits(q):
    """The f32 pattern of an exact value of the formats (they are all exact in f32)."""
    return to_f32(Fraction(q), negzero=False)


def f8_programs(name, formats, needs_sm, suffix, note):
    """cvt.rn.satfinite of two f32 to the bytes (e4m3x2, e5m2x2) or the nibbles (e2m1x2) of a register."""
    body = "\tmov.b32 %f1, %a0;\n\tmov.b32 %f2, %a1;\n"
    for k, fm in enumerate(formats):
        body += ("\tcvt.rn.satfinite.%sx2.f32 %%h%d, %%f1, %%f2;\n\tcvt.u32.u16 %%o%d, %%h%d;\n" % (fm, k + 1, k, k + 1))
    def rows(rng, n):
        """the specials against the specials, then the codes of the formats with their midpoints, then values of the range"""
        out = float_rows(2)(rng, 1600)
        grid = [fr_bits(f8.value(c, fm) * s) for fm in formats for c in range(f8.FORMATS[fm][2] + 2)
                for s in (1, -1)] + [fr_bits((f8.value(c, fm) + f8.value(c + 1, fm)) / 2 * s) for fm in formats
                                     for c in range(f8.FORMATS[fm][2]) for s in (1, -1)]
        grid += [x + d for x in list(grid) for d in (1, -1) if x + d >= 0]
        out += [[grid[rng.randrange(len(grid))], grid[rng.randrange(len(grid))]] for _ in range(1000)]
        while len(out) < n:
            out.append([rng.getrandbits(1) << 31 | rng.randrange(105, 146) << 23 | rng.getrandbits(23) for _ in range(2)])
        return out[:n]
    return Program(name, body, 2, len(formats), rows,
                   lambda r: [f8.pack(r[0], r[1], fm) for fm in formats], ["f8x2:" + fm for fm in formats],
                   n=4 * BLOCK * 8, needs_sm=needs_sm, target_suffix=suffix, note=note)


def f8_pack():
    return f8_programs("f8_pack", ["e4m3", "e5m2"], 89, "",
                       "the first source goes to the upper byte; satfinite: MAX_NORM above the range, a NaN stays a NaN")


def f4_pack():
    return f8_programs("f4_pack", ["e2m1"], 100, "a",
                       "the first source goes to the upper nibble; a NaN and an overflow give MAX_NORM (6.0)")


def f8_unpack_programs(name, formats, needs_sm, suffix, src_bits, note):
    """cvt.rn.f16x2 from the two bytes (e4m3x2, e5m2x2) or nibbles (e2m1x2) of a register: every code in both lanes."""
    body = "\tmov.b32 %r8, %a0;\n\tcvt.u16.u32 %h1, %r8;\n\tcvt.u8.u32 %hb1, %r8;\n"
    for k, fm in enumerate(formats):
        body += "\tcvt.rn.f16x2.%sx2 %%o%d, %s;\n" % (fm, k, "%hb1" if src_bits == 8 else "%h1")

    def lanes(code, fm):
        ebits, mbits, _, lane = f8.FORMATS[fm]
        return [fr_half(code >> lane & (1 << lane) - 1, fm), fr_half(code & (1 << lane) - 1, fm)]

    def ref(r):
        return [lanes(r[0] & (1 << src_bits) - 1, fm)[0] << 16 | lanes(r[0] & (1 << src_bits) - 1, fm)[1] for fm in formats]
    return Program(name, body, 1, len(formats), lambda rng, n: [[v & ((1 << src_bits) - 1) | rng.getrandbits(32 - src_bits) << src_bits]
                                                                  for v in range(n)],
                   ref, ["half2"] * len(formats), n=1 << src_bits if src_bits == 16 else 2 * BLOCK, needs_sm=needs_sm,
                   target_suffix=suffix, note=note)


def fr_half(lane, fm):
    """The f16 pattern of a lane of a format: the value is exact in f16, and the NaN of e4m3 and e5m2 stays a NaN."""
    ebits, mbits, _, _ = f8.FORMATS[fm]
    sign = lane >> (ebits + mbits) & 1
    code = lane & ((1 << (ebits + mbits)) - 1)
    if f8.is_nan_code(code, fm):
        return 0x7fff
    return encode(f8.value(code, fm) * (-1 if sign else 1), F16, negzero=bool(sign))


def f8_unpack():
    return f8_unpack_programs("f8_unpack", ["e4m3", "e5m2"], 89, "", 16, "every 16-bit pattern: both bytes, upper byte to the upper half")


def f4_unpack():
    return f8_unpack_programs("f4_unpack", ["e2m1"], 100, "a", 8, "every byte: both nibbles, upper nibble to the upper half")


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


PROGRAMS = [unit_error, f32_arith, f32_ftz, f32_roots, f32_approx, f32_unit, f32_directed, f32_directed_roots, f32_cvt, f32_packed, f8_pack, f4_pack, f8_unpack, f4_unpack, f32x2, minmax3, f32_setp]
