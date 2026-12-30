#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The memory order of ld.acquire, st.release and the system scope atomics, in the final machine code.

The test reads the final instructions the compiler prints (NAK_DEBUG=print), for every target from sm_75
to sm_121:
  - ld.acquire.gpu: the load, then the barrier, then a later load of another address (no later pass moves
    the access over the barrier, the optimiser on);
  - st.release.gpu: an earlier store of another address, then the barrier, then the release store;
  - atom.sys is an atomic of the system scope in the final code (the access bit of the PTX scope reaches
    the encoder through every pass), atom.gpu one of the GPU scope;
  - ld.release and st.acquire are refused, with a refusal and not a fault.

usage: nvptx_memorder_test.py NVPTX_COMPILE
"""
import os
import subprocess
import sys

helper = sys.argv[1]
TARGETS = (75, 80, 86, 89, 90, 100, 103, 120, 121)
ok = bad = 0
EXIT_REFUSED = 1


def run(sm, body):
    text = (".version 8.8\n.target sm_%d\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n"
            ".reg .b32 %%r<16>; .reg .b64 %%rd<8>;\nld.param.u64 %%rd0,[p];\n%s\nret;\n}\n" % (sm, body))
    p = subprocess.run([helper, "--sm", str(sm)], input=text.encode(), capture_output=True,
                       env=dict(os.environ, NAK_DEBUG="print"), timeout=120)
    lines = [ln.strip() for ln in p.stderr.decode(errors="replace").splitlines()]
    marked = [i for i, ln in enumerate(lines) if "// delay=" in ln]
    return p.returncode, (lines[marked[0]:marked[-1] + 1] if marked else []), p.stderr.decode(errors="replace")


def find(lines, *keys):
    for i, ln in enumerate(lines):
        if all(k in ln for k in keys):
            return i
    return -1


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


for sm in TARGETS:
    rc, a, _ = run(sm, "ld.acquire.gpu.global.u32 %r1,[%rd0];\nld.global.u32 %r2,[%rd0+64];\n"
                       "add.u32 %r3,%r1,%r2;\nst.global.u32 [%rd0+128],%r3;")
    first, fence, later = find(a, "ld.global"), find(a, "membar"), find(a, "+0x40")
    check(rc == 0 and 0 <= first < fence < later,
          "sm_%d: ld.acquire is the load, the barrier, and then the later load" % sm, "%d %d %d" % (first, fence, later))
    rc, r, _ = run(sm, "ld.global.u32 %r1,[%rd0+8];\nst.global.u32 [%rd0+16],%r1;\n"
                       "st.release.gpu.global.u32 [%rd0+192],%r1;\nld.global.u32 %r2,[%rd0+24];\n"
                       "st.global.u32 [%rd0+32],%r2;")
    before, fence, rel = find(r, "st.global", "+0x10"), find(r, "membar"), find(r, "st.global", "+0xc0")
    check(rc == 0 and 0 <= before < fence < rel,
          "sm_%d: st.release is the earlier store, the barrier, and then the store" % sm, "%d %d %d" % (before, fence, rel))
    for scope in ("sys", "gpu"):
        rc, s, _ = run(sm, "atom.%s.global.add.u32 %%r1,[%%rd0],%%r2;\nst.global.u32 [%%rd0+64],%%r1;" % scope)
        at = [ln for ln in s if "atom" in ln]
        check(rc == 0 and at and all(("." + scope) in ln for ln in at),
              "sm_%d: atom.%s is an atomic of that scope in the final code" % (sm, scope), str(at))
    for form in ("ld.release.gpu.global.u32 %r1,[%rd0];", "st.acquire.gpu.global.u32 [%rd0],%r1;"):
        rc, _, err = run(sm, form)
        check(rc == EXIT_REFUSED and "not a form" in err,
              "sm_%d: %s is refused, not a fault" % (sm, form.split()[0]), "rc=%d" % rc)

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(0 if bad == 0 else 1)
