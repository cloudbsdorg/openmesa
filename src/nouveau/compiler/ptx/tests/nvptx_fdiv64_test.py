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
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


# The three models of the approximation each case is run with (div64.c, file_deltas).
MODELS = 3
PAIRS = 12


def window_half():
    """The half range of the window of the short path, from the line of ptx_nir.h that defines it (the cases of the edges follow it)."""
    with open(os.path.join(HERE, "..", "ptx_nir.h")) as f:
        m = re.search(r"#define PTX_F64_WINDOW_HALF_RANGE (\d+)", f.read())
    return int(m.group(1))


def count_cases(path):
    """How many cases the file holds for each operation and mode: {"div.rn": n, ...}."""
    counts = {}
    for line in open(path):
        fields = line.split()
        if len(fields) == 5 and fields[0] in ("div", "rcp", "sqrt") and fields[1] in ("rn", "rz", "rm", "rp"):
            key = "%s.%s" % (fields[0], fields[1])
            counts[key] = counts.get(key, 0) + 1
    return counts


def tally_problems(output, expected):
    """What is wrong with the tallies "# op.mode.f64: N cases (...), W wrong": a missing pair, a count that is not the cases of the file
    times the models, a wrong result, and a file with no case for a pair."""
    seen = {}
    for m in re.finditer(r"^# (\w+\.\w+)\.f64: (\d+) cases \(with three models of the approximation\), (\d+) wrong(?:;.*)?$", output, re.M):
        seen[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    problems = []
    if len(expected) != PAIRS:
        problems.append("the cases file has cases for %d of %d operation/mode pairs" % (len(expected), PAIRS))
    for key, count in sorted(expected.items()):
        if key not in seen:
            problems.append("%s has no tally" % key)
        elif seen[key][0] != count * MODELS or seen[key][1] != 0:
            problems.append("%s ran %d cases, %d wrong, the file holds %d" % (key, seen[key][0], seen[key][1], count))
    return problems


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
        made = subprocess.run([sys.executable, reference, "--cases", str(args.cases), "--seed", str(args.seed), "--out", cases, "--window-half", str(window_half())])
        if made.returncode:
            print("FAIL the cases could not be made")
            return 1
        expected = count_cases(cases)
        env = dict(os.environ, PTX_FDIV64_CASES=cases)
        run = subprocess.run([os.path.abspath(args.features_test)], env=env, cwd=os.path.join(HERE, "data"), capture_output=True, text=True)
    lines = [l for l in run.stdout.splitlines() if "f64" in l and ("exact result" in l or l.startswith("# "))]
    print("\n".join(lines))
    bad = [l for l in run.stdout.splitlines() if l.startswith("not ok") and "f64" in l]
    exact = [l for l in run.stdout.splitlines() if l.startswith("ok") and "is the exact result for every case of the file" in l]
    if run.returncode:
        print("FAIL the features program exits with status %d" % run.returncode)
        return 1
    if bad or len(exact) != 12:
        print("FAIL %d operation/mode checks passed of 12; failing: %s" % (len(exact), "; ".join(bad[:5])))
        return 1
    problems = tally_problems(run.stdout, expected)
    if problems:
        print("FAIL the tallies of the run are not the cases of the file: %s" % "; ".join(problems[:5]))
        return 1
    print("nvptx_fdiv64_test: PASS (%d random cases for each of 12 operation and mode pairs)" % args.cases)
    return 0


if __name__ == "__main__":
    sys.exit(main())
