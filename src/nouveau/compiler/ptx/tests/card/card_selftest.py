#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The test of the programs for the card, without a card.

 1. every program is made and the compiler builds all of them;
 2. the references agree with the arithmetic of the host (ctypes floats, the struct module) on random inputs;
 3. the comparison tells right from wrong from not run: an output equal to the expectation passes, one wrong word fails
    and is named, an output the kernel did not touch is NOT RUN, one touched in part ran in part;
 4. the runner against a libcuda that computes nothing (card_standin.c) says "ran", and the comparison has to say "NOT RUN"
    for every program and must not exit 0: a run that computes nothing never passes;
 5. a library that does not exist, and a program the compiler refused, are NOT RUN too.

usage: card_selftest.py NVPTX_COMPILE CARD_RUNNER STANDIN_LIBRARY
"""
import contextlib
import ctypes
import ctypes.util
import io
import os
import random
import resource
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import types

# Started as a file (the test of meson does), the directory of the script is first on the path: the card modules import.
import card_compare
import card_f8
import card_fmt
import card_fref as fr
import card_gen

HERE = os.path.dirname(os.path.abspath(__file__))
compiler, runner, standin = sys.argv[1:4]
ok = bad = 0


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


def c_float(x):
    return struct.unpack("<I", struct.pack("<f", ctypes.c_float(x).value))[0]


def finite_pairs(rng, count):
    out = []
    while len(out) < count:
        a, b = rng.getrandbits(32), rng.getrandbits(32)
        if (a >> 23 & 255) < 255 and (b >> 23 & 255) < 255:
            out.append((a, b))
    return out


def libm():
    lib = ctypes.CDLL(ctypes.util.find_library("m"))
    for name, nargs in (("fmaf", 3), ("fminf", 2), ("fmaxf", 2), ("exp2f", 1), ("log2f", 1)):
        fn = getattr(lib, name)
        fn.restype = ctypes.c_float
        fn.argtypes = [ctypes.c_float] * nargs
    return lib


def bits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def isnan(b):
    return (b & 0x7fffffff) > 0x7f800000


def same(got, want):
    return got == want or (isnan(got) and isnan(want))


# The special cases are written here as constants, from the rules of IEEE 754 and of the PTX ISA, not computed.
POS0, NEG0, ONE, TWO, INF, NINF, NAN = 0, 0x80000000, 0x3f800000, 0x40000000, 0x7f800000, 0xff800000, 0x7fc00000
SPECIAL_CASES = (
    ("fma", (INF, POS0, ONE), NAN), ("fma", (ONE, ONE, 0xbf800000), POS0), ("fma", (NEG0, ONE, NEG0), NEG0),
    ("fma", (NEG0, ONE, POS0), POS0), ("fma", (INF, ONE, NINF), NAN), ("fma", (NAN, ONE, ONE), NAN),
    ("fma", (ONE, INF, ONE), INF), ("fma", (0xbf800000, INF, ONE), NINF),
    ("min", (POS0, NEG0), NEG0), ("min", (NEG0, POS0), NEG0), ("max", (POS0, NEG0), POS0), ("max", (NEG0, POS0), POS0),
    ("min", (NAN, ONE), ONE), ("max", (ONE, NAN), ONE), ("min", (NAN, NAN), NAN), ("max", (NINF, ONE), ONE),
    ("min", (INF, ONE), ONE), ("min", (NEG0, NEG0), NEG0), ("max", (NEG0, NEG0), NEG0),
    ("rcp", (POS0,), INF), ("rcp", (NEG0,), NINF), ("rcp", (INF,), POS0), ("rcp", (NINF,), NEG0), ("rcp", (NAN,), NAN),
    ("ex2", (INF,), INF), ("ex2", (NINF,), POS0), ("ex2", (POS0,), ONE), ("ex2", (NEG0,), ONE), ("ex2", (NAN,), NAN),
    ("lg2", (POS0,), NINF), ("lg2", (NEG0,), NINF), ("lg2", (ONE,), POS0), ("lg2", (0xbf800000,), NAN),
    ("lg2", (INF,), INF), ("lg2", (NINF,), NAN), ("lg2", (NAN,), NAN),
    ("f16", (NEG0,), 0x8000), ("f16", (POS0,), 0), ("f16", (INF,), 0x7c00), ("f16", (NINF,), 0xfc00),
    ("f16", (0x477ff000,), 0x7c00), ("f16", (0x477fefff,), 0x7bff), ("f16", (0x33000000,), 0), ("f16", (0xb3000000,), 0x8000), ("f16", (0x33800000,), 1),
    ("bf16", (NEG0,), 0x8000), ("bf16", (INF,), 0x7f80), ("bf16", (0x3f808000,), 0x3f80), ("bf16", (0x3f818000,), 0x3f82),
    ("s32rn", (0x40200000,), 2), ("s32rn", (0xc0200000,), 0xfffffffe), ("s32rz", (0x40200000,), 2),
    ("s32rm", (0xc0200000,), 0xfffffffd), ("s32rp", (0x40200000,), 3), ("s32rz", (NAN,), 0),
    ("s32rz", (INF,), 0x7fffffff), ("s32rz", (NINF,), 0x80000000), ("s32rz", (0x4f000000,), 0x7fffffff),
    ("sqrt", (NEG0,), NEG0), ("sqrt", (NINF,), NAN), ("sqrt", (INF,), INF), ("sqrt", (0xbf800000,), NAN),
)


def run_special(ref, name, args):
    ops = {"fma": ref.fma, "min": lambda a, b: ref.minmax(a, b, False), "max": lambda a, b: ref.minmax(a, b, True),
           "rcp": ref.rcp, "ex2": ref.ex2_true, "lg2": ref.lg2_true, "sqrt": ref.sqrt,
           "f16": lambda a: ref.reround(a, card_fmt.F32, card_fmt.F16),
           "bf16": lambda a: ref.reround(a, card_fmt.F32, card_fmt.BF16)}
    for kind, rnd in (("rn", "rni"), ("rz", "rzi"), ("rm", "rmi"), ("rp", "rpi")):
        ops["s32" + kind] = (lambda r: lambda a: ref.to_s32_sat(ref.val(a), r))(rnd)
    return ops[name](*args)


def reference_problems(ref):
    """What is wrong with the references of ref (card_fref's functions): each against the libm of the host over random
    finite inputs, and against the constants of SPECIAL_CASES."""
    lib, rng, wrong = libm(), random.Random(11), []
    for name, args, want in SPECIAL_CASES:
        got = run_special(ref, name, args)
        if not same(got, want):
            wrong.append("%s%s: got %08x want %08x" % (name, tuple(hex(a) for a in args), got, want))
    for a, b in finite_pairs(rng, 3000):
        c = rng.getrandbits(32) & 0xff7fffff
        fa, fb, fc = (card_fmt.host_float(v) for v in (a, b, c))
        if (c >> 23 & 255) == 255:
            continue
        pairs = (("fma", ref.fma(a, b, c), bits(lib.fmaf(fa, fb, fc))),
                 ("min", ref.minmax(a, b, False), bits(lib.fminf(fa, fb))),
                 ("max", ref.minmax(a, b, True), bits(lib.fmaxf(fa, fb))))
        wrong += ["%s(%08x,%08x,%08x)" % (n, a, b, c) for n, got, want in pairs
                  if not same(got, want) and not (fa == 0 and fb == 0)]
        if fa != 0 and card_fmt.ulp_distance(ref.rcp(a), c_float(1.0 / fa)) > 0:
            wrong.append("rcp(%08x)" % a)
        if abs(fa) < 120 and card_fmt.ulp_distance(ref.ex2_true(a), bits(lib.exp2f(fa))) > 2:
            wrong.append("ex2(%08x)" % a)
        if fa > 0 and card_fmt.ulp_distance(ref.lg2_true(a), bits(lib.log2f(fa))) > 2 and abs(fa - 1) > 1e-3:
            wrong.append("lg2(%08x)" % a)
    return wrong


def test_f8_references(rng):
    e5m2 = [k for k in (rng.getrandbits(32) for _ in range(4000)) if (k >> 23 & 255) < 255 and abs(card_fmt.host_float(k)) < 57344]
    wrong = [k for k in e5m2 if card_f8.encode(k, "e5m2") !=
             card_fmt.encode(card_fmt.decode(k, card_fmt.F32), (5, 2), k == 0x80000000)]
    check(not wrong, "the rounding to e5m2 (the nearest code) is that of the rounding of card_fmt in the range", str(wrong[:3]))
    check(card_f8.encode(0x7f800000, "e5m2") == 0x7b and card_f8.encode(0xff800000, "e4m3") == 0xfe and
          card_f8.encode(0x7fc00000, "e2m1") == 0x7 and card_f8.encode(0x7fc00000, "e4m3") == 0x7f and
          card_f8.encode(0x43e80000, "e4m3") == 0x7e and card_f8.encode(0x3f000000, "e2m1") == 0x1,
          "the satfinite rules: infinity and NaN, MAX_NORM 448, the subnormal 0.5 of e2m1")


def test_references():
    rng = random.Random(7)
    bad_ops = []
    for a, b in finite_pairs(rng, 4000):
        x, y = card_fmt.host_float(a), card_fmt.host_float(b)
        want = {"add": c_float(x + y), "sub": c_float(x - y), "mul": c_float(x * y)}
        if y != 0:
            want["div"] = c_float(x / y)
        if x >= 0:
            want["sqrt"] = c_float(x ** 0.5)
        got = {"add": fr.add(a, b), "sub": fr.sub(a, b), "mul": fr.mul(a, b), "div": fr.div(a, b), "sqrt": fr.sqrt(a)}
        bad_ops += [k for k in want if want[k] != got[k] and not (want[k] & 0x7fffffff) > 0x7f800000]
    check(not bad_ops, "the references of add, sub, mul, div and sqrt are those of the host", str(bad_ops[:5]))
    half = [k for k in (rng.getrandbits(32) for _ in range(4000))
            if (k >> 23 & 255) < 255 and abs(card_fmt.host_float(k)) < 65000]
    wrong = [k for k in half if struct.pack("<e", card_fmt.host_float(k)) !=
             struct.pack("<H", card_fmt.encode(card_fmt.decode(k, card_fmt.F32), card_fmt.F16, k == 0x80000000))]
    check(not wrong, "the rounding to f16 is that of the struct module", str(wrong[:3]))
    test_f8_references(rng)
    problems = reference_problems(fr)
    check(not problems, "fma, min, max, rcp, ex2, lg2, the conversions and sqrt agree with the host and with the rules of the "
          "ISA for zeros, infinities and NaN", "; ".join(problems[:4]))
    mutants = {"fma": lambda a, b, c: 0, "min and max": lambda a, b, is_max: fr.minmax(a, b, not is_max),
               "rcp": lambda a: fr.div(0x40000000, a), "the sign of a zero": lambda a, b: 0,
               "ex2": lambda a: fr.ex2_true(a ^ 0x80000000)}
    for what, fn in mutants.items():
        broken = types.SimpleNamespace(**{k: getattr(fr, k) for k in dir(fr) if not k.startswith("__")})
        for key in {"fma": "fma", "min and max": "minmax", "rcp": "rcp", "ex2": "ex2_true"}.get(what, ""),:
            if key:
                setattr(broken, key, fn)
        if what == "the sign of a zero":
            broken.reround = lambda b, src, dst: card_fmt.reround(b & 0x7fffffff if b & 0x7fffffff == 0 else b, src, dst)
        check(reference_problems(broken), "a wrong reference of %s turns the check of the references red" % what, "it stayed green")


# The largest file the runner may write in the test of an answer that cannot be written: the status is a few bytes, the answer is not.
FSIZE_LIMIT = 64

# The programs there must be, written here and not taken from the generator: one less than this list is a program never tried.
EXPECTED_PROGRAMS = (
    "int_arith int_hilo int_bits int_div int_wide int_select int_perm unit_error f32_arith f32_ftz f32_roots f32_approx f32_unit f32_directed f32_directed_roots "
    "f32_cvt f32_packed f8_pack f4_pack f8_unpack f4_unpack f32x2 minmax3 f32_setp atomics shared_reverse shared_reduce warp_shuffle local_memory "
    "const_tables cp_async calls loops recursion param_width recursion_shared recursion_frames").split()


def manifest_problems(tmp, names):
    """What differs between the programs made and the list above, and the programs whose spec is not built."""
    problems = ["missing " + n for n in EXPECTED_PROGRAMS if n not in names]
    problems += ["unexpected " + n for n in names if n not in EXPECTED_PROGRAMS]
    for n in names:
        spec = os.path.join(tmp, n + ".spec")
        if not os.path.exists(spec) or "compiled yes" not in open(spec).read():
            problems.append("not built " + n)
    return problems


def made(tmp):
    rc = card_gen.main(["card_gen.py", tmp, compiler])
    names = [n.strip() for n in open(os.path.join(tmp, "programs.txt")) if n.strip()]
    problems = manifest_problems(tmp, names)
    check(rc == 0 and not problems, "every program of the manifest is made and built by the compiler", "rc=%d %s" % (rc, problems[:4]))
    check(manifest_problems(tmp, names[1:]) == ["missing " + names[0]], "a program left out of the generation is found by the manifest",
          str(manifest_problems(tmp, names[1:])))
    check(manifest_problems(tmp, names + ["no_spec"]) == ["unexpected no_spec", "not built no_spec"],
          "a program with no spec is a program that was not built", str(manifest_problems(tmp, names + ["no_spec"])))
    return names


def put(path, words):
    with open(path, "wb") as f:
        f.write(struct.pack("<%dI" % len(words), *words))


def test_compare(tmp, name):
    exp = card_compare.words_of(os.path.join(tmp, name + ".exp"))
    poison = card_compare.words_of(os.path.join(tmp, name + ".poison"))
    spec = card_compare.read_spec(os.path.join(tmp, name + ".spec"))
    out = int(spec["n"]) * int(spec["out_words"])
    with open(os.path.join(tmp, name + ".status"), "w") as f:
        f.write("ran\n")
    cases = (("an output equal to the expectation", exp, "PASS"),
             ("an output the kernel did not touch", poison + exp[out:], "NOT RUN"),
             ("an output touched in part", poison[:out // 2] + exp[out // 2:], "PARTLY RUN"),
             ("an output with one wrong word", [exp[0] ^ 0x00010000] + exp[1:], "FAIL"))
    for what, got, state in cases:
        put(os.path.join(tmp, name + ".got"), got)
        buf = io.StringIO()
        result = card_compare.compare_program(tmp, name, 4, buf)
        text = buf.getvalue()
        named = "%s element 0 word 0" % name in text and "expected %08x received %08x" % (exp[0], got[0]) in text
        check(result["state"] == state and (state != "FAIL" or named), "the comparison of %s: %s" % (what, state), result["state"] + " " + text[:200])


def test_standin(tmp, names):
    for suffix in (".got", ".status"):
        for n in names:
            with contextlib.suppress(OSError):
                os.remove(os.path.join(tmp, n + suffix))
    r = subprocess.run([runner, "--libcuda", standin, tmp], capture_output=True, text=True, timeout=600)
    check(r.returncode == 0 and r.stdout.count("ran      ") == len(names),
          "the runner against the stand-in says that every program ran", r.stdout[-300:] + r.stderr[-300:])
    rc = subprocess.run([sys.executable, os.path.join(HERE, "card_compare.py"), tmp], capture_output=True, text=True)
    summary = [ln for ln in rc.stdout.splitlines() if ln.startswith("SUMMARY")]
    check(rc.returncode == 3 and summary and "0 passed, 0 failed, 0 ran in part, %d NOT RUN" % len(names) in summary[0],
          "the comparison says NOT RUN for every program the stand-in computed nothing for and exits 3", rc.stdout[-300:])


def test_not_run(tmp, names):
    r = subprocess.run([runner, "--libcuda", os.path.join(tmp, "no_such_libcuda.so"), tmp], capture_output=True, text=True)
    check(r.returncode == 1 and r.stdout.count("NOT RUN") == len(names), "a libcuda that cannot be opened: every program NOT RUN", r.stdout[-200:])
    name = names[0]
    spec_path = os.path.join(tmp, name + ".spec")
    text = open(spec_path).read()
    open(spec_path, "w").write(text.replace("compiled yes", "compiled no"))
    r = subprocess.run([runner, "--libcuda", standin, tmp, name], capture_output=True, text=True)
    check(r.returncode == 1 and "the compiler refused" in r.stdout, "a program the compiler refused is NOT RUN", r.stdout)
    open(spec_path, "w").write(text)


def test_selection(tmp, names):
    gen = [sys.executable, os.path.join(HERE, "card_gen.py")]
    r = subprocess.run(gen + [os.path.join(tmp, "x"), compiler, "int_arith", "no_such_program"], capture_output=True, text=True)
    check(r.returncode == 2 and "no_such_program" in r.stderr, "an unknown program name ends with an error that names it", r.stderr[-200:])
    r = subprocess.run(["sh", os.path.join(HERE, "run.sh"), "--libcuda", standin, "--compiler", compiler, "--runner", runner,
                        "--out", os.path.join(tmp, "y"), "no_such_program"], capture_output=True, text=True)
    check(r.returncode != 0 and "no_such_program" in r.stderr, "run.sh with an unknown name does not succeed", "%d %s" % (r.returncode, r.stderr[-200:]))
    empty = os.path.join(tmp, "empty")
    os.makedirs(empty)
    r = subprocess.run([sys.executable, os.path.join(HERE, "card_compare.py"), empty], capture_output=True, text=True)
    check(r.returncode == 1, "a comparison of nothing is not a success", "%d %s" % (r.returncode, r.stdout))


def test_compare_interface(tmp):
    """The comparison names an unknown program, is not 0 beside a skipped program, and replaces a stale unit_error.txt."""
    d = os.path.join(tmp, "cmp")
    os.makedirs(d)
    exp = [1, 2, 3, 4]
    for name in ("aa", "bb"):
        with open(os.path.join(d, name + ".spec"), "w") as f:
            f.write("name %s\nn 4\nin_words 1\nout_words 1\nscratch_words 0\ncmp int\n" % name)
        put(os.path.join(d, name + ".in"), [0] * 4)
        put(os.path.join(d, name + ".exp"), exp)
        put(os.path.join(d, name + ".got"), exp)
        put(os.path.join(d, name + ".poison"), [9, 9, 9, 9])
    open(os.path.join(d, "aa.status"), "w").write("ran\n")
    open(os.path.join(d, "bb.status"), "w").write("skip not for this target: needs sm_100, the target is sm_80\n")
    open(os.path.join(d, "programs.txt"), "w").write("aa\nbb\n")
    open(os.path.join(d, "unit_error.txt"), "w").write("a stale report\n")
    cmp = [sys.executable, os.path.join(HERE, "card_compare.py"), d]
    r = subprocess.run(cmp, capture_output=True, text=True)
    check(r.returncode == 3, "one program passed and one is not for this target: the status is not 0", "%d %s" % (r.returncode, r.stdout[-200:]))
    check("stale" not in open(os.path.join(d, "unit_error.txt")).read(), "a comparison with nothing measured replaces unit_error.txt", "")
    r = subprocess.run(cmp + ["no_such_program"], capture_output=True, text=True)
    check(r.returncode == 2 and "no_such_program" in r.stderr and "Traceback" not in r.stderr,
          "an unknown program name to the comparison ends with an error that names it, and no traceback", r.stderr[-300:])
    r = subprocess.run([runner, "--libcuda", standin, "--bogus", "value", d], capture_output=True, text=True)
    check(r.returncode == 2 and "--bogus" in r.stderr, "the runner rejects an unknown option", "%d %s" % (r.returncode, r.stderr))
    r = subprocess.run([runner, "--libcuda"], capture_output=True, text=True)
    check(r.returncode == 2, "the runner rejects an option with no value", str(r.returncode))


def test_run_sh_and_status(tmp, names):
    """run.sh with an option and no value ends with 2 at once; a status that cannot be replaced does not pass as the old one."""
    for opt in ("--libcuda", "--compiler", "--runner", "--out", "--device"):
        r = subprocess.run(["sh", os.path.join(HERE, "run.sh"), opt], capture_output=True, text=True, timeout=30)
        check(r.returncode == 2 and "no value for " + opt in r.stderr, "run.sh with %s and no value ends with status 2" % opt, "%d %s" % (r.returncode, r.stderr))
    d = os.path.join(tmp, "stale")
    shutil.copytree(tmp, d, ignore=shutil.ignore_patterns("stale", "sm80", "empty", "cmp", "x", "y"))
    put(os.path.join(d, "int_arith.got"), card_compare.words_of(os.path.join(d, "int_arith.exp")))
    with contextlib.suppress(OSError):
        os.remove(os.path.join(d, "int_arith.status"))
    os.makedirs(os.path.join(d, "int_arith.status"))  # a status the runner can neither remove nor write
    open(os.path.join(d, "int_arith.status", "keep"), "w").close()
    r = subprocess.run([runner, "--libcuda", standin, d, "int_arith"], capture_output=True, text=True, timeout=120)
    check(r.returncode == 2 and "not valid" in r.stderr, "a status that cannot be replaced ends the run with status 2", "%d %s" % (r.returncode, r.stderr))


def limit_file_size():
    """In the child: files larger than a few bytes cannot be written, and the signal that says so is ignored, so the write fails."""
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (FSIZE_LIMIT, FSIZE_LIMIT))


def test_answer_write_fails(tmp):
    """The answer (.got) cannot be written while the small status can: the run ends with status 2 and says it is not valid."""
    d = os.path.join(tmp, "toolarge")
    shutil.copytree(tmp, d, ignore=shutil.ignore_patterns("stale", "sm80", "empty", "cmp", "x", "y", "toolarge"))
    for suffix in (".got", ".status"):
        with contextlib.suppress(OSError):
            os.remove(os.path.join(d, "int_arith" + suffix))
    r = subprocess.run([runner, "--libcuda", standin, d, "int_arith"], capture_output=True, text=True, timeout=120,
                       preexec_fn=limit_file_size)
    check(r.returncode == 2 and "not valid" in r.stderr, "an answer that cannot be written ends the run with status 2",
          "%d %s" % (r.returncode, r.stderr))
    check(open(os.path.join(d, "int_arith.status")).read().startswith("notrun"), "and its status says that the program did not run",
          open(os.path.join(d, "int_arith.status")).read())


def test_target(tmp, names):
    sm80 = os.path.join(tmp, "sm80")
    rc = card_gen.main(["card_gen.py", sm80, compiler, "--sm", "80"])
    texts = [open(os.path.join(sm80, n + ".ptx")).read() for n in names]
    check(rc == 0 and all(".target sm_80" in t and ".target sm_120" not in t for t in texts),
          "--sm reaches the .target of every program text", "rc=%d" % rc)
    r = subprocess.run([runner, "--libcuda", standin, sm80], capture_output=True, text=True, timeout=600)
    rc = subprocess.run([sys.executable, os.path.join(HERE, "card_compare.py"), sm80], capture_output=True, text=True)
    skipped = [ln[len("NOT FOR TARGET"):].split()[0] for ln in rc.stdout.splitlines() if ln.startswith("NOT FOR TARGET")]
    check(sorted(skipped) == ["f32x2", "f4_pack", "f4_unpack", "f8_pack", "f8_unpack", "minmax3"] and r.stdout.count("skipped") == 6 and "NOT RUN" in rc.stdout,
          "the programs that need more than the chosen target are listed as not for this target, apart from NOT RUN", str(skipped))


def main():
    test_references()
    with tempfile.TemporaryDirectory(dir=os.getcwd()) as tmp:
        names = made(tmp)
        test_compare(tmp, "int_arith")
        test_standin(tmp, names)
        test_not_run(tmp, names)
        test_selection(tmp, names)
        test_compare_interface(tmp)
        test_run_sh_and_status(tmp, names)
        test_answer_write_fails(tmp)
        test_target(tmp, names)
    print("%d checks passed, %d failed" % (ok, bad))
    return 0 if bad == 0 else 1


sys.exit(main())
