#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""cvt.rn.satfinite to e4m3x2, e5m2x2 and e2m1x2 is integer arithmetic in the final machine code.

The builder rounds on the bits of the f32 (middle/cvtf8.c).  NAK could still put the bits through a float
instruction (a move that canonicalises, a compare that flushes a denormal): the NaN and the denormal inputs
are exactly the ones such an instruction would change.  This test reads the final instructions the compiler
prints (NAK_DEBUG=print) and refuses any float instruction, and it tests its own detector.

usage: nvptx_cvtf8_test.py NVPTX_COMPILE
"""
import os
import re
import subprocess
import sys

helper = sys.argv[1]
ok = bad = 0

# The mnemonics of the float units of the final code: arithmetic, compares, min and max, conversions, the multi-function unit.
FLOAT_OP = re.compile(r"=\s*(?:fadd|fmul|ffma|fsetp|fmnmx|fsel|frnd|f2f|f2i|i2f|i2i\.f|mufu|hadd2|hmul2|hfma2|dadd|dmul|dfma|dsetp)\b")

FORMATS = ("e4m3x2", "e5m2x2", "e2m1x2")
TARGETS = ((100, "sm_100a"), (120, "sm_120a"))


def kernel(target, fmt):
    return (".version 9.0\n.target %s\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n"
            "\t.reg .b64 %%rd<2>;\n\t.reg .b16 %%h<2>;\n\t.reg .f32 %%f<3>;\n"
            "\tld.param.u64 %%rd1, [p];\n\tld.global.f32 %%f1, [%%rd1];\n\tld.global.f32 %%f2, [%%rd1+4];\n"
            "\tcvt.rn.satfinite.%s.f32 %%h1, %%f1, %%f2;\n\tst.global.b16 [%%rd1+8], %%h1;\n\tret;\n}\n" % (target, fmt))


def final_lines(sm, text):
    env = dict(os.environ, NAK_DEBUG="print")
    p = subprocess.run([helper, "--sm", str(sm)], input=text.encode(), capture_output=True, env=env, timeout=120)
    lines = [ln.strip() for ln in p.stderr.decode(errors="replace").splitlines()]
    marked = [i for i, ln in enumerate(lines) if "// delay=" in ln]
    return p.returncode, lines[marked[0]:marked[-1] + 1] if marked else []


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


for text in ("r0 = fadd r0 r1   // delay=5", "r0 = ffma.ftz r0 r1 r2", "r0 = mufu.rcp r0", "r0 = f2f.f16.f32 r1"):
    check(FLOAT_OP.search(text) is not None, "the detector sees a float instruction in: " + text)
for text in ("ur9 = lop3.LUT[0xc0] ur11 ur9 rZ", "ur9 = shf.l.w.i32 ur3 rZ 0x7", "ur9 = iadd3 ur9 ur10 rZ", "ur9 = sel up0 ur9 ur10"):
    check(FLOAT_OP.search(text) is None, "the detector sees no float instruction in: " + text)

# the detector fires on the code of a real float operation
rc, lines = final_lines(120, kernel("sm_120a", "e4m3x2").replace("cvt.rn.satfinite.e4m3x2.f32 %h1, %f1, %f2;",
                                                                 "add.f32 %f1, %f1, %f2;\n\tcvt.rn.f16.f32 %h1, %f1;"))
check(rc == 0 and any(FLOAT_OP.search(ln) for ln in lines), "the detector finds the float instruction of an add.f32")

for sm, target in TARGETS:
    for fmt in FORMATS:
        rc, lines = final_lines(sm, kernel(target, fmt))
        floats = [ln for ln in lines if FLOAT_OP.search(ln)]
        check(rc == 0 and lines and not floats, "%s on sm %d is integer instructions only" % (fmt, sm), "rc=%d %s" % (rc, floats[:2]))

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(0 if bad == 0 else 1)
