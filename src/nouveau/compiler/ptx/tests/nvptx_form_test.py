#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""
nvptx_form_test.py - the forms that promise a rounding, against the exact reference (CloudBSD fork, Track #3063).

Makes the cases with form_reference.py, runs ptx_features_test on them (PTX_FORM_CASES, the group formcheck) and prints the table:
for each family of forms, how many forms the compiler accepts, how many it refuses, the cases run and the wrong ones.  Fails when any
accepted form gives a wrong result.

usage: nvptx_form_test.py PTX_FEATURES_TEST [--cases N] [--seed S] [--table FILE]
"""
import argparse
import collections
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def family(form_id):
    m = re.match(r"(add|sub|mul|fma|mad)\.(?:[a-z]+\.)*(f16|f32|f64)$", form_id)
    if m:
        return "%s.%s" % (m.group(1), m.group(2))
    m = re.match(r"cvt\.(?:[a-z]+\.)*(f16|f32|f64|[su]\d+)\.(f16|f32|f64|[su]\d+)$", form_id)
    kind = lambda t: "float" if t[0] == "f" else "int"
    return "cvt %s from %s" % (kind(m.group(1)), kind(m.group(2))) if m else form_id


def count_form_cases(path):
    """{form id: number of C lines}, with every F line present (a form with no case counts 0)."""
    counts = {}
    for line in open(path):
        fields = line.rstrip("\n").split("\t")
        if fields[0] == "F" and len(fields) == 7:
            counts.setdefault(fields[1], 0)
        elif fields[0] == "C" and len(fields) == 6:
            counts[fields[1]] = counts.get(fields[1], 0) + 1
    return counts


def form_problems(reports, wanted):
    """The reports of the run (a list of (form id, cases), in the order they came) against the forms of the file: exactly one report for
    every form, none twice, none that the file does not hold, and every case counted."""
    problems = []
    seen = {}
    for form_id, cases in reports:
        if form_id in seen:
            problems.append("%s is reported twice" % form_id)
        seen[form_id] = cases
    if not wanted:
        problems.append("the cases file holds no form")
    for form_id, count in sorted(wanted.items()):
        if form_id not in seen:
            problems.append("%s is not reported" % form_id)
        elif seen[form_id] != count:
            problems.append("%s ran %d cases of %d" % (form_id, seen[form_id], count))
    problems += ["%s is reported and not in the file" % f for f in sorted(set(seen) - set(wanted))]
    return problems


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("features_test")
    ap.add_argument("--cases", type=int, default=2000)
    ap.add_argument("--seed", type=int, default=3063)
    ap.add_argument("--table", default="")
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        cases = os.path.join(tmp, "cases.txt")
        made = subprocess.run([sys.executable, os.path.join(HERE, "form_reference.py"), "--cases", str(args.cases), "--seed",
                               str(args.seed), "--out", cases])
        if made.returncode:
            print("FAIL the cases could not be made")
            return 1
        wanted = count_form_cases(cases)
        run = subprocess.run([os.path.abspath(args.features_test)], env=dict(os.environ, PTX_FORM_CASES=cases), cwd=os.path.join(HERE, "data"),
                             capture_output=True, text=True)
    reports = []
    rows = collections.OrderedDict()
    wrong_forms = []
    for line in run.stdout.splitlines():
        m = re.match(r"# FORM (\S+) (accepted|refused) cases (\d+) wrong (\d+)", line)
        if not m:
            continue
        reports.append((m.group(1), int(m.group(3))))
        fam = family(m.group(1))
        r = rows.setdefault(fam, {"accepted": 0, "refused": 0, "cases": 0, "wrong": 0})
        r[m.group(2)] += 1
        if m.group(2) == "accepted":
            r["cases"] += int(m.group(3))
            r["wrong"] += int(m.group(4))
            if int(m.group(4)):
                wrong_forms.append(m.group(1))
    text = "%-28s %9s %8s %10s %7s\n" % ("family", "accepted", "refused", "cases", "wrong")
    for fam, r in rows.items():
        text += "%-28s %9d %8d %10d %7d\n" % (fam, r["accepted"], r["refused"], r["cases"], r["wrong"])
    print(text)
    if args.table:
        open(args.table, "w").write(text)
    if run.returncode:
        print("FAIL the features program exits with status %d" % run.returncode)
        return 1
    problems = form_problems(reports, wanted)
    if problems:
        print("FAIL the forms of the run are not the forms of the file: %s" % "; ".join(problems[:5]))
        return 1
    if wrong_forms or not rows:
        print("FAIL wrong forms: %s" % ", ".join(wrong_forms[:10]))
        return 1
    print("nvptx_form_test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
