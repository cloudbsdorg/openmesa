#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""
fdiv64_reference.py - the exact reference for div, rcp and sqrt of f64 in the four roundings (CloudBSD fork, Track #3063).

The value of every case is made with Python integers of any length: no float of the host is used to decide a rounding.  The cases are
written for ptx_features_test (tests/features/div64.c), one per line:

    OP MODE A B WANT          OP is div, rcp or sqrt, MODE is rn, rz, rm or rp, the rest are 16 hex digits (B is 0 for rcp and sqrt),
                              WANT is the bits of the exact result, or "nan" when any NaN is right.

Classes of cases: the special operands (zeros, infinities, NaN, the largest and smallest numbers), random bit patterns, random normal
operands, operands whose quotient or root is within an ulp of the midpoint of two doubles (the hardest to round), exact quotients and
roots, results at the edges of the normal range (denormal results, overflow), and denormal operands.

usage: fdiv64_reference.py --cases N [--seed S] [--out FILE]      write the cases (N random ones for each operation and mode)
       fdiv64_reference.py --self-test                            check the reference against the float operations of the host (to
                                                                  nearest) and against its own invariants
"""
import argparse
import math
import random
import struct
import sys

MODES = ("rn", "rz", "rm", "rp")
INF = 0x7FF0000000000000
MAXF = 0x7FEFFFFFFFFFFFFF
FRACTION = 52
BIAS = 1023
MIN_Q = -1074  # the weight of the last bit of a denormal


def bits_to_float(b):
    return struct.unpack("<d", struct.pack("<Q", b))[0]


def float_to_bits(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def decode(b):
    """(sign, class, mantissa M, exponent E) with the magnitude M * 2**E; class is zero, inf, nan or num."""
    sign = b >> 63
    field = (b >> FRACTION) & 0x7FF
    frac = b & ((1 << FRACTION) - 1)
    if field == 0x7FF:
        return sign, ("inf" if frac == 0 else "nan"), 0, 0
    if field == 0:
        return (sign, "zero", 0, 0) if frac == 0 else (sign, "num", frac, MIN_Q)
    return sign, "num", frac | (1 << FRACTION), field - BIAS - FRACTION


def _scaled_quotient(n, d, e2):
    """(m, r, den, q): n / d * 2**e2 as the integer m of units of 2**q and the remainder r of den, q the weight of the last bit."""
    bl = n.bit_length() - d.bit_length()
    if (bl >= 0 and n < (d << bl)) or (bl < 0 and (n << -bl) < d):
        bl -= 1
    q = max(bl + e2 - FRACTION, MIN_Q)  # the value is in [2**(bl + e2), 2**(bl + e2 + 1))
    shift = e2 - q
    num = n << shift if shift > 0 else n
    den = d if shift >= 0 else d << -shift
    m, r = divmod(num, den)
    return m, r, den, q


def _rounded(m, r, den, up, down):
    """m, moved by one when the remainder r of den says so: up and down are the directions, neither is to nearest, ties to even."""
    if not r or down:
        return m
    twice = 2 * r
    return m + 1 if up or twice > den or (twice == den and (m & 1)) else m


def _encode(m, q, down):
    """The bits (no sign) of the integer m of units of 2**q, which may need one more bit than the format holds."""
    while m >= 1 << (FRACTION + 1):
        m >>= 1
        q += 1
    if m < 1 << FRACTION:
        return m  # a denormal or zero (q is MIN_Q)
    field = q + FRACTION + BIAS
    if field >= 0x7FF:
        return INF if not down else MAXF
    return (field << FRACTION) | (m - (1 << FRACTION))


def round_magnitude(n, d, e2, mode, neg):
    """The bits (no sign) of n / d * 2**e2, n > 0, d > 0, rounded as the mode says for a result of the sign neg."""
    up = (mode == "rp" and not neg) or (mode == "rm" and neg)
    down = mode == "rz" or (mode == "rp" and neg) or (mode == "rm" and not neg)
    m, r, den, q = _scaled_quotient(n, d, e2)
    return _encode(_rounded(m, r, den, up, down), q, down)


def exact_div(a, b, mode):
    sa, ca, ma, ea = decode(a)
    sb, cb, mb, eb = decode(b)
    sign = sa ^ sb
    if ca == "nan" or cb == "nan" or (ca == "zero" and cb == "zero") or (ca == "inf" and cb == "inf"):
        return "nan"
    if ca == "inf" or cb == "zero":
        return (sign << 63) | INF
    if ca == "zero" or cb == "inf":
        return sign << 63
    return (sign << 63) | round_magnitude(ma, mb, ea - eb, mode, bool(sign))


def exact_rcp(x, mode):
    return exact_div(float_to_bits(1.0), x, mode)


def exact_sqrt(x, mode):
    s, c, m, e = decode(x)
    if c == "nan":
        return "nan"
    if c == "zero":
        return x
    if s:
        return "nan"
    if c == "inf":
        return x
    if e % 2:
        m, e = m << 1, e - 1
    # sqrt(m * 2**e) = sqrt(m * 4**k) * 2**(e/2 - k): enough bits for the root to have 56 or more
    k = max(0, (58 * 2 - m.bit_length() + 1) // 2)
    big = m << (2 * k)
    root = math.isqrt(big)
    exact = root * root == big
    # root + 1/2 is above the root: the sticky bit goes in as one more low bit
    n = 2 * root + (0 if exact else 1)
    return round_magnitude(n, 1, e // 2 - k - 1, mode, False)


REFERENCE = {"div": lambda a, b, mode: exact_div(a, b, mode),
             "rcp": lambda a, b, mode: exact_rcp(a, mode),
             "sqrt": lambda a, b, mode: exact_sqrt(a, mode)}

SPECIAL = [0x0, 0x8000000000000000, 0x1, 0x8000000000000001, 0x000FFFFFFFFFFFFF, 0x800FFFFFFFFFFFFF, 0x0010000000000000,
           0x8010000000000000, 0x3FF0000000000000, 0xBFF0000000000000, 0x4000000000000000, 0x3FF8000000000000,
           0x4008000000000000, 0x4010000000000000, 0x7FEFFFFFFFFFFFFF, 0xFFEFFFFFFFFFFFFF, 0x7FF0000000000000, 0xFFF0000000000000,
           0x7FF8000000000000, 0xFFF8000000000001, 0x7FF0000000000001, 0x3FEFFFFFFFFFFFFF, 0x3FF0000000000001, 0x4340000000000000,
           0x0020000000000000, 0x7FE0000000000000, 0x3CA0000000000000, 0x7FD0000000000000, 0x0008000000000000, 0x7FDFFFFFFFFFFFFF,
           0x3FD5555555555555, 0x4005BF0A8B145769, 0x400921FB54442D18]


def normal(rng, lo=-1022, hi=1023):
    return (rng.getrandbits(1) << 63) | ((rng.randint(lo, hi) + BIAS) << FRACTION) | rng.getrandbits(FRACTION)


# The window of the short path (middle/fast64.c): an exponent field from WINDOW_LO_FIELD to WINDOW_HI_FIELD (2^-480 .. 2^480).  The cases
# below it put operands and results on both sides of its edges.
WINDOW_HALF_RANGE = 480  # --window-half: the implementation's own (PTX_F64_WINDOW_HALF_RANGE in ptx_nir.h)
WINDOW_LO_FIELD = BIAS - WINDOW_HALF_RANGE
WINDOW_HI_FIELD = BIAS + WINDOW_HALF_RANGE
WINDOW_MANTISSAS = (0, 1, 1 << 51, (1 << FRACTION) - 1, (1 << FRACTION) - 2, 0x5555555555555, 0xAAAAAAAAAAAAA)


def set_window(half):
    global WINDOW_HALF_RANGE, WINDOW_LO_FIELD, WINDOW_HI_FIELD
    WINDOW_HALF_RANGE, WINDOW_LO_FIELD, WINDOW_HI_FIELD = half, BIAS - half, BIAS + half


def window_operand(rng):
    """An operand whose exponent field is at or next to an edge of the window (inside, on it and outside), with a mantissa that rounds
    hard: a power of two, the next number, all ones, a pattern, or random."""
    field = rng.choice((WINDOW_LO_FIELD - 1, WINDOW_LO_FIELD, WINDOW_LO_FIELD + 1, WINDOW_HI_FIELD - 1, WINDOW_HI_FIELD,
                        WINDOW_HI_FIELD + 1, BIAS))
    mant = rng.choice(WINDOW_MANTISSAS) if rng.random() < 0.7 else rng.getrandbits(FRACTION)
    return (rng.getrandbits(1) << 63) | (field << FRACTION) | mant


def window_halfway_quotient(rng):
    """The hard quotients (within an ulp of a midpoint) of operands that all lie inside the window, the exponent of one at an edge."""
    a, b = near_halfway_quotient(rng, -WINDOW_HALF_RANGE, WINDOW_HALF_RANGE)
    edge = rng.choice((WINDOW_LO_FIELD, WINDOW_HI_FIELD))
    if rng.random() < 0.5:
        a = (a & ~(0x7FF << FRACTION)) | (edge << FRACTION)
    else:
        b = (b & ~(0x7FF << FRACTION)) | (edge << FRACTION)
    return a, b


def near_halfway_quotient(rng, lo=-900, hi=900):
    """(a, b) with a / b within an ulp of the midpoint of two doubles."""
    mb = (1 << FRACTION) | rng.getrandbits(FRACTION)
    mid = (rng.getrandbits(FRACTION) << 1 | 1) | (1 << (FRACTION + 1))  # a 54-bit odd number: a midpoint in [1, 2) times 2**53
    ma = (mid * mb + (1 << 52)) >> 53  # a / b is within 2**-54 of mid / 2**53
    ma += rng.choice((-1, 0, 0, 1))
    ea = rng.randint(lo, hi)
    eb = rng.randint(lo, hi)
    if ma < (1 << FRACTION):
        ma = 1 << FRACTION
    if ma >= (1 << (FRACTION + 1)):
        ma = (1 << (FRACTION + 1)) - 1
    sa, sb = rng.getrandbits(1), rng.getrandbits(1)
    return ((sa << 63) | ((ea + BIAS) << FRACTION) | (ma - (1 << FRACTION)),
            (sb << 63) | ((eb + BIAS) << FRACTION) | (mb - (1 << FRACTION)))


def edge_pair(rng):
    """(a, b) whose quotient is near the denormal range or near the overflow."""
    side = rng.choice(("small", "large", "denormal_in", "huge_in"))
    if side == "small":
        ea, eb = rng.randint(-1074, -900), rng.randint(0, 150)
    elif side == "large":
        ea, eb = rng.randint(900, 1023), rng.randint(-150, 0)
    elif side == "denormal_in":
        ea, eb = rng.randint(-1100, -1022), rng.randint(-1100, 1023)
    else:
        ea, eb = rng.randint(1000, 1023), rng.randint(-1100, -1000)
    out = []
    for e in (ea, eb):
        if e < -1022:
            m = rng.getrandbits(min(FRACTION, max(1, 1074 + e + 0)))
            out.append((rng.getrandbits(1) << 63) | (m if rng.random() < 0.7 else rng.getrandbits(FRACTION)))
        else:
            out.append((rng.getrandbits(1) << 63) | ((e + BIAS) << FRACTION) | rng.getrandbits(FRACTION))
    return out[0], out[1]


def exact_pair(rng):
    """(a, b) with a = b * c exactly, c of a few bits: the exact quotients."""
    mb = (1 << FRACTION) | rng.getrandbits(FRACTION)
    c = rng.getrandbits(rng.randint(1, 20)) | 1
    # a = b * c needs a mantissa of 53 bits: take b with its low bits cleared
    bits = 53 - c.bit_length()
    mb = ((mb >> bits) << bits) | (1 << bits if bits else 0)
    ma = mb * c
    ea = rng.randint(-500, 500)
    eb = rng.randint(-500, 500)
    while ma >= (1 << (FRACTION + 1)):
        ma >>= 1
        ea += 1
    while ma < (1 << FRACTION):
        ma <<= 1
        ea -= 1
    mb = (1 << FRACTION) | (mb & ((1 << FRACTION) - 1))
    return (((ea + BIAS) << FRACTION) | (ma - (1 << FRACTION)), ((eb + BIAS) << FRACTION) | (mb - (1 << FRACTION)))


def near_halfway_root(rng):
    """x within an ulp of the square of a midpoint of two doubles."""
    g = (1 << (FRACTION + 1)) | (rng.getrandbits(FRACTION + 1))  # 54 bits: 2 * (a 53-bit root) + 1 as g
    g |= 1
    sq = g * g  # (g / 2)**2 = sq / 4: between 2**106 and 2**108
    shift = sq.bit_length() - (FRACTION + 1)
    m = sq >> shift
    m += rng.choice((-1, 0, 1, 1))
    e = shift - 2 + rng.randint(-60, 60) * 2
    if m < (1 << FRACTION):
        m = 1 << FRACTION
    if m >= (1 << (FRACTION + 1)):
        m = (1 << (FRACTION + 1)) - 1
    field = e + FRACTION + BIAS
    field = max(1, min(0x7FE, field))
    return (field << FRACTION) | (m - (1 << FRACTION))


def make_cases(per_mode, seed):
    rng = random.Random(seed)
    lines = []

    def emit(op, mode, a, b):
        want = REFERENCE[op](a, b, mode)
        lines.append("%s %s %016x %016x %s" % (op, mode, a, b, "nan" if want == "nan" else "%016x" % want))

    for mode in MODES:
        # the special operands against each other
        for a in SPECIAL:
            for b in SPECIAL:
                emit("div", mode, a, b)
            emit("rcp", mode, a, 0)
            emit("sqrt", mode, a, 0)
        for _ in range(per_mode):
            kind = rng.random()
            if kind < 0.15:
                a, b = rng.getrandbits(64), rng.getrandbits(64)
            elif kind < 0.40:
                a, b = normal(rng, -300, 300), normal(rng, -300, 300)
            elif kind < 0.70:
                a, b = near_halfway_quotient(rng)
            elif kind < 0.85:
                a, b = edge_pair(rng)
            else:
                a, b = exact_pair(rng)
            emit("div", mode, a, b)
        # both sides of the edges of the window of the short path
        for _ in range(per_mode // 2):
            emit("div", mode, *(window_operand(rng), window_operand(rng)) if rng.random() < 0.5 else window_halfway_quotient(rng))
            emit("rcp", mode, window_operand(rng), 0)
            emit("sqrt", mode, window_operand(rng) & ~(1 << 63) if rng.random() < 0.9 else window_operand(rng), 0)
        for _ in range(per_mode):
            kind = rng.random()
            x = float_to_bits(abs(bits_to_float(rng.getrandbits(64)))) if kind < 0.2 else (
                normal(rng) & ~(1 << 63) if kind < 0.45 else near_halfway_root(rng))
            if kind >= 0.9:  # an exact square
                r = rng.getrandbits(rng.randint(1, 26)) | 1
                sq = float_to_bits(float(r * r) * 2.0 ** (2 * rng.randint(-100, 100)))
                x = sq
            emit("sqrt", mode, x, 0)
        for _ in range(per_mode):
            kind = rng.random()
            x = rng.getrandbits(64) if kind < 0.3 else (normal(rng) if kind < 0.7 else edge_pair(rng)[1])
            emit("rcp", mode, x, 0)
    return lines


def _check_nearest(rng):
    """to nearest against the float operations of the host (correctly rounded: Python's own division and math.sqrt)"""
    bad = 0
    for _ in range(200000):
        a, b = normal(rng, -200, 200), normal(rng, -200, 200)
        want = float_to_bits(bits_to_float(a) / bits_to_float(b))
        if exact_div(a, b, "rn") != want:
            bad += 1
            print("div rn mismatch", hex(a), hex(b), hex(exact_div(a, b, "rn")), hex(want))
        x = normal(rng) & ~(1 << 63)
        want = float_to_bits(math.sqrt(bits_to_float(x)))
        if exact_sqrt(x, "rn") != want:
            bad += 1
            print("sqrt rn mismatch", hex(x), hex(exact_sqrt(x, "rn")), hex(want))
    return bad


def _directed_ok(a, b):
    """the directed modes bracket the nearest one by at most one step; rz is toward zero"""
    sign = (a ^ b) >> 63
    lo, hi, rz, rn = (exact_div(a, b, m) & ~(1 << 63) for m in ("rm", "rp", "rz", "rn"))
    if sign:  # for a negative result rm is away from zero, rp toward it
        ok = lo >= hi and rz == hi and lo - hi in (0, 1)
    else:
        ok = hi >= lo and rz == lo and hi - lo in (0, 1)
    return ok and min(lo, hi) <= rn <= max(lo, hi)


def _check_directed(rng):
    bad = 0
    for _ in range(50000):
        a, b = normal(rng, -200, 200), normal(rng, -200, 200)
        if not _directed_ok(a, b):
            bad += 1
            print("directed order wrong", hex(a), hex(b))
    return bad


def _check_exact():
    """exact quotients and roots are the same in every mode"""
    bad = 0
    for a, b in ((float_to_bits(6.0), float_to_bits(3.0)), (float_to_bits(1.0), float_to_bits(0.5))):
        if len({exact_div(a, b, m) for m in MODES}) != 1:
            bad += 1
            print("an exact quotient depends on the mode")
    for x in (float_to_bits(4.0), float_to_bits(2.25), float_to_bits(2.0 ** -1074 * 4)):
        if len({exact_sqrt(x, m) for m in MODES}) != 1:
            bad += 1
            print("an exact root depends on the mode", hex(x))
    return bad


def _check_worked_values():
    """values worked by hand: 1/3 (0.333.. = 0x3FD5555555555555 and a little), an overflow, a denormal halved"""
    bad = 0
    one, three = float_to_bits(1.0), float_to_bits(3.0)
    third = {m: exact_div(one, three, m) for m in MODES}
    if not (third["rn"] == third["rz"] == third["rm"] == 0x3FD5555555555555 and third["rp"] == 0x3FD5555555555556):
        bad += 1
        print("1/3 is wrong", {m: hex(v) for m, v in third.items()})
    big = float_to_bits(2.0 ** 1023)
    ovf = {m: exact_div(big, float_to_bits(0.25), m) for m in MODES}
    if not (ovf["rn"] == INF and ovf["rz"] == MAXF and ovf["rm"] == MAXF and ovf["rp"] == INF):
        bad += 1
        print("overflow is wrong", {m: hex(v) for m, v in ovf.items()})
    tiny = {m: exact_div(0x1, float_to_bits(2.0), m) for m in MODES}
    if not (tiny["rn"] == 0 and tiny["rz"] == 0 and tiny["rm"] == 0 and tiny["rp"] == 1):
        bad += 1
        print("denormal halving is wrong", {m: hex(v) for m, v in tiny.items()})
    return bad


def self_test():
    rng = random.Random(1)
    bad = _check_nearest(rng) + _check_directed(rng) + _check_exact() + _check_worked_values()
    print("fdiv64_reference self test: %s" % ("PASS" if not bad else "%d FAILED" % bad))
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", type=int, default=0, help="random cases for each operation and mode")
    ap.add_argument("--seed", type=int, default=3063)
    ap.add_argument("--out", default="-")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--window-half", type=int, default=WINDOW_HALF_RANGE, help="the half range of the window of the short path")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    set_window(args.window_half)
    lines = make_cases(args.cases, args.seed)
    out = sys.stdout if args.out == "-" else open(args.out, "w")
    out.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
