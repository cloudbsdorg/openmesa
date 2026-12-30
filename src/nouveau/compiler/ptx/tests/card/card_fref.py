# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The f32 operations of the PTX ISA, made exactly on the host from rational numbers (card_fmt.py)."""
import math
from fractions import Fraction

from card_fmt import F32, F16, BF16, QNAN32, decode, encode, flush, reround, to_f32, host_float

SIGN = 0x80000000
NAN = QNAN32
INF = 0x7f800000


def val(bits):
    return decode(bits, F32)


def finite(v):
    return not isinstance(v, str)


def is_nan_bits(bits):
    return val(bits) == "nan"


def neg(bits):
    return bits ^ SIGN


def sign_of(bits):
    return bits >> 31


def zero_result(sign):
    return SIGN if sign else 0


def add(a, b):
    va, vb = val(a), val(b)
    if va == "nan" or vb == "nan":
        return NAN
    if not finite(va) or not finite(vb):
        if not finite(va) and not finite(vb) and va != vb:
            return NAN
        return a if not finite(va) else b
    if va == 0 and vb == 0:
        return zero_result(sign_of(a) and sign_of(b))
    return to_f32(va + vb)


def sub(a, b):
    return add(a, neg(b)) if b & 0x7fffffff <= INF else NAN


def mul(a, b):
    va, vb = val(a), val(b)
    s = sign_of(a) ^ sign_of(b)
    if va == "nan" or vb == "nan":
        return NAN
    if not finite(va) or not finite(vb):
        if va == 0 or vb == 0:
            return NAN
        return INF | s << 31
    if va == 0 or vb == 0:
        return zero_result(s)
    return to_f32(va * vb)


def fma(a, b, c):
    va, vb, vc = val(a), val(b), val(c)
    s = sign_of(a) ^ sign_of(b)
    if "nan" in (va, vb, vc):
        return NAN
    if not finite(va) or not finite(vb):
        if va == 0 or vb == 0:
            return NAN
        p = INF | s << 31
        return NAN if not finite(vc) and vc != val(p) else p
    if not finite(vc):
        return c
    exact = va * vb + vc
    if exact == 0:
        pz = va * vb == 0
        return zero_result(s and sign_of(c)) if pz and vc == 0 else 0
    return to_f32(exact)


def div(a, b):
    va, vb = val(a), val(b)
    s = sign_of(a) ^ sign_of(b)
    if va == "nan" or vb == "nan" or (va == 0 and vb == 0) or (not finite(va) and not finite(vb)):
        return NAN
    if not finite(va) or vb == 0:
        return INF | s << 31
    if not finite(vb) or va == 0:
        return zero_result(s)
    return to_f32(va / vb)


def isqrt_fraction(q, bits=300):
    n = q.numerator * 4 ** bits // q.denominator
    return Fraction(math.isqrt(n), 2 ** bits)


def sqrt(a):
    va = val(a)
    if va == "nan" or (a != SIGN and sign_of(a) and va != 0):
        return NAN
    if va == 0 or not finite(va):
        return a
    return to_f32(isqrt_fraction(va))


def rcp(a):
    return div(0x3f800000, a)


def _exponent_of(q):
    """e with 2**e <= q < 2**(e + 1), for a positive Fraction."""
    e = q.numerator.bit_length() - q.denominator.bit_length()
    if Fraction(2) ** e > q:
        e -= 1
    return e


def _directed(m, root, neg, mode):
    """The pattern (without the sign) of the positive value m (or its square root) rounded as the mode says for a result of that sign."""
    away = (mode == "rp" and not neg) or (mode == "rm" and neg)
    grid_e = max((_exponent_of(m) // 2 if root else _exponent_of(m)), -126)
    if grid_e >= 128:
        return INF if away else 0x7f7fffff
    step = Fraction(2) ** (grid_e - 23)
    n = m / step ** 2 if root else m / step
    r = math.isqrt(n.numerator // n.denominator) if root else n.numerator // n.denominator
    exact = (r * r == n) if root else (n == r)
    if not exact and away:
        r += 1
    bits = to_f32(r * step)
    return bits if bits < INF else (INF if away else 0x7f7fffff)


def div_dir(a, b, mode):
    """div.rz, .rm or .rp of two f32 patterns: the exact quotient rounded toward zero, down or up."""
    va, vb = val(a), val(b)
    if not (finite(va) and finite(vb)) or va == 0 or vb == 0:
        return div(a, b)
    s = sign_of(a) ^ sign_of(b)
    return s << 31 | _directed(abs(va / vb), False, bool(s), mode)


def rcp_dir(a, mode):
    return div_dir(0x3f800000, a, mode)


def sqrt_dir(a, mode):
    va = val(a)
    if va == "nan" or not finite(va) or va == 0 or sign_of(a):
        return sqrt(a)
    return _directed(Fraction(va), True, False, mode)


def num(v):
    """A value that Python can order: the infinities are floats."""
    return {"inf": math.inf, "-inf": -math.inf}.get(v, v)


def minmax(a, b, is_max):
    if val(a) == "nan":
        return b if val(b) != "nan" else NAN
    if val(b) == "nan":
        return a
    va, vb = num(val(a)), num(val(b))
    if va == 0 and vb == 0:
        both = sign_of(a) and sign_of(b) if is_max else sign_of(a) or sign_of(b)
        return zero_result(both)
    return a if ((va > vb) if is_max else (va < vb)) else b


def ftz(a):
    return flush(a)


def lt(a, b):
    va, vb = val(a), val(b)
    if va == "nan" or vb == "nan":
        return False
    return num(va) < num(vb)


def ex2_true(a):
    """2^x as a pattern rounded from a double: the bound of the ISA is on top of it."""
    v = val(a)
    if v == "nan":
        return NAN
    if v == "inf":
        return INF
    if v == "-inf":
        return 0
    x = float(v)
    return to_f32(Fraction(2.0 ** x)) if x < 128 else INF


def lg2_true(a):
    v = val(a)
    if v == "nan" or (finite(v) and v < 0) or v == "-inf":
        return NAN
    if v == "inf":
        return INF
    if v == 0:
        return neg(INF)
    return to_f32(Fraction(math.log2(float(v))))


def to_s32_sat(v, rounding):
    """cvt.<rounding>i.s32.f32: NaN is 0 and the result saturates."""
    if v == "nan":
        return 0
    if v in ("inf", "-inf"):
        return 0x7fffffff if v == "inf" else 0x80000000
    q = Fraction(v)
    r = round_int(q, rounding)
    return max(-(1 << 31), min((1 << 31) - 1, r)) & 0xffffffff


def round_int(q, rounding):
    fl = q.numerator // q.denominator
    rest = q - fl
    if rounding == "rzi":
        return fl + 1 if q < 0 and rest else fl
    if rounding == "rmi":
        return fl
    if rounding == "rpi":
        return fl + (1 if rest else 0)
    twice = rest * 2
    return fl + (1 if twice > 1 or (twice == 1 and fl & 1) else 0)  # rni: nearest even


def half_bits(a, fmt):
    v = val(a)
    return encode(v if finite(v) else v, fmt)


def host_value(bits):
    return host_float(bits)
