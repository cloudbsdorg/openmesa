#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""Random valid programs against the compiler: no access may be built for a
memory it does not reach.

usage: nvptx_fuzz_test.py NVPTX_COMPILE

tests/fuzz/gen.py makes programs with tables, a by-value parameter, shared and
local objects, frames, calls and branches, and an interpreter with a numeric
address for every space says which memory each access reaches.  The final code
of the compiler says which memory each access was built for.  A program is
refused, or built right, or counted as a silent wrong build, which fails the
test.  The seeds are fixed, and the run stops at the time limit: a number of
programs that were not run is reported and is not a failure.
"""
import collections
import importlib.util
import os
import random
import re
import subprocess
import sys
import time

spec = importlib.util.spec_from_file_location(
    "gen", os.path.join(os.path.dirname(os.path.abspath(__file__)), "fuzz", "gen.py"))
G = importlib.util.module_from_spec(spec)
spec.loader.exec_module(G)

LIMIT_SECONDS = 150
ALL = ["loaded", "sh", "tab", "par", "loc", "argsh"]
# (first seed, count, size of a program, the kinds of pointer): small programs find
# the simplest holes, large ones the joins and the calls, and the programs with
# fewer kinds of pointer are built more often
RUNS = ((1000, 200, 14, ALL), (5000, 150, 24, ALL), (9000, 60, 40, ALL),
        (2000, 150, 18, ["loaded", "sh"]), (3000, 150, 18, ["loaded", "tab", "par"]),
        (4000, 150, 18, ["loaded", "loc", "argsh"]), (7000, 60, 0, G.COPY))


class Empty:
    """A program with nothing in it: the memory of the model is enough."""
    lines = []
    funcs = []


def model_test():
    """The memory of the model is one byte per address: a load is built from the bytes.

    Four stores of four bytes and a load of eight bytes read the two first
    stores; a store of one byte over a value of eight bytes changes that byte
    only."""
    m = G.Machine(Empty(), 0, 0, 0, {})
    m.put(0x1000, 0x11111111, 4)
    m.put(0x1004, 0x22222222, 4)
    m.put(0x1008, 0x33333333, 4)
    m.put(0x100c, 0x44444444, 4)
    ok = m.value(0x1000, 8) == 0x2222222211111111
    m.put(0x1001, 0x99, 1)
    ok = ok and m.value(0x1000, 8) == 0x2222222211119911
    print(("ok" if ok else "not ok") + " - the memory of the model is one byte per address")
    return ok


def one(nc, env, seed, size, flavours, tally):
    g = G.Gen(random.Random(seed), flavours)
    g = g.build_copy() if "copy" in flavours else g.build(size)
    seen = collections.defaultdict(set)
    try:
        for c in range(8):
            for i in (0, 4, 12):
                G.run(g, c, i, 8, seen)
    except (G.Bad, KeyError, TypeError):
        tally["not valid"] += 1
        return None
    r = subprocess.run([nc, "--sm", "80"], input=G.text(g).encode(), capture_output=True,
                       env=env, timeout=120)
    err = r.stderr.decode(errors="replace")
    if r.returncode == 1 and "compile:" in err:
        tally["refused"] += 1
        return None
    if r.returncode:
        tally["crash"] += 1
        return (seed, size, "the compiler stopped with rc=%d" % r.returncode)
    tally["built"] += 1
    em = G.emitted(err)
    wrong = [(k, g.meta[k], sorted(s), sorted(em[k])) for k, s in sorted(seen.items())
             if k in em and (len(em[k]) > 1 or s - em[k])]
    if wrong:
        return (seed, size, "marker %d (%s) reaches %s, built for %s" % (
            wrong[0][0], wrong[0][1], "+".join(wrong[0][2]), "+".join(wrong[0][3])))
    return None


def main():
    nc = sys.argv[1]
    env = dict(os.environ, NAK_DEBUG="print")
    tally = collections.Counter()
    bad, started, skipped = [], time.time(), 0
    model = model_test()
    for first, count, size, flavours in RUNS:
        for seed in range(first, first + count):
            if time.time() - started > LIMIT_SECONDS:
                skipped += 1
                continue
            res = one(nc, env, seed, size, flavours, tally)
            if res:
                bad.append(res)
    print("programs: %s, not run for the time limit: %d" % (dict(tally), skipped))
    for seed, size, what in bad[:10]:
        print("not ok - seed %d size %d: %s" % (seed, size, what))
    ok = model and not bad and tally["built"] > 0
    print(("ok" if ok else "not ok") + " - no access of %d built programs reads a memory it was not built for"
          % tally["built"])
    sys.exit(0 if ok else 1)


main()
