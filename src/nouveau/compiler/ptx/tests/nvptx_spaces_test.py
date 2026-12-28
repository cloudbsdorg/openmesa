#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""The programs of the reviews of the kinds, with the outcome each has to have.

usage: nvptx_spaces_test.py NVPTX_COMPILE DATA_DIR

data/spaces/expected.txt lists a module and its outcome: `refused`, or `builds`
with the memories its final code has to read (need:) and must not read (no:), out
of global, shared, local and table (constant buffer 1).  The modules are the
reproducers of the reviews (r1 to r10: the difference of two addresses, a slot
written through a second name, an undefined register), the rebase of a pointer
(rebase, rebasep), helpers that take a pointer to a shared, local or by-value
object (E1 to E5), kernels that keep pointers in the frame (c1) and 64-bit
parameters changed in loops (g), as clang 19 and 23 emit them at -O0 and -O2.
"""
import os
import re
import subprocess
import sys

nc, data = sys.argv[1], os.path.join(sys.argv[2], "spaces")
PAT = {"global": r"\b(ld|st)\.global\b", "shared": r"\b(ld|st)\.shared\b",
       "local": r"\b(ld|st)\.local\b", "table": r"c\[0x1\]"}
ok = bad = 0


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


with open(os.path.join(data, "expected.txt")) as f:
    for line in f:
        name, *want = line.split()
        text = open(os.path.join(data, name)).read()
        sm = re.search(r"\.target\s+sm_(\d+)", text)
        r = subprocess.run([nc, "--sm", sm.group(1) if sm else "80"], input=text.encode(),
                           capture_output=True, env=dict(os.environ, NAK_DEBUG="print"), timeout=120)
        err = r.stderr.decode(errors="replace")
        final = [ln for ln in err.splitlines() if "delay=" in ln]
        if want[0] == "refused":
            check(r.returncode == 1 and "nvptx-compile:" in err, "%s is refused" % name,
                  "rc=%d" % r.returncode)
            continue
        good = r.returncode == 0
        for w in want[1:]:
            kind, names = w.split(":")
            for n in names.split(","):
                has = any(re.search(PAT[n], ln) for ln in final)
                good = good and (has if kind == "need" else not has)
        check(good, "%s builds as the program means" % name,
              "rc=%d %s" % (r.returncode, " ".join(want[1:])))

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(1 if bad else 0)
