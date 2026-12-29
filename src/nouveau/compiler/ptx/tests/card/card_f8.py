# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The 8-bit and 4-bit float formats of cvt (PTX ISA 9.7.10.24): e4m3, e5m2 and e2m1.

The reference of cvt.rn.satfinite.<format>x2.f32 does not round by bit manipulation (the compiler does, in
middle/cvtf8.c): it decodes every code of the format from its definition (sign, exponent field, mantissa field, bias),
then takes the code whose value is nearest to the input in exact rational arithmetic, the even code when two are as
near.  A magnitude above MAX_NORM gives MAX_NORM with the sign of the input (satfinite).  A NaN gives a NaN of the
format for e4m3 and e5m2 and +MAX_NORM for e2m1 (the e2m1 has no NaN).
"""
from fractions import Fraction

import card_fmt as fmt

# name -> (ebits, mbits, the largest code without the sign, the bits of a lane in the packed result)
FORMATS = {"e4m3": (4, 3, 0x7e, 8), "e5m2": (5, 2, 0x7b, 8), "e2m1": (2, 1, 0x07, 4)}


def value(code, name):
    """The exact value of a code without its sign: subnormal below the first exponent, with the implicit one above."""
    ebits, mbits, _, _ = FORMATS[name]
    bias = (1 << (ebits - 1)) - 1
    exp, man = code >> mbits, code & ((1 << mbits) - 1)
    if exp == 0:
        return Fraction(man, 1 << mbits) * Fraction(2) ** (1 - bias)
    return (1 + Fraction(man, 1 << mbits)) * Fraction(2) ** (exp - bias)


def is_nan_code(code, name):
    """Is the lane a NaN of the format?  e4m3: S.1111.111; e5m2: exponent all ones with a mantissa; e2m1: none."""
    ebits, mbits, _, lane = FORMATS[name]
    mag = code & ((1 << (ebits + mbits)) - 1)
    if name == "e4m3":
        return mag == 0x7f
    if name == "e5m2":
        return mag >> 2 == 0x1f and mag & 3 != 0
    return False


def encode(bits, name):
    """The lane for one f32 pattern."""
    ebits, mbits, max_code, _ = FORMATS[name]
    sign_bit = 1 << (ebits + mbits)
    if fmt.is_nan(bits):
        return max_code if name == "e2m1" else 0x7f
    sign = sign_bit if bits >> 31 else 0
    x = fmt.decode(bits, fmt.F32)
    x = x if x in ("inf", "-inf") else abs(x)
    if x in ("inf", "-inf") or x > value(max_code, name):
        return max_code | sign
    best = min(range(max_code + 1), key=lambda c: (abs(value(c, name) - x), c & 1))
    return best | sign


def pack(a, b, name):
    lane = FORMATS[name][3]
    return encode(a, name) << lane | encode(b, name)
