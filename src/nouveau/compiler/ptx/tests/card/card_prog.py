# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""What a card program is, and the inputs they share.

A program is a PTX kernel `k(pin, pout, pn)`: thread i reads `in_words` words at pin + i * in_words * 4,
runs the body, and writes `out_words` words at pout + i * out_words * 4.  Some programs also use a
scratch area of `scratch_words` words that follows the inputs in the input buffer (atomics): the
host sends it initialised and gets it back after the run.  The body sees the inputs in %a0.. and puts
its results in %o0..; %r1..%r5 and %rd1..%rd6 belong to the frame (%r4 is the thread, %r5 the index of the
element, %rd3 the scratch area, %rd4 the input row, %rd6 the output row).
"""
import random
from dataclasses import dataclass, field
from typing import Callable, List, Optional

BLOCK = 128          # threads of a block; every program has a multiple of it in elements
MASK32 = 0xffffffff
CARD_SM = 120        # the target of the card of the test boot (the RTX 5060 Ti)

# f32 patterns the programs start with: zeros, denormals, the smallest normal, ones, halfway
# cases of the roundings, large and infinite values, NaNs.
SPECIAL_F32 = [
    0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x00000002, 0x007fffff, 0x807fffff, 0x00400000,
    0x00800000, 0x80800000, 0x00800001, 0x3f800000, 0xbf800000, 0x3f800001, 0x3f7fffff, 0x3fc00000,
    0x40000000, 0xc0000000, 0x40400000, 0x40490fdb, 0x3effffff, 0x3f000000, 0x3dcccccd, 0x41200000,
    0x33800000, 0x33800001, 0x477fe000, 0x477fefff, 0x477ff000, 0x7f7fffff, 0xff7fffff, 0x7f000000,
    0x7f800000, 0xff800000, 0x7fc00000, 0xffc00001, 0x7f800001, 0x4b800000, 0x5f800000, 0x1f800000,
]


@dataclass
class Program:
    name: str
    body: str                           # the PTX of the body
    in_words: int
    out_words: int
    make_inputs: Callable[[random.Random, int], List[List[int]]]   # (rng, n) -> rows of in_words words
    ref: Callable[[List[int]], List[int]]                           # one row -> its out_words words
    cmp: List[str]                      # per output word: "int", "bits", "ulp:N", "ex2", "lg2:K", ...
    n: int = 4 * BLOCK * 4
    scratch: List[int] = field(default_factory=list)                # initial words of the scratch area
    ref_all: Optional[Callable[[List[List[int]]], List[List[int]]]] = None   # when a row depends on others
    ref_scratch: Optional[Callable[[List[List[int]]], List[int]]] = None
    decls: str = ""                     # module scope declarations
    funcs: str = ""                     # device functions
    needs_sm: int = 80                  # the first target of the instructions used
    target_suffix: str = ""             # "a" for the instructions of an architecture-specific target (sm_120a)
    note: str = ""


def prologue(p, sm):
    lines = [".version 9.0", f".target sm_{sm}{p.target_suffix}", ".address_size 64", p.decls, p.funcs,
             ".visible .entry k(.param .u64 pin, .param .u64 pout, .param .u32 pn)", "{",
             "\t.reg .pred %p<8>;", "\t.reg .b32 %r<40>;", "\t.reg .b64 %rd<20>;", "\t.reg .f32 %f<16>;",
             "\t.reg .f64 %fd<8>;", "\t.reg .b16 %h<8>;", "\t.reg .f16 %hf<8>;", "\t.reg .b8 %hb<8>;",
             f"\t.reg .b32 %a<{max(p.in_words, 1)}>;", f"\t.reg .b32 %o<{max(p.out_words, 1)}>;",
             "\tld.param.u64 %rd1, [pin];", "\tld.param.u64 %rd2, [pout];",
             "\tcvta.to.global.u64 %rd1, %rd1;", "\tcvta.to.global.u64 %rd2, %rd2;",
             "\tmov.u32 %r2, %ctaid.x;", "\tmov.u32 %r3, %ntid.x;", "\tmov.u32 %r4, %tid.x;",
             "\tmad.lo.u32 %r5, %r2, %r3, %r4;",
             f"\tmul.wide.u32 %rd5, %r5, {4 * p.in_words};",
             "\tadd.u64 %rd4, %rd1, %rd5;",
             f"\tmul.wide.u32 %rd5, %r5, {4 * p.out_words};",
             "\tadd.u64 %rd6, %rd2, %rd5;",
             f"\tadd.u64 %rd3, %rd1, {4 * p.in_words * p.n};"]
    lines += [f"\tld.global.b32 %a{i}, [%rd4+{4 * i}];" for i in range(p.in_words)]
    return "\n".join(lines) + "\n"


def epilogue(p):
    stores = [f"\tst.global.b32 [%rd6+{4 * i}], %o{i};" for i in range(p.out_words)]
    return "\n".join(stores) + "\n\tret;\n}\n"


def ptx_text(p, sm=CARD_SM):
    return prologue(p, sm) + p.body + epilogue(p)


def rows_of(rng, n, in_words, gen):
    """n rows; the first rows are the special ones from gen, then random ones."""
    rows = []
    for row in gen(rng, in_words):
        rows.append(row)
        if len(rows) == n:
            break
    return rows


def float_rows(in_words):
    """The generator of the rows of f32 patterns: all specials against all specials, then a dense sweep."""
    def gen(rng, n):
        rows = []
        if in_words == 1:
            rows += [[x] for x in SPECIAL_F32]
        elif in_words == 2:
            rows += [[a, b] for a in SPECIAL_F32 for b in SPECIAL_F32]
        else:
            rows += [[a, b] + [SPECIAL_F32[(i * 7 + j) % len(SPECIAL_F32)] for j in range(in_words - 2)]
                     for i, a in enumerate(SPECIAL_F32) for b in SPECIAL_F32[:12]]
        while len(rows) < n:
            rows.append([dense_f32(rng) for _ in range(in_words)])
        return rows[:n]
    return gen


def dense_f32(rng):
    """A float pattern: a third of them over the whole range of exponents, a third near one, a third any."""
    k = rng.randrange(3)
    if k == 0:
        return rng.getrandbits(32)
    if k == 1:
        return (rng.getrandbits(1) << 31) | ((rng.randrange(120, 135)) << 23) | rng.getrandbits(23)
    return (rng.getrandbits(1) << 31) | (rng.randrange(0, 256) << 23) | rng.getrandbits(23)


def int_rows(in_words):
    edges = [0, 1, 2, 3, 7, 8, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff, 0x80000000,
             0x80000001, 0xfffffffe, 0xffffffff, 0x55555555, 0xaaaaaaaa, 31, 32, 33, 63, 64]

    def gen(rng, n):
        rows = [[a, b] + [edges[(i + j) % len(edges)] for j in range(in_words - 2)]
                for i, a in enumerate(edges) for b in edges] if in_words >= 2 else [[a] for a in edges]
        while len(rows) < n:
            rows.append([rng.getrandbits(32) for _ in range(in_words)])
        return rows[:n]
    return gen
