#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""nvptx_panic_test.py NVPTX_COMPILE: legal PTX that made the code generator panic must compile (Track #3091).

A loop that tests a double for a NaN with setp.nan (or setp.num), branches on it and later selects on the same predicate made the
code generator swap the two sources of the comparison, and swapping a unary NaN test panicked with "Cannot flip unop" (nak/ir.rs).
The test is symmetric in its two sources, so a swap changes nothing.  The program is the reduced form of the kernel of the cuBLAS
norm reduction.  Each program must compile (exit status 0) at the capabilities below; a panic is exit status 3.
That a swap changes nothing is tested where the swap is made, in the unit test of nak/ir.rs (float_cmp_tests: every comparison with its
sources swapped, on a set of values with NaNs and zeros).  The exit status of this test is the number of programs that did not compile."""
import subprocess
import sys

LOOP = '.version 8.7\n.target sm_86\n.address_size 64\n\n.visible .entry k(.param .u64 p)\n{\n    .reg .pred %pn, %pl, %pc;\n    .reg .b32 %n;\n    .reg .b64 %pa, %x, %ax, %m, %prev, %q, %acc, %r, %res;\n    ld.param.u64 %pa, [p];\n    mov.b32 %n, 8;\n    mov.f64 %acc, 0d0000000000000000;\n    mov.f64 %m, 0d3FF0000000000000;\n$loop:\n    ld.global.f64 %x, [%pa];\n    abs.f64 %ax, %x;\n    setp.nan.f64 %pn, %x, %x;\n    mov.f64 %prev, %m;\n    mov.f64 %m, %ax;\n    @%pn bra $next;\n    div.rn.f64 %q, %ax, %prev;\n    fma.rn.f64 %acc, %q, %q, %acc;\n    mov.f64 %m, %prev;\n$next:\n    add.s32 %n, %n, -1;\n    setp.ne.b32 %pl, %n, 0;\n    @%pl bra $loop;\n    sqrt.rn.f64 %r, %acc;\n    mul.f64 %res, %m, %r;\n    selp.f64 %res, %m, %res, %pn;\n    st.global.f64 [%pa], %res;\n    ret;\n}\n'

CAPABILITIES = ('86', '120', '121')


def programs():
    yield 'setp.nan', LOOP
    yield 'setp.num', LOOP.replace('setp.nan.f64 %pn, %x, %x', 'setp.num.f64 %pn, %x, %x').replace(
        '@%pn bra $next', '@!%pn bra $next')


def main():
    nc, bad = sys.argv[1], 0
    for name, text in programs():
        for sm in CAPABILITIES:
            r = subprocess.run([nc, '--sm', sm], input=text.replace('sm_86', 'sm_' + sm).encode(), capture_output=True)
            if r.returncode != 0:
                bad += 1
                print(f'{name} at sm {sm}: exit {r.returncode}: {r.stderr[:160]!r}')
    print(f'{2 * len(CAPABILITIES)} compiles, {bad} failed')
    return min(bad, 255)


if __name__ == '__main__':
    sys.exit(main())
