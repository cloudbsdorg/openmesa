#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""
nvptx_fdiv64_test.py - div, rcp and sqrt of f64 in the four roundings against the exact result (CloudBSD fork, Track #3063).

Makes the cases with fdiv64_reference.py (integers of any length; N random ones for each operation and mode, and the special operands
against each other), runs ptx_features_test on them (PTX_FDIV64_CASES, the group div64) and fails when any case is wrong.  The reference
itself is checked first (--self-test), so a wrong reference cannot make a wrong compiler pass.

usage: nvptx_fdiv64_test.py PTX_FEATURES_TEST [--cases N] [--seed S]
"""
import argparse
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("features_test")
    ap.add_argument("--cases", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=3063)
    args = ap.parse_args()
    reference = os.path.join(HERE, "fdiv64_reference.py")
    ref = subprocess.run([sys.executable, reference, "--self-test"], capture_output=True, text=True)
    sys.stdout.write(ref.stdout)
    if ref.returncode:
        print("FAIL the reference does not pass its own checks")
        return 1
    with tempfile.TemporaryDirectory() as tmp:
        cases = os.path.join(tmp, "cases.txt")
        made = subprocess.run([sys.executable, reference, "--cases", str(args.cases), "--seed", str(args.seed), "--out", cases])
        if made.returncode:
            print("FAIL the cases could not be made")
            return 1
        env = dict(os.environ, PTX_FDIV64_CASES=cases)
        run = subprocess.run([os.path.abspath(args.features_test)], env=env, cwd=os.path.join(HERE, "data"), capture_output=True, text=True)
    lines = [l for l in run.stdout.splitlines() if "f64" in l and ("exact result" in l or l.startswith("# "))]
    print("\n".join(lines))
    bad = [l for l in run.stdout.splitlines() if l.startswith("not ok") and "f64" in l]
    exact = [l for l in run.stdout.splitlines() if l.startswith("ok") and "is the exact result for every case of the file" in l]
    if bad or len(exact) != 12:
        print("FAIL %d operation/mode checks passed of 12; failing: %s" % (len(exact), "; ".join(bad[:5])))
        return 1
    print("nvptx_fdiv64_test: PASS (%d random cases for each of 12 operation and mode pairs)" % args.cases)
    return 0


if __name__ == "__main__":
    sys.exit(main())
