#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""
form_reference.py - the exact reference for the instruction forms that promise a rounding (CloudBSD fork, Track #3063).

Every result is made with Python fractions (integers of any length): add, sub, mul, fma and mad of f16, f32 and f64 with each rounding,
.ftz and .sat, and cvt between every float and integer type with each rounding, .ftz and .sat.  The cases are written for
ptx_features_test (tests/features/formcheck.c): "F" lines name a form, "C" lines are its cases.  A form the compiler refuses is
counted as refused by the test, not as wrong; a form it accepts must give the exact bits.

usage: form_reference.py --cases N [--seed S] [--out FILE]
"""
import argparse
import random
import sys
from fractions import Fraction

FLOATS = {"f16": (5, 10), "f32": (8, 23), "f64": (11, 52)}
INTS = {"s8": (8, True), "u8": (8, False), "s16": (16, True), "u16": (16, False), "s32": (32, True), "u32": (32, False),
        "s64": (64, True), "u64": (64, False)}
MODES = ("rn", "rz", "rm", "rp")


class Fmt:
    def __init__(self, name):
        self.name = name
        self.ebits, self.mant = FLOATS[name]
        self.p = self.mant + 1
        self.bias = (1 << (self.ebits - 1)) - 1
        self.emax = self.bias
        self.emin = 1 - self.bias
        self.bits = 1 + self.ebits + self.mant
        self.expall = (1 << self.ebits) - 1


F = {n: Fmt(n) for n in FLOATS}


def decode(fm, b):
    """(class, sign, value): class is nan, inf, zero or fin; the value is a Fraction (the magnitude)."""
    sign = b >> (fm.bits - 1)
    field = (b >> fm.mant) & fm.expall
    frac = b & ((1 << fm.mant) - 1)
    if field == fm.expall:
        return ("inf" if frac == 0 else "nan"), sign, Fraction(0)
    if field == 0:
        return ("zero", sign, Fraction(0)) if frac == 0 else ("fin", sign, Fraction(frac) * Fraction(2) ** (fm.emin - fm.mant))
    return "fin", sign, Fraction((1 << fm.mant) | frac) * Fraction(2) ** (field - fm.bias - fm.mant)


def directions(mode, neg):
    up = (mode == "rp" and not neg) or (mode == "rm" and neg)
    down = mode == "rz" or (mode == "rp" and neg) or (mode == "rm" and not neg)
    return up, down


def round_fin(fm, sign, x, mode):
    """The bits of the magnitude x > 0 rounded to the format by the mode, for a result of the given sign."""
    up, down = directions(mode, bool(sign))
    e = x.numerator.bit_length() - x.denominator.bit_length()
    if x < Fraction(2) ** e:
        e -= 1
    q = max(e - (fm.p - 1), fm.emin - (fm.p - 1))
    scaled = x / Fraction(2) ** q
    m = scaled.numerator // scaled.denominator
    rem = scaled - m
    if rem:
        if up:
            m += 1
        elif not down:
            if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and (m & 1)):
                m += 1
    if m == 1 << fm.p:
        m >>= 1
        q += 1
    signbit = sign << (fm.bits - 1)
    if m == 0:
        return signbit
    if m < 1 << (fm.p - 1):
        return signbit | m
    field = q + fm.mant + fm.bias
    if field >= fm.expall:
        return signbit | ((fm.expall << fm.mant) if not down else (((fm.expall - 1) << fm.mant) | ((1 << fm.mant) - 1)))
    return signbit | (field << fm.mant) | (m - (1 << (fm.p - 1)))


def inf_bits(fm, sign):
    return (sign << (fm.bits - 1)) | (fm.expall << fm.mant)


def zero_bits(fm, sign):
    return sign << (fm.bits - 1)


def flush_in(fm, b):
    cls, sign, v = decode(fm, b)
    if cls == "fin" and v < Fraction(2) ** fm.emin:
        return zero_bits(fm, sign)
    return b


def flush_out(fm, b):
    field = (b >> fm.mant) & fm.expall
    if field == 0 and (b & ((1 << fm.mant) - 1)):
        return zero_bits(fm, b >> (fm.bits - 1))
    return b


def add_decoded(fm, x, y, mode):
    """x + y of two decoded operands (class, sign, signed exact value); the bits or "nan"."""
    (cx, sx, vx), (cy, sy, vy) = x, y
    if cx == "nan" or cy == "nan":
        return "nan"
    if cx == "inf" or cy == "inf":
        if cx == "inf" and cy == "inf" and sx != sy:
            return "nan"
        return inf_bits(fm, sx if cx == "inf" else sy)
    sx_val = -vx if sx else vx
    sy_val = -vy if sy else vy
    if cx == "zero" and cy == "zero":
        return zero_bits(fm, sx if sx == sy else (1 if mode == "rm" else 0))
    total = sx_val + sy_val
    if total == 0:
        return zero_bits(fm, 1 if mode == "rm" else 0)
    sign = 1 if total < 0 else 0
    return round_fin(fm, sign, abs(total), mode)


def mul_decoded(x, y):
    (cx, sx, vx), (cy, sy, vy) = x, y
    if cx == "nan" or cy == "nan" or (cx == "inf" and cy == "zero") or (cx == "zero" and cy == "inf"):
        return ("nan", 0, Fraction(0))
    sign = sx ^ sy
    if cx == "inf" or cy == "inf":
        return ("inf", sign, Fraction(0))
    if cx == "zero" or cy == "zero":
        return ("zero", sign, Fraction(0))
    return ("fin", sign, vx * vy)


def saturate(fm, b):
    """.sat: clamp to [0, 1], a NaN is +0; "zero" when either zero is right (the sign of a clamped zero)."""
    cls, sign, v = decode(fm, b)
    if cls == "nan":
        return zero_bits(fm, 0)
    if cls == "zero" or (sign and cls != "nan"):
        return "zero"
    if cls == "inf" or v > 1:
        return round_fin(fm, 0, Fraction(1), "rn")
    return b


def arith(op, fm, a, b, c, mode, ftz, sat):
    if ftz:
        a, b, c = flush_in(fm, a), flush_in(fm, b), flush_in(fm, c)
    da, db, dc = decode(fm, a), decode(fm, b), decode(fm, c)
    if op == "sub":
        db = (db[0], db[1] ^ 1, db[2])
    if op in ("add", "sub"):
        r = add_decoded(fm, da, db, mode)
    elif op == "mul":
        p = mul_decoded(da, db)
        r = "nan" if p[0] == "nan" else (inf_bits(fm, p[1]) if p[0] == "inf" else (zero_bits(fm, p[1]) if p[0] == "zero"
                                                                                    else round_fin(fm, p[1], p[2], mode)))
    else:  # fma, mad
        r = add_decoded(fm, mul_decoded(da, db), dc, mode)
    if r == "nan":
        return "nan" if not sat else zero_bits(fm, 0)
    if ftz:
        r = flush_out(fm, r)
    if sat:
        r = saturate(fm, r)
    return r


# ---- cvt --------------------------------------------------------------------------------------------------------------------


def int_decode(name, b):
    bits, signed = INTS[name]
    b &= (1 << bits) - 1
    return b - (1 << bits) if signed and b >> (bits - 1) else b


def int_register(name, v):
    """The register a cvt writes: a signed type is sign extended to the register, an unsigned one zero extended."""
    bits, signed = INTS[name]
    reg = 64 if bits == 64 else 32
    return v & ((1 << reg) - 1) if signed else v & ((1 << bits) - 1)


def clamp_int(name, v):
    bits, signed = INTS[name]
    lo, hi = (-(1 << (bits - 1)), (1 << (bits - 1)) - 1) if signed else (0, (1 << bits) - 1)
    return max(lo, min(hi, v))


def round_to_int(x, irnd):
    """x (a Fraction) rounded to an integer: rni nearest even, rzi toward zero, rmi down, rpi up."""
    fl = x.numerator // x.denominator
    rem = x - fl
    if rem == 0:
        return fl
    if irnd == "rzi":
        return fl if x > 0 else fl + 1
    if irnd == "rmi":
        return fl
    if irnd == "rpi":
        return fl + 1
    if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and fl & 1):
        return fl + 1
    return fl


IROUNDS = ("rni", "rzi", "rmi", "rpi")


def _cvt_source(src, b, ftz):
    """(class, sign, signed exact value) of the source operand of a cvt."""
    if src in F:
        fs = F[src]
        if ftz:
            b = flush_in(fs, b)
        cls, sign, v = decode(fs, b)
        return cls, sign, (-v if sign else v)
    n = int_decode(src, b)
    return ("zero" if n == 0 else "fin"), (1 if n < 0 else 0), Fraction(n)


def _cvt_to_float(dst, cls, sign, sval, rnd, ftz, sat):
    fd = F[dst]
    if cls == "nan":
        return "nan"
    if cls == "inf":
        r = inf_bits(fd, sign)
    elif cls == "zero":
        r = zero_bits(fd, sign)
    elif rnd in IROUNDS:  # same type: the value rounded to an integer, kept a float
        n = round_to_int(sval, rnd)
        r = zero_bits(fd, sign) if n == 0 else round_fin(fd, 1 if n < 0 else 0, Fraction(abs(n)), "rn")
    else:
        r = round_fin(fd, sign, abs(sval), rnd if rnd in MODES else "rn")
    if ftz:
        r = flush_out(fd, r)
    return saturate(fd, r) if sat else r


def _cvt_to_int(dst, src, cls, sign, sval, rnd, sat):
    if src in INTS:  # the low bits of the value, or the clamp of .sat
        n = int(sval)
        bits, signed = INTS[dst]
        if sat:
            return int_register(dst, clamp_int(dst, n))
        n &= (1 << bits) - 1
        return int_register(dst, n - (1 << bits) if signed and n >> (bits - 1) else n)
    if cls == "nan":
        n = 0
    elif cls == "inf":
        n = clamp_int(dst, (1 << 80) * (-1 if sign else 1))
    else:
        n = clamp_int(dst, round_to_int(sval, rnd if rnd in IROUNDS else "rni"))
    return int_register(dst, n)


def cvt(dst, src, b, rnd, ftz, sat):
    """The value register of cvt.<rnd>.<dst>.<src> of the bits b, as bits, or "nan"."""
    cls, sign, sval = _cvt_source(src, b, ftz)
    if dst in F:
        return _cvt_to_float(dst, cls, sign, sval, rnd, ftz, sat)
    return _cvt_to_int(dst, src, cls, sign, sval, rnd, sat)


# ---- operands ---------------------------------------------------------------------------------------------------------------


def float_specials(fm):
    one = round_fin(fm, 0, Fraction(1), "rn")
    mx = ((fm.expall - 1) << fm.mant) | ((1 << fm.mant) - 1)
    sp = [0, 1, (1 << fm.mant) - 1, 1 << fm.mant, one, one + 1, one - 1, round_fin(fm, 0, Fraction(2), "rn"),
          round_fin(fm, 0, Fraction(3), "rn"), round_fin(fm, 0, Fraction(1, 2), "rn"), mx, mx - 1, fm.expall << fm.mant,
          (fm.expall << fm.mant) | 1, (fm.expall << fm.mant) | (1 << (fm.mant - 1)), ((fm.expall << fm.mant) | (1 << (fm.mant - 1))) | 1]
    return sp + [x | (1 << (fm.bits - 1)) for x in sp]


def float_random(fm, rng):
    k = rng.random()
    if k < 0.2:
        return rng.getrandbits(fm.bits)
    if k < 0.3:
        return rng.getrandbits(fm.mant) | (rng.getrandbits(1) << (fm.bits - 1))  # subnormal or zero
    span = min(fm.bias - 1, 12 if k < 0.6 else fm.bias - 1)
    e = fm.bias + rng.randint(-span, span)
    return (rng.getrandbits(1) << (fm.bits - 1)) | (e << fm.mant) | rng.getrandbits(fm.mant)


def near_boundary_float(fm, rng):
    """A float whose value is near a half integer or a power of two: where conversions round."""
    k = rng.randint(0, 70)
    base = Fraction(k) + Fraction(rng.choice((0, 1, 1, 1)), 2)
    if rng.random() < 0.3:
        base = Fraction(2) ** rng.randint(0, 70)
        if rng.random() < 0.5:
            base = base - Fraction(1, 2)
    b = round_fin(fm, rng.getrandbits(1), base, "rn") if base else 0
    return b + rng.choice((-2, -1, 0, 0, 1, 2)) if (b & ((1 << fm.mant) - 1)) not in (0, (1 << fm.mant) - 1) or rng.random() < 0.5 \
        else b


def int_operand(name, rng):
    bits, signed = INTS[name]
    k = rng.random()
    if k < 0.25:
        v = rng.choice((0, 1, -1, 2, 127, 128, 255, 256, 32767, 32768, 65535, (1 << 24) + 1, (1 << 31) - 1, 1 << 31, (1 << 32) - 1,
                        (1 << 53) + 1, (1 << 63) - 1, 1 << 63, (1 << 64) - 1, -(1 << 63), -(1 << 31), -128, -129))
    else:
        v = rng.getrandbits(rng.randint(1, 64))
        if rng.random() < 0.4:
            v = -v
    return v & ((1 << 64) - 1) if bits == 64 else v & ((1 << 32) - 1)


def float_operand(name, rng):
    fm = F[name]
    k = rng.random()
    if k < 0.15:
        return rng.choice(float_specials(fm))
    if k < 0.45:
        return near_boundary_float(fm, rng) & ((1 << fm.bits) - 1)
    return float_random(fm, rng)


# ---- the forms --------------------------------------------------------------------------------------------------------------


def hexs(v):
    return "%x" % v


def reg_of(t):
    if t in F:
        return t
    return "u64" if INTS[t][0] == 64 else "u32"


def fmt_want(w):
    return w if isinstance(w, str) else "%x" % w


def _arith_variants():
    """(op, type, rounding, ftz, sat) of every form named: the two- and three-operand operations on every float type."""
    return [(op, t, rm, ft, sat)
            for op in ("add", "sub", "mul", "fma", "mad") for t in FLOATS for rm in ("", ".rn", ".rz", ".rm", ".rp")
            for ft in ("", ".ftz") for sat in ("", ".sat")]


def _near_cancellation(op, fm, a, b, c, rng):
    """b (or c) chosen so that the sum cancels, to within a few units of the last place: the hard cases of an addition."""
    da, db = decode(fm, a), decode(fm, b)
    if da[0] != "fin" or db[0] != "fin":
        return b, c
    mask = (1 << fm.bits) - 1
    if op in ("add", "sub"):
        return ((a ^ (1 << (fm.bits - 1)) if op == "add" else a) + rng.choice((-2, -1, 0, 1, 2))) & mask, c
    p = mul_decoded(da, db)
    if p[0] == "fin":
        c = (round_fin(fm, 1 - p[1], p[2], "rn") + rng.choice((-2, -1, 0, 1, 2))) & mask
    return b, c


def _arith_case(op, t, rm, ft, sat, rng):
    fm = F[t]
    ops3 = op in ("fma", "mad")
    a, b, c = (float_operand(t, rng) for _ in range(3))
    if rng.random() < 0.25 and op != "mul":
        b, c = _near_cancellation(op, fm, a, b, c, rng)
    w = arith(op, fm, a, b, c if ops3 else 0, rm[1:] if rm else "rn", bool(ft), bool(sat))
    return a, b, c if ops3 else 0, w


def arith_forms(rng, n):
    lines = []
    for op, t, rm, ft, sat in _arith_variants():
        ops3 = op in ("fma", "mad")
        ident = "%s%s%s%s.%s" % (op, rm, ft, sat, t)
        insn = "%s %%d,%%a,%%b%s;" % (ident, ",%c" if ops3 else "")
        lines.append("F\t%s\t%s\t%s\t%s\t%s\t%s" % (ident, insn, t, t, t, t if ops3 else "-"))
        count = n if (rm in ("", ".rn") and (not ft or t == "f32")) else max(8, n // 50)
        for _ in range(count):
            a, b, c, w = _arith_case(op, t, rm, ft, sat, rng)
            lines.append("C\t%s\t%x\t%x\t%x\t%s" % (ident, a, b, c, fmt_want(w)))
    return lines


def cvt_forms(rng, n):
    lines = []
    allt = list(FLOATS) + list(INTS)
    for dst in allt:
        for src in allt:
            variants = []
            if dst in F and src in F:
                if dst == src:
                    variants += [("rni",), ("rzi",), ("rmi",), ("rpi",)]
                else:
                    variants += [("",), ("rn",), ("rz",), ("rm",), ("rp",)]
                    if src == "f32":
                        variants += [("rn", "ftz"), ("", "ftz")]
                    variants += [("rn", "sat"), ("sat",)]
            elif dst in F:
                variants += [("rn",), ("",), ("rz",), ("rm",), ("rp",)]
            elif src in F:
                variants += [("rni",), ("rzi",), ("rmi",), ("rpi",), ("rni", "sat")]
                if src == "f32":
                    variants += [("rni", "ftz"), ("rzi", "ftz")]
            else:
                variants += [("",), ("sat",)]
            for v in variants:
                mods = "".join("." + m for m in v if m)
                ident = "cvt%s.%s.%s" % (mods, dst, src)
                rnd = next((m for m in v if m in MODES or m.endswith("i")), "")
                ftz = "ftz" in v
                sat = "sat" in v
                insn = "%s %%d,%%a;" % ident
                lines.append("F\t%s\t%s\t%s\t%s\t-\t-" % (ident, insn, reg_of(dst), reg_of(src)))
                directed = rnd in ("rz", "rm", "rp") or sat
                for _ in range(max(8, n // 50) if directed else n):
                    b = float_operand(src, rng) if src in F else int_operand(src, rng)
                    w = cvt(dst, src, b, rnd, ftz, sat)
                    lines.append("C\t%s\t%x\t0\t0\t%s" % (ident, b, fmt_want(w)))
    return lines


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", type=int, default=1000)
    ap.add_argument("--seed", type=int, default=3063)
    ap.add_argument("--out", default="-")
    args = ap.parse_args()
    rng = random.Random(args.seed)
    lines = arith_forms(rng, args.cases) + cvt_forms(rng, args.cases)
    out = sys.stdout if args.out == "-" else open(args.out, "w")
    out.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
