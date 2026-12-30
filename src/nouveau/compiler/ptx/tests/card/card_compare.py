#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""Compare what the card gave with what the host expects, program by program.

A program is NOT RUN when the runner says so (the module did not load, the launch was refused, the
synchronisation failed) or when the kernel left every word of its output as the runner poisoned it: it never counts
as right.  A program that wrote some of its words is PARTLY RUN and fails.  A program that ran is
PASS when every word is within its comparison and FAIL otherwise, and each failing word is named: program, element,
word, the input words, the expected bits and the received bits.  Approximate instructions are compared to the bound
of the manual, not for equality; "meas:" words are measured and never fail.

usage: card_compare.py DIR [--max-lines N] [--json FILE] [NAME...]
exit status: 0 every program passed, 1 a program failed or ran in part, 3 none failed and some did not run or are not for
this target, 2 an unknown program name or a wrong command line
"""
import argparse
import json
import math
import os
import struct
import sys

import card_f8 as f8
import card_fmt as fmt

MIN_NORMAL = 0x00800000
LG2_BOUND = 2.0 ** -22
# rsqrt.approx: 2^-22.9 relative, the bound quoted from the ISA in tests/features/exp_log.c.  The bounds of sqrt, sin and cos .approx are NOT
# asserted: the tree keeps no text of the ISA to read them from, so those rows only measure (Track #3063).
RSQRT_BOUND = 2.0 ** -22.9


def words_of(path):
    with open(path, "rb") as f:
        data = f.read()
    return list(struct.unpack("<%dI" % (len(data) // 4), data))


def read_spec(path):
    spec = {}
    with open(path) as f:
        for line in f:
            key, _, value = line.rstrip("\n").partition(" ")
            spec[key] = value
    return spec


def nan32(bits):
    return fmt.is_nan(bits, fmt.F32)


def same_bits(got, exp, row, kind):
    return got == exp or (nan32(got) and nan32(exp))


def same_int(got, exp, row, kind):
    return got == exp


def same_half2(got, exp, row, kind):
    f = fmt.BF16 if kind.endswith("bf16") else fmt.F16
    return all(g == e or (fmt.is_nan(g, f) and fmt.is_nan(e, f))
               for g, e in (((got >> 16) & 0xffff, (exp >> 16) & 0xffff), (got & 0xffff, exp & 0xffff)))


def same_f8x2(got, exp, row, kind):
    """The two lanes of cvt to e4m3x2, e5m2x2 or e2m1x2: equal, or both a NaN of the format (any of them)."""
    name = kind.split(":")[1]
    lane = f8.FORMATS[name][3]
    mask = (1 << lane) - 1
    return all(g == e or (f8.is_nan_code(g, name) and f8.is_nan_code(e, name))
               for g, e in (((got >> lane) & mask, (exp >> lane) & mask), (got & mask, exp & mask))) and got >> (2 * lane) == 0


def within_ulps(got, exp, limit):
    if nan32(got) or nan32(exp):
        return nan32(got) and nan32(exp)
    return fmt.ulp_distance(got, exp) <= limit and (got >> 31 == exp >> 31 or got & 0x7fffffff == 0 == exp & 0x7fffffff)


def same_ulp(got, exp, row, kind):
    limit = int(kind.split(":")[1])
    if kind.startswith("ulpf"):
        # exp is the result of the instruction without the flush: the unit may flush a result near the smallest normal
        if got & 0x7fffffff == 0 and (exp & 0x7fffffff) <= MIN_NORMAL + limit:
            return True
    return within_ulps(got, exp, limit)


def log2_bound(got, exp, row, kind):
    x = row[int(kind.split(":")[1])]
    if kind.startswith("lg2f"):
        x = fmt.flush(x)
    if nan32(got) or nan32(exp) or (exp & 0x7fffffff) >= 0x7f800000 or exp & 0x7fffffff == 0 and False:
        return same_bits(got, exp, row, kind)
    xv = fmt.host_float(x)
    want = math.log2(xv)
    gv = fmt.host_float(got)
    if (got & 0x7fffffff) >= 0x7f800000:
        return False
    err = abs(gv - want)
    return err <= LG2_BOUND if 0.5 < xv < 2.0 else err <= abs(want) * LG2_BOUND


def approx_bound(got, exp, row, kind):
    """rsqrt.approx against the bound quoted from the ISA (kind "rsqa:K": the input is word K of the row)."""
    k = int(kind.split(":")[1])
    xv = fmt.host_float(row[k])
    gv = fmt.host_float(got)
    if nan32(exp) or math.isinf(xv) or xv == 0 or (exp & 0x7fffffff) >= 0x7f800000:
        # NaN, infinities and zeros are the ISA's own: equal to the bit (any NaN against any NaN)
        return same_bits(got, exp, row, kind)
    if not math.isfinite(gv):
        return False
    want = 1.0 / math.sqrt(xv) if xv > 0 else None
    return want is None and nan32(got) or want is not None and abs(gv - want) <= abs(want) * RSQRT_BOUND


COMPARES = {"int": same_int, "bits": same_bits, "half2": same_half2, "f8x2": same_f8x2, "ulp": same_ulp, "ulpf": same_ulp,
            "lg2": log2_bound, "lg2f": log2_bound, "rsqa": approx_bound}


def word_ok(got, exp, row, kind):
    if kind.startswith("meas:"):
        return True
    return COMPARES[kind.split(":")[0]](got, exp, row, kind)


MEASURES = {
    "rsqrt": lambda x, y: 1.0 / math.sqrt(x) if x > 0 else None,
    "rcp": lambda x, y: 1.0 / x if x != 0 else None,
    "ex2": lambda x, y: 2.0 ** y if -125 < y < 125 else None,
    "lg2": lambda x, y: math.log2(x) if x > 0 and abs(x - 1.0) > 1e-3 else None,
    # Track #3063: measured, not asserted (the bounds of the ISA for these are not verified); sin and cos in absolute error
    "sqrt": lambda x, y: math.sqrt(x) if x > 0 else None,
    "sin": lambda x, y: math.sin(x) if math.isfinite(x) else None,
    "cos": lambda x, y: math.cos(x) if math.isfinite(x) else None,
}
ABSOLUTE = ("sin", "cos")


def measure(kind, got, row, acc):
    """The relative error of the unit for one input, kept as the largest in each direction."""
    _, label, k = kind.split(":")
    x = fmt.host_float(row[int(k)])
    want = MEASURES[label](x, fmt.host_float(row[1]) if len(row) > 1 else 0.0)
    gv = fmt.host_float(got)
    if want is None or not math.isfinite(gv) or (want == 0 and label not in ABSOLUTE):
        return
    rel = gv - want if label in ABSOLUTE else (gv - want) / want
    hi, lo, count = acc.setdefault(label, [0.0, 0.0, 0])
    acc[label] = [max(hi, rel), min(lo, rel), count + 1]


def hex_words(ws):
    return " ".join("%08x" % w for w in ws)


def compare_words(prog, max_lines, out):
    """Compare every output word and the scratch words of a program that ran; returns the number of words that fail."""
    name, ow, kinds = prog["name"], prog["ow"], prog["kinds"]
    bad = 0
    for i in range(prog["n"] * ow):
        row, w = prog["rows"][i // ow], i % ow
        if kinds[w].startswith("meas:"):
            measure(kinds[w], prog["got"][i], row, prog["acc"])
        if prog["got"][i] == prog["poison"][i] and prog["exp"][i] != prog["poison"][i]:
            state = "not written"
        elif word_ok(prog["got"][i], prog["exp"][i], row, kinds[w]):
            continue
        else:
            state = "wrong"
        bad += 1
        if bad <= max_lines:
            print("  %s element %d word %d (%s): input %s expected %08x received %08x [%s]"
                  % (name, i // ow, w, kinds[w], hex_words(row), prog["exp"][i], prog["got"][i], state), file=out)
    base = prog["n"] * ow
    for j in range(prog["sw"]):
        if prog["got"][base + j] != prog["exp"][base + j]:
            bad += 1
            print("  %s scratch word %d: expected %08x received %08x"
                  % (name, j, prog["exp"][base + j], prog["got"][base + j]), file=out)
    return bad


def compare_program(d, name, max_lines, out):
    spec = read_spec(os.path.join(d, name + ".spec"))
    n, iw, ow, sw = int(spec["n"]), int(spec["in_words"]), int(spec["out_words"]), int(spec["scratch_words"])
    result = {"program": name, "n": n, "state": "NOT RUN", "failed_words": 0, "reason": ""}
    status_path = os.path.join(d, name + ".status")
    status = open(status_path).read().strip() if os.path.exists(status_path) else "notrun no status: the runner did not get to it"
    if status.startswith("skip"):
        result["state"] = "NOT FOR TARGET"
        result["reason"] = status.partition(" ")[2]
        return result
    if not status.startswith("ran"):
        result["reason"] = status.partition(" ")[2] or status
        return result
    ins, exp, got, poison = (words_of(os.path.join(d, name + s)) for s in (".in", ".exp", ".got", ".poison"))
    untouched = sum(1 for i in range(n * ow) if got[i] == poison[i])
    if untouched == n * ow and not (sw and got[n * ow:] != ins[n * iw:]):
        result["reason"] = "the kernel wrote none of its %d output words (they are as the runner poisoned them)" % (n * ow)
        return result
    prog = {"name": name, "n": n, "ow": ow, "sw": sw, "kinds": spec["cmp"].split(","), "acc": {},
            "rows": [ins[i * iw:(i + 1) * iw] for i in range(n)], "got": got, "exp": exp, "poison": poison}
    bad = compare_words(prog, max_lines, out)
    result.update(failed_words=bad, measured=prog["acc"], untouched=untouched)
    result["state"] = "PASS" if not bad else ("PARTLY RUN" if untouched else "FAIL")
    return result


def report_measures(results, path):
    lines = []
    for r in results:
        for label, (hi, lo, count) in sorted(r.get("measured", {}).items()):
            lines.append("%s %s: largest error above %+.4g (2^%.2f), below %+.4g (2^%.2f), over %d inputs"
                         % (r["program"], label, hi, math.log2(abs(hi)) if hi else float("-inf"), lo,
                            math.log2(abs(lo)) if lo else float("-inf"), count))
    if path:
        with open(path, "w") as f:
            f.write("\n".join(lines) + "\n" if lines else "no measured program in this comparison\n")
    return lines


STATES = ("PASS", "FAIL", "PARTLY RUN", "NOT RUN", "NOT FOR TARGET")


def program_names(args):
    listing = os.path.join(args.dir, "programs.txt")
    if args.names or not os.path.exists(listing):
        return args.names
    return [ln.strip() for ln in open(listing) if ln.strip()]


def summarize(results):
    """The summary line and the counts of the states; the exit status the counts ask for: 0 only when every selected
    program passed, 1 for a failure or a partial run, 3 when none failed and some did not run or are not for this
    target, 1 too when nothing could be compared at all."""
    count = {s: sum(1 for r in results if r["state"] == s) for s in STATES}
    print("SUMMARY: %d passed, %d failed, %d ran in part, %d NOT RUN, %d not for this target (of %d programs)"
          % (count["PASS"], count["FAIL"], count["PARTLY RUN"], count["NOT RUN"], count["NOT FOR TARGET"], len(results)))
    if count["FAIL"] or count["PARTLY RUN"]:
        return count, 1
    if count["NOT RUN"] or count["NOT FOR TARGET"]:
        return count, 3
    if not count["PASS"]:
        print("card_compare: nothing was compared: no program was selected")
        return count, 1
    return count, 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("dir")
    ap.add_argument("names", nargs="*")
    ap.add_argument("--max-lines", type=int, default=8)
    ap.add_argument("--json")
    args = ap.parse_args(argv[1:])
    names = program_names(args)
    if not names:
        print("card_compare: no programs in %s" % args.dir)
        return 1
    known = os.path.join(args.dir, "programs.txt")
    listed = [ln.strip() for ln in open(known) if ln.strip()] if os.path.exists(known) else []
    unknown = [n for n in names if not os.path.exists(os.path.join(args.dir, n + ".spec"))]
    if unknown:
        print("card_compare: unknown program name%s: %s (the programs of %s are: %s)"
              % ("s" if len(unknown) > 1 else "", ", ".join(unknown), args.dir, " ".join(listed) or "none"), file=sys.stderr)
        return 2
    results = [compare_program(args.dir, n, args.max_lines, sys.stdout) for n in names]
    for r in results:
        print("%-14s %-16s %s" % (r["state"], r["program"], r["reason"] or ("%d words wrong" % r["failed_words"] if r["failed_words"] else "")))
    for line in report_measures(results, os.path.join(args.dir, "unit_error.txt")):
        print("measured", line)
    count, status = summarize(results)
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"schema": 1, "results": results, "summary": count}, f, indent=1)
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv))
