#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The machine code of an f32 operation without .ftz carries no FTZ bit (and no DNZ bit).

PTX flushes a denormal only when the instruction says .ftz; the .ftz forms
flush by themselves in the builder (middle/ftz.c).  NAK sets FTZ on every f32
instruction unless the shader says that denormals are preserved, so a program
without .ftz must give the compiler the float controls that say so.  The
evaluator of the feature test computes the NIR on the host and cannot see the
bit: this test reads the final instructions the compiler prints (NAK_DEBUG=print).

usage: nvptx_ftz_test.py NVPTX_COMPILE
"""
import os
import re
import subprocess
import sys

helper = sys.argv[1]
ok = bad = 0

HEADER = ".version 9.0\n.target sm_%d\n.address_size 64\n"
TARGETS = (80, 90, 120)

# One instruction of f32 with no .ftz, over %f1 and %f2, its result in %f3 (or the predicate %p1).
FORMS = [
    ("add", "add.f32 %f3, %f1, %f2;"),
    ("add.rn", "add.rn.f32 %f3, %f1, %f2;"),
    ("sub", "sub.f32 %f3, %f1, %f2;"),
    ("mul", "mul.f32 %f3, %f1, %f2;"),
    ("fma.rn", "fma.rn.f32 %f3, %f1, %f2, %f1;"),
    ("min", "min.f32 %f3, %f1, %f2;"),
    ("max", "max.f32 %f3, %f1, %f2;"),
    ("setp.lt", "setp.lt.f32 %p1, %f1, %f2;\n\tselp.f32 %f3, %f1, %f2, %p1;"),
    ("cvt.rn.f16.f32", "cvt.rn.f16.f32 %h1, %f1;\n\tcvt.f32.f16 %f3, %h1;"),
    ("cvt.rzi.s32.f32", "cvt.rzi.s32.f32 %r1, %f1;\n\tcvt.rn.f32.s32 %f3, %r1;"),
    ("mul of a selp (an fmulz candidate)",
     "setp.lt.f32 %p1, %f1, %f2;\n\tselp.f32 %f4, 0f3F800000, 0f00000000, %p1;\n\tmul.f32 %f3, %f4, %f2;"),
    ("fma of a selp (an ffmaz candidate)",
     "setp.lt.f32 %p1, %f1, %f2;\n\tselp.f32 %f4, 0f3F800000, 0f00000000, %p1;\n\tfma.rn.f32 %f3, %f4, %f2, %f1;"),
    ("abs", "abs.f32 %f3, %f1;"),
    ("neg", "neg.f32 %f3, %f1;"),
    # what the compiler builds out of other f32 operations (middle/sqrtrn.c, div.c, ex2.c)
    ("sqrt.rn", "sqrt.rn.f32 %f3, %f1;"),
    ("div.rn", "div.rn.f32 %f3, %f1, %f2;"),
    ("rcp.rn", "rcp.rn.f32 %f3, %f1;"),
    ("ex2.approx", "ex2.approx.f32 %f3, %f1;"),
    ("lg2.approx", "lg2.approx.f32 %f3, %f1;"),
    # f16 and f64: the preserve bits of these widths are stated too
    ("f16 add", "cvt.rn.f16.f32 %hf1, %f1;\n\tcvt.rn.f16.f32 %hf2, %f2;\n\tadd.rn.f16 %hf3, %hf1, %hf2;\n\tcvt.f32.f16 %f3, %hf3;"),
    ("f64 add", "cvt.f64.f32 %fd1, %f1;\n\tcvt.f64.f32 %fd2, %f2;\n\tadd.rn.f64 %fd3, %fd1, %fd2;\n\tcvt.rn.f32.f64 %f3, %fd3;"),
    ("f64 fma", "cvt.f64.f32 %fd1, %f1;\n\tcvt.f64.f32 %fd2, %f2;\n\tfma.rn.f64 %fd3, %fd1, %fd2, %fd1;\n\tcvt.rn.f32.f64 %f3, %fd3;"),
]


def kernel(sm, insn):
    return (HEADER % sm + ".visible .entry k(.param .u64 p)\n{\n"
            "\t.reg .b64 %rd<3>;\n\t.reg .f32 %f<5>;\n\t.reg .b16 %h<2>;\n\t.reg .b32 %r<3>;\n\t.reg .pred %p<2>;\n\t.reg .f16 %hf<4>;\n\t.reg .f64 %fd<4>;\n"
            "\tld.param.u64 %rd1, [p];\n\tld.global.f32 %f1, [%rd1];\n\tld.global.f32 %f2, [%rd1+4];\n"
            "\t" + insn + "\n\tst.global.f32 [%rd1+8], %f3;\n\tret;\n}\n")


# A final instruction that carries the FTZ or the DNZ bit, in any spelling the printer may use.
FLUSH_BIT = re.compile(r"(?i)(?:^|[\s._])(?:ftz|dnz)(?:$|[\s._,;])")


def is_flushed(line):
    return FLUSH_BIT.search(line) is not None


def final_lines(sm, insn):
    """The final instructions: from the first to the last line that carries a delay, every line between
    (an instruction with no delay comment is one of them)."""
    env = dict(os.environ, NAK_DEBUG="print")
    p = subprocess.run([helper, "--sm", str(sm)], input=kernel(sm, insn).encode(),
                       capture_output=True, env=env, timeout=120)
    err = p.stderr.decode(errors="replace")
    lines = [ln.strip() for ln in err.splitlines()]
    marked = [i for i, ln in enumerate(lines) if "// delay=" in ln]
    return p.returncode, err, lines[marked[0]:marked[-1] + 1] if marked else []


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


# The detector is itself tested: each of these lines carries the bit, each of the others does not.
for text in ("r0  = fadd.ftz r0 r1   // delay=5", "r0 = fmul.FTZ r0 r1", "FMUL_FTZ r0 r1", "r0 = ffma.dnz r0 r1 r2  // delay=1",
             "r0 = fmnmx.ftz.nan r0 r1 pT", "r2 = frnd.f32.f32.rz.ftz r0"):
    check(is_flushed(text), "the detector sees the bit in: " + text)
for text in ("r0  = fadd r0 r1   // delay=5", "r0 = ld.global.b32 [rZ+ur0..2], pT", "r0 = mufu.sqrt.f32 r0", "exit"):
    check(not is_flushed(text), "the detector sees no bit in: " + text)

for sm in TARGETS:
    for name, insn in FORMS:
        rc, err, lines = final_lines(sm, insn)
        flushed = [ln for ln in lines if is_flushed(ln)]
        check(rc == 0 and lines and not flushed, "sm_%d %s has no FTZ in the machine code" % (sm, name),
              "rc=%d %s %s" % (rc, err.splitlines()[:1], flushed[:2]))

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(0 if bad == 0 else 1)
