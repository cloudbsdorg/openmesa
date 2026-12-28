#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""Random valid programs against the compiler: no access may be built for a
memory it does not reach.

usage: nvptx_fuzz_test.py NVPTX_COMPILE [PTX_LIVE_TEST]

tests/fuzz/gen.py makes programs with tables, a by-value parameter, shared and
local objects, frames, calls and branches, and an interpreter with a numeric
address for every space says which memory each access reaches.  The final code
of the compiler says which memory each access was built for.  A program is
refused, or built right, or counted as a silent wrong build, which fails the
test.  A second way to the same answer: ptx_live_test says which registers
are dead at each label, the interpreter overwrites them there with rubbish, and
the memories the accesses reach must stay the same.  The seeds are fixed, and the run stops at the time limit: a number of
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
    """The byte model of the interpreter: its own load, not the raw helper.

    The load of 1, 2, 4 and 8 bytes reads the bytes that were written; a store
    of one byte over a value of eight bytes changes that byte only; a load of a
    range that was written only in part reads the bytes that were written and
    zero for the others; a load of nothing is the default of the register."""
    m = G.Machine(Empty(), 0, 0, 0, {})
    base = G.BASE[G.GLOBAL] + 0x1000
    ok = True

    def load(bits, addr, d):
        m.load("ld.global.b%d" % bits, d, (("[]", str(addr), 0),))
        return m.v[d]

    m.put(base, 0x11111111, 4)
    m.put(base + 4, 0x22222222, 4)
    m.put(base + 8, 0x33333333, 4)
    m.put(base + 12, 0x44444444, 4)
    ok = ok and load(64, base, "%rd1") == 0x2222222211111111
    ok = ok and load(32, base, "%r1") == 0x11111111
    ok = ok and load(16, base, "%r1") == 0x1111
    ok = ok and load(8, base, "%r1") == 0x11
    ok = ok and load(64, base + 8, "%rd1") == 0x4444444433333333
    ok = ok and load(32, base + 8, "%r1") == 0x33333333
    # a store of one byte over a value of eight bytes changes that byte only
    m.put(base + 1, 0x99, 1)
    ok = ok and load(64, base, "%rd1") == 0x2222222211119911
    ok = ok and load(8, base + 1, "%r1") == 0x99
    ok = ok and load(16, base, "%r1") == 0x9911
    # a range written only in part: the bytes that were written, zero for the others
    m.put(base + 16, 0x5566, 2)
    ok = ok and load(64, base + 16, "%rd1") == 0x5566
    ok = ok and load(32, base + 16, "%r1") == 0x5566
    ok = ok and load(8, base + 16, "%r1") == 0x66
    # a load of nothing is the default of the register
    ok = ok and load(32, base + 32, "%r1") == 7
    try:
        load(64, base + 32, "%rd1")
        ok = False
    except G.Bad:
        pass
    print(("ok" if ok else "not ok") + " - the byte model of the interpreter is one byte per address")
    return ok


def interpret(g, dead):
    """The memories each marker reaches over the runs of the model."""
    seen = collections.defaultdict(set)
    for c in range(8):
        for i in (0, 4, 12):
            G.run(g, c, i, 8, seen, dead)
    return seen


NOT_ANALYSED = "# not-analysed"
ANALYSED_HEADER = re.compile(r"# analysed (\d+) labels$", re.ASCII)


class HelperFailed(Exception):
    """The helper that names the dead registers stopped with an error."""


def dead_registers(live, text):
    """The registers that are dead at each label of the kernel: a label to its
    registers, or None for a function the helper did not analyse.  A helper
    that fails is an error and never "nothing found"."""
    r = subprocess.run([live, "-"], input=text.encode(), capture_output=True, timeout=120)
    if r.returncode:
        raise HelperFailed(r.stderr.decode(errors="replace").strip()[:200] or "rc=%d" % r.returncode)
    lines = [line for line in r.stdout.decode().splitlines() if line]
    if lines == [NOT_ANALYSED]:
        return None
    head = ANALYSED_HEADER.match(lines[0]) if lines else None
    if not head or int(head.group(1)) != len(lines) - 1:
        raise HelperFailed("the helper ended well and did not say how many labels it analysed (%d lines)"
                           % len(lines))
    return {line.split()[0]: line.split()[1:] for line in lines[1:]}


def dead_changes_a_read(g, dead, seen):
    """Whether rubbish in the dead registers changes what the model reaches."""
    if not dead:
        return False
    try:
        return interpret(g, dead) != seen
    except (G.Bad, KeyError, TypeError):
        return True


def one(nc, env, seed, size, flavours, tally, live=None):
    g = G.Gen(random.Random(seed), flavours)
    g = g.build_copy() if "copy" in flavours else g.build(size)
    try:
        seen = interpret(g, None)
    except (G.Bad, KeyError, TypeError):
        tally["not valid"] += 1
        return None
    if live:
        try:
            dead = dead_registers(live, G.text(g))
        except HelperFailed as e:
            tally["helper failed"] += 1
            return (seed, size, "the helper of the dead registers failed: %s" % e)
        if dead is None:
            tally["not analysed"] += 1
        else:
            tally["analysed"] += 1
        if dead and dead_changes_a_read(g, dead, seen):
            tally["dead register read"] += 1
            return (seed, size, "rubbish in a register the analysis calls dead changes what the model reaches")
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
    live = sys.argv[2] if len(sys.argv) > 2 else None
    env = dict(os.environ, NAK_DEBUG="print")
    tally = collections.Counter()
    bad, started, skipped = [], time.time(), 0
    model = model_test()
    for first, count, size, flavours in RUNS:
        for seed in range(first, first + count):
            if time.time() - started > LIMIT_SECONDS:
                skipped += 1
                continue
            res = one(nc, env, seed, size, flavours, tally, live)
            if res:
                bad.append(res)
    print("programs: %s, not run for the time limit: %d" % (dict(tally), skipped))
    for seed, size, what in bad[:10]:
        print("not ok - seed %d size %d: %s" % (seed, size, what))
    ok = model and not bad and tally["built"] > 0 and (not live or tally["analysed"] > 0)
    print(("ok" if ok else "not ok") + " - no access of %d built programs reads a memory it was not built for"
          % tally["built"])
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
