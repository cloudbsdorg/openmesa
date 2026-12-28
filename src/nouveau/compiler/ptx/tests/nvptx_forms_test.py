#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""No form of a float instruction may stop the compiler: every combination of an
instruction, a modifier list and a type is built, or refused with a message, and
never a signal, an assertion, an internal error or an exit status of another
kind.

usage: nvptx_forms_test.py NVPTX_COMPILE

The table is the cross product of the instructions (arithmetic, setp with all
18 comparisons, selp, cvt) with the 18 types of the ISA that a register can
hold, and with the modifiers the ISA gives them and the ones it does not.  To
keep the run under two minutes (6 jobs) the product is cut: every type with a
short list of modifiers, every modifier on a few types (MODIFIER_TYPES), and
cvt between every pair of types without a modifier, and with every modifier on
the pairs of MODIFIER_TYPES.  The failures are counted for each opcode.
"""
import collections
import itertools
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

JOBS = 6
TIMEOUT_SECONDS = 60
EXIT_BUILT = 0
EXIT_REFUSED = 1
# Exit status 3 is a fault of the compiler (nvptx-compile(1)): the test reads the
# status, and also refuses a refusal (status 1) that calls itself an internal error.
EXIT_INTERNAL = 3
# A refusal that says it is an internal error is a fault of ours with the wrong status.
INTERNAL_WORDS = re.compile(r"internal (compiler )?error|assertion", re.IGNORECASE)

# type -> (the register declaration, the registers of the type)
TYPES = {
    "f16": (".b16", "%h"), "bf16": (".b16", "%h"), "f16x2": (".b32", "%w"),
    "bf16x2": (".b32", "%w"), "f32": (".f32", "%f"), "f64": (".f64", "%d"),
    "s8": (".b16", "%h"), "u8": (".b16", "%h"), "b8": (".b16", "%h"),
    "s16": (".s16", "%x"), "u16": (".u16", "%y"), "b16": (".b16", "%h"),
    "s32": (".s32", "%i"), "u32": (".u32", "%u"), "b32": (".b32", "%w"),
    "s64": (".s64", "%l"), "u64": (".u64", "%q"), "b64": (".b64", "%z"),
}
# Plain forms that have to build: they show that the registers and the kernel around them are right.
CONTROLS = ("add.u32 %u1, %u2, %u3;", "cvt.u8.u32 %h1, %u2;", "setp.le.f32 %p1, %f1, %f2;",
            "add.s64 %l1, %l2, %l3;", "cvt.s32.s16 %i1, %x2;")
FLOAT_TYPES = ("f16", "bf16", "f16x2", "bf16x2", "f32", "f64")
ALL_TYPES = tuple(TYPES)

# opcode -> number of source operands, and what it needs besides
UNARY = ("neg", "abs", "rcp", "sqrt", "rsqrt", "ex2", "lg2", "sin", "cos", "tanh")
BINARY = ("add", "sub", "mul", "div", "rem", "min", "max", "copysign")
TERNARY = ("mad", "fma")
SHORT_MODIFIERS = ("", ".ftz", ".rn", ".approx.ftz", ".sat", ".wide")
MODIFIER_TYPES = ("f16", "f32", "f64", "f16x2", "s8", "u8", "s32", "u64")
ARITH_MODIFIERS = ("", ".ftz", ".rn", ".rn.ftz", ".approx", ".approx.ftz", ".full",
                   ".full.ftz", ".sat", ".ftz.sat", ".rz", ".rm", ".rp", ".rna", ".lo",
                   ".hi", ".wide", ".relu", ".NaN", ".rn.sat", ".rn.relu")
CVT_MODIFIERS = ("", ".rn", ".rz", ".rm", ".rp", ".rna", ".rni", ".rzi", ".rmi", ".rpi",
                 ".ftz", ".rn.ftz", ".rzi.ftz", ".rni.ftz", ".sat", ".satfinite", ".relu",
                 ".rn.relu", ".rzi.sat")
# every comparison the ISA names (9.3.1.1 and 9.3.1.3)
SETP_COMPARES = ("eq", "ne", "lt", "le", "gt", "ge", "lo", "ls", "hi", "hs",
                 "equ", "neu", "ltu", "leu", "gtu", "geu", "num", "nan")

REGISTERS = "\n".join("\t.reg %s %s<4>;" % row for row in sorted(set(TYPES.values())))
KERNEL = """.version 8.0
.target sm_90
.address_size 64
.visible .entry k()
{
""" + REGISTERS + """
\t.reg .pred %p<4>;
\tINSTRUCTION
\tret;
}
"""


def reg(ty, n):
    return "%s%d" % (TYPES[ty][1], n)


def instruction(opcode, modifiers, ty, nsrc):
    ops = ", ".join(reg(ty, n) for n in range(1, nsrc + 2))
    return "%s%s.%s %s;" % (opcode, modifiers, ty, ops)


def arithmetic_cases():
    for opcode, nsrc in [(o, 1) for o in UNARY] + [(o, 2) for o in BINARY] + [(o, 3) for o in TERNARY]:
        for mods, ty in itertools.product(SHORT_MODIFIERS, ALL_TYPES):
            yield instruction(opcode, mods, ty, nsrc)
        for mods, ty in itertools.product(ARITH_MODIFIERS, MODIFIER_TYPES):
            yield instruction(opcode, mods, ty, nsrc)


def compare_cases():
    for cmp_, mods, ty in itertools.product(SETP_COMPARES, ("", ".ftz"), ALL_TYPES):
        yield "setp.%s%s.%s %%p1, %s, %s;" % (cmp_, mods, ty, reg(ty, 1), reg(ty, 2))
    for mods, ty in itertools.product(("", ".ftz"), ALL_TYPES):
        yield "selp%s.%s %s, %s, %s, %%p1;" % (mods, ty, reg(ty, 1), reg(ty, 2), reg(ty, 3))


def conversion_cases():
    pairs = [("", d, s) for d, s in itertools.product(ALL_TYPES, ALL_TYPES)]
    pairs += [(m, d, s) for m in CVT_MODIFIERS
              for d, s in itertools.product(MODIFIER_TYPES, MODIFIER_TYPES)]
    for mods, dst, src in pairs:
        yield "cvt%s.%s.%s %s, %s;" % (mods, dst, src, reg(dst, 1), reg(src, 2))


def cases():
    yield from arithmetic_cases()
    yield from compare_cases()
    yield from conversion_cases()


def run_one(compiler, insn):
    """The verdict of one instruction: None when it is built or refused with a
    message, else what went wrong."""
    text = KERNEL.replace("INSTRUCTION", insn)
    try:
        r = subprocess.run(["nice", compiler, "--sm", "90"], input=text.encode(),
                           capture_output=True, timeout=TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        return "%s: no answer in %d seconds" % (insn, TIMEOUT_SECONDS)
    err = r.stderr.decode(errors="replace").strip()
    if r.returncode == EXIT_BUILT:
        return None
    if r.returncode == EXIT_REFUSED and err and not INTERNAL_WORDS.search(err):
        return None
    if r.returncode == EXIT_INTERNAL:
        return "%s: a fault of the compiler (exit status %d)" % (insn, EXIT_INTERNAL)
    return "%s: exit status %d: %s" % (insn, r.returncode, err.splitlines()[0][:160] if err else "no message")


def main():
    compiler = sys.argv[1]
    insns = sorted(set(cases()))
    with ThreadPoolExecutor(JOBS) as pool:
        verdicts = list(pool.map(lambda i: run_one(compiler, i), insns))
    bad = [v for v in verdicts if v]
    per_opcode = collections.Counter(re.match(r"[a-z0-9]+", v).group(0) for v in bad)
    stopped = len(bad)
    for insn in CONTROLS:
        r = subprocess.run([compiler, "--sm", "90"], input=KERNEL.replace("INSTRUCTION", insn).encode(),
                           capture_output=True, timeout=TIMEOUT_SECONDS)
        if r.returncode != EXIT_BUILT:
            bad.append("%s: a plain form is not built: %s" % (insn, r.stderr.decode(errors="replace")[:120]))
    for v in bad[:20]:
        print("not ok - " + v)
    for opcode, count in sorted(per_opcode.items()):
        print("not ok - %s: %d forms stopped the compiler" % (opcode, count))
    print("%s - %d forms built or refused with a message, %d stopped the compiler"
          % ("ok" if not bad else "not ok", len(insns) - stopped, stopped))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
