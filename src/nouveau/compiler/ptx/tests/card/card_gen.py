#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""Make the card programs: for each program NAME in OUTDIR, NAME.ptx, NAME.img (nvptx-compile), NAME.in (the
inputs, then the scratch area), NAME.exp (the expected outputs, then the scratch area) and NAME.spec, and
programs.txt that lists them.  The expectations are made here, on the host, by the references of card_fmt.py and
the card_progs_*.py files: the card is never asked what the right answer is.

usage: card_gen.py OUTDIR NVPTX_COMPILE [--sm N] [--seed N] [NAME...]
"""
import argparse
import os
import random
import struct
import subprocess
import sys

import card_prog
import card_progs_int
import card_progs_float
import card_progs_mem
import card_progs_params

MODULES = (card_progs_int, card_progs_float, card_progs_mem, card_progs_params)
SEED = 20261228


def all_programs():
    return [make() for mod in MODULES for make in mod.PROGRAMS]


def write_words(path, words):
    with open(path, "wb") as f:
        f.write(struct.pack("<%dI" % len(words), *words))


def expected(p, rows):
    outs = p.ref_all(rows) if p.ref_all else [p.ref(r) for r in rows]
    flat = [w & card_prog.MASK32 for row in outs for w in row]
    return flat + (p.ref_scratch(rows) if p.ref_scratch else list(p.scratch))


def compile_ptx(compiler, text, sm):
    r = subprocess.run([compiler, "--sm", str(sm)], input=text.encode(), capture_output=True, timeout=300)
    if r.returncode != 0:
        return None, r.stderr.decode(errors="replace").strip().splitlines()[:1]
    return r.stdout, None


def spec_text(p, sm, compiled):
    out = [("name", p.name), ("entry", "k"), ("n", p.n), ("block", card_prog.BLOCK), ("in_words", p.in_words),
           ("out_words", p.out_words), ("scratch_words", len(p.scratch)), ("sm", sm), ("needs_sm", p.needs_sm),
           ("compiled", "yes" if compiled[0] else "no"), ("cmp", ",".join(p.cmp)), ("note", p.note or "-")]
    if not compiled[0]:
        out.append(("compile_error", compiled[1][0] if compiled[1] else "-"))
    return "".join("%s %s\n" % kv for kv in out)


def make_one(p, outdir, compiler, sm, seed):
    rng = random.Random(seed ^ hash_name(p.name))
    rows = p.make_inputs(rng, p.n)
    assert len(rows) == p.n and all(len(r) == p.in_words for r in rows), p.name
    text = card_prog.ptx_text(p, sm)
    with open(os.path.join(outdir, p.name + ".ptx"), "w") as f:
        f.write(text)
    if p.needs_sm > sm:
        img, err = None, ["not for this target: needs sm_%d" % p.needs_sm]
    else:
        img, err = compile_ptx(compiler, text, sm)
    if img:
        with open(os.path.join(outdir, p.name + ".img"), "wb") as f:
            f.write(img)
    write_words(os.path.join(outdir, p.name + ".in"), [w for r in rows for w in r] + list(p.scratch))
    exp = expected(p, rows)
    write_words(os.path.join(outdir, p.name + ".exp"), exp)
    write_words(os.path.join(outdir, p.name + ".poison"), poison_words(exp[:p.n * p.out_words]))
    with open(os.path.join(outdir, p.name + ".spec"), "w") as f:
        f.write(spec_text(p, sm, (img, err)))
    return img is not None or p.needs_sm > sm, err


def poison_words(exp):
    """What the runner puts in the output before the launch: a pattern that is never the expected word."""
    out = []
    for i, e in enumerate(exp):
        w = (0xa5a5a5a5 ^ (i * 0x9e3779b1)) & card_prog.MASK32
        out.append(w ^ 1 if w == e else w)
    return out


def hash_name(name):
    h = 0
    for ch in name:
        h = (h * 131 + ord(ch)) & 0xffffffff
    return h


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("outdir")
    ap.add_argument("compiler")
    ap.add_argument("names", nargs="*")
    ap.add_argument("--sm", type=int, default=card_prog.CARD_SM)
    ap.add_argument("--seed", type=int, default=SEED)
    args = ap.parse_args(argv[1:])
    known = [p.name for p in all_programs()]
    unknown = [n for n in args.names if n not in known]
    if unknown:
        print("card_gen: unknown program name%s: %s (the programs are: %s)"
              % ("s" if len(unknown) > 1 else "", ", ".join(unknown), " ".join(known)), file=sys.stderr)
        return 2
    os.makedirs(args.outdir, exist_ok=True)
    made, refused = [], 0
    for p in all_programs():
        if args.names and p.name not in args.names:
            continue
        ok, err = make_one(p, args.outdir, args.compiler, args.sm, args.seed)
        made.append(p.name)
        if not ok:
            refused += 1
            print("compile refused: %s: %s" % (p.name, err[0] if err else "?"))
    if not made:
        print("card_gen: no program selected", file=sys.stderr)
        return 2
    with open(os.path.join(args.outdir, "programs.txt"), "w") as f:
        f.write("".join(n + "\n" for n in made))
    print("%d programs made in %s, %d refused by the compiler" % (len(made), args.outdir, refused))
    return 1 if refused else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
