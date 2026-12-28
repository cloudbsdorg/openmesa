# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""Floating point formats of the card programs: the bits of f16, bf16 and f32 and the rounding to them.

The references of the card programs are made here, on the host, from exact rational arithmetic: a value is
a Fraction (or one of the words "nan", "inf", "-inf"), and `encode` rounds it to nearest even in a format of
`ebits` exponent bits and `mbits` mantissa bits, denormals and overflow to infinity included.
"""
import struct
from fractions import Fraction

F32 = (8, 23)
F16 = (5, 10)
BF16 = (8, 7)
QNAN32 = 0x7fffffff


def decode(bits, fmt):
    """The value of a pattern: a Fraction, or "nan", "inf", "-inf"."""
    ebits, mbits = fmt
    width = 1 + ebits + mbits
    sign = -1 if bits >> (width - 1) & 1 else 1
    exp = bits >> mbits & ((1 << ebits) - 1)
    man = bits & ((1 << mbits) - 1)
    bias = (1 << (ebits - 1)) - 1
    if exp == (1 << ebits) - 1:
        return "nan" if man else ("inf" if sign > 0 else "-inf")
    if exp == 0:
        return sign * Fraction(man, 1 << mbits) * Fraction(2) ** (1 - bias)
    return sign * (1 + Fraction(man, 1 << mbits)) * Fraction(2) ** (exp - bias)


def is_nan(bits, fmt=F32):
    return decode(bits, fmt) == "nan"


def negative_zero(bits, fmt):
    return bits == 1 << (fmt[0] + fmt[1])


def encode(q, fmt, negzero=False):
    """The pattern of a value rounded to nearest even; negzero says that a zero result is -0."""
    ebits, mbits = fmt
    width = 1 + ebits + mbits
    sign_bit = 1 << (width - 1)
    inf = ((1 << ebits) - 1) << mbits
    if q == "nan":
        return inf | 1 << (mbits - 1)
    if q == "inf":
        return inf
    if q == "-inf":
        return inf | sign_bit
    sign = sign_bit if q < 0 or (q == 0 and negzero) else 0
    q = abs(Fraction(q))
    if q == 0:
        return sign
    bias = (1 << (ebits - 1)) - 1
    e = q.numerator.bit_length() - q.denominator.bit_length()
    if Fraction(2) ** e > q:
        e -= 1
    e = max(e, 1 - bias)  # below the normal range the grid is that of the smallest exponent
    step = Fraction(2) ** (e - mbits)
    n = q / step
    r = n.numerator // n.denominator
    rest = n - r
    if rest > Fraction(1, 2) or (rest == Fraction(1, 2) and r & 1):
        r += 1
    value = r * step
    if value == 0:
        return sign
    if value >= Fraction(2) ** (bias + 1):
        return sign | inf
    e2 = value.numerator.bit_length() - value.denominator.bit_length()
    if Fraction(2) ** e2 > value:
        e2 -= 1
    if e2 < 1 - bias:
        return sign | int(value / Fraction(2) ** (1 - bias - mbits))
    man = int((value / Fraction(2) ** e2 - 1) * (1 << mbits))
    return sign | (e2 + bias) << mbits | man


def reround(bits, src, dst):
    """A pattern of one format as the nearest pattern of another: the sign of a zero is kept, a NaN stays a NaN."""
    width = 1 + src[0] + src[1]
    return encode(decode(bits, src), dst, negzero=bits == 1 << (width - 1))


def f32_value(bits):
    return decode(bits, F32)


def to_f32(q, negzero=False):
    return encode(q, F32, negzero)


def host_float(bits):
    """The Python float of an f32 pattern (the double that holds it exactly)."""
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def flush(bits, fmt=F32):
    """The pattern with a denormal flushed to the zero of its sign (what .ftz does)."""
    ebits, mbits = fmt
    if bits >> mbits & ((1 << ebits) - 1) == 0:
        return bits & (1 << (ebits + mbits))
    return bits


def ulp_distance(a, b):
    """The distance of two f32 patterns in ulps, on the ordered line of the floats."""
    def line(x):
        return -(x & 0x7fffffff) if x >> 31 else x
    return abs(line(a) - line(b))
