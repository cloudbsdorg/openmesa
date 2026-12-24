# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
#
# Test of nvptx-compile, the PTX compiler of native CUDA (Track #2426).
#
#   nvptx_compile_test.py <nvptx-compile> <data directory>
#
# The answer of the helper is read the way libcuda reads it (cuda_code_parse
# in lib/libcuda/cuda_compiler.c): the same limits, the same refusals.  The
# golden answer of vector_add is compared byte for byte; it is written when
# NVPTX_COMPILE_TEST_UPDATE=1 is in the environment.

import json
import os
import re
import subprocess
import sys

helper, data = sys.argv[1], sys.argv[2]
ok = bad = 0

NAME_MAX = 256
ENTRY_MAX_BYTES = 16 * 1024 * 1024
MAX_ENTRIES = 4096


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


def run(args, text=b""):
    if isinstance(text, str):
        text = text.encode()
    p = subprocess.run([helper] + args, input=text, capture_output=True)
    return p.returncode, p.stdout, p.stderr.decode(errors="replace")


def parse_frame(out):
    """libcuda's cuda_code_parse: a list of (name, code, gprs, shared, local),
    or a string that says why libcuda would refuse the answer."""
    pos = 0

    def line():
        nonlocal pos
        i = out.find(b"\n", pos)
        if i < 0:
            return None
        t = out[pos:i].decode()
        pos = i + 1
        return t

    if line() != "NVPTXIMG 1":
        return "does not start with NVPTXIMG 1"
    entries = []
    while True:
        t = line()
        if t is None:
            return "no end line"
        if t == "end":
            break
        f = t.split(" ")
        if len(f) != 6 or f[0] != "entry":
            return "bad entry line: " + t
        name = f[1]
        n, gprs, shared, local = (int(x) for x in f[2:])
        if (len(name) >= NAME_MAX or n == 0 or n > ENTRY_MAX_BYTES or
                gprs > 255 or shared > 1 << 30 or local > 1 << 30):
            return "entry out of range: " + t
        if len(out) - pos < n + 1 or out[pos + n:pos + n + 1] != b"\n":
            return "shorter than the entry says"
        if len(entries) >= MAX_ENTRIES:
            return "too many kernels"
        entries.append((name, out[pos:pos + n], gprs, shared, local))
        pos += n + 1
    if pos != len(out):
        return "bytes after the end line"
    return entries


def _v_object(doc, schema, path):
    if not isinstance(doc, dict):
        return path + " is not an object"
    for r in schema.get("required", []):
        if r not in doc:
            return "%s lacks %s" % (path, r)
    props = schema.get("properties", {})
    for k, v in doc.items():
        if k in props:
            e = validate(v, props[k], path + "." + k)
            if e:
                return e
        elif schema.get("additionalProperties") is False:
            return "%s has the unknown %s" % (path, k)
    return None


def _v_array(doc, schema, path):
    if not isinstance(doc, list):
        return path + " is not an array"
    for i, v in enumerate(doc):
        e = validate(v, schema["items"], "%s[%d]" % (path, i))
        if e:
            return e
    return None


def _v_integer(doc, schema, path):
    if not isinstance(doc, int) or isinstance(doc, bool):
        return path + " is not an integer"
    if doc < schema.get("minimum", doc) or doc > schema.get("maximum", doc):
        return path + " is out of range"
    return None


def _v_string(doc, schema, path):
    if not isinstance(doc, str) or len(doc) > schema.get("maxLength", len(doc)):
        return path + " is not a string of the length"
    return None


def _v_boolean(doc, schema, path):
    return None if isinstance(doc, bool) else path + " is not a boolean"


VALIDATORS = {"object": _v_object, "array": _v_array,
              "integer": _v_integer, "string": _v_string,
              "boolean": _v_boolean}


def validate(doc, schema, path="$"):
    """The part of JSON Schema the schema of the helper uses; returns the
    first violation or None."""
    if "const" in schema and doc != schema["const"]:
        return "%s is not %r" % (path, schema["const"])
    fn = VALIDATORS.get(schema.get("type"))
    return fn(doc, schema, path) if fn else None


def read(name):
    with open(os.path.join(data, name), "rb") as f:
        return f.read()


HEADER = ".version 9.0\n.target sm_70\n.address_size 64\n"
ENTRY = ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<2>;\n"
GOOD = HEADER + ENTRY + "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %tid.x;\n\tst.global.u32 [%rd1], %r1;\n\tret;\n}\n"

# ---- the corpus, end to end -------------------------------------------------
corpus = [
    ("vector_add.ptx", {"_Z4vaddPKfS0_Pfi": (28, 0, 0)}),
    ("saxpy.ptx", {"_Z5saxpyPfS_fi": (24, 0, 0)}),
    ("gaps_cluster.ptx", {"gaps_cluster": (8, 0, 0)}),
    ("gaps_match.ptx", {"gaps_match": (8, 0, 0)}),
    ("reduce_part.ptx", {"_Z12reduce_partPKfPfi": (20, 0, 0)}),
    ("gaps_memvec.ptx", {"gaps_memvec": (8, 0, 0)}),
    ("gaps_fence.ptx", {"gaps_fence": (8, 0, 0)}),
    ("loop_sum.ptx", {"loop_sum": (12, 0, 0)}),
    ("gaps_abs.ptx", {"gaps_abs": (8, 0, 0)}),
    ("gaps_atom.ptx", {"gaps_atom": (8, 16, 0)}),
    ("shared_local.ptx", {"shared_local": (8, 256, 16)}),
    ("gaps_unordered.ptx", {"gaps_unordered": (8, 0, 0)}),
    ("gaps_nanosleep.ptx", {"gaps_nanosleep": (8, 0, 0)}),
    ("reduce_sum.ptx", {"_Z10reduce_sumPKfPfi": (20, 1024, 0),
                        "_Z14reduce_max_i32PKiPii": (20, 0, 0)}),
    ("gaps_bf16.ptx", {"gaps_bf16": (8, 0, 0)}),
]
for f, kernels in corpus:
    rc, out, err = run(["--sm", "120"], read(f))
    check(rc == 0 and err == "", "%s compiles for sm_120" % f, "rc=%d %s" % (rc, err))
    entries = parse_frame(out)
    check(isinstance(entries, list), "%s answer is a frame libcuda reads" % f, entries)
    if not isinstance(entries, list):
        continue
    check([e[0] for e in entries] == list(kernels), "%s names its kernels" % f,
          [e[0] for e in entries])
    for name, code, gprs, shared, local in entries:
        pb, sh, lo = kernels[name]
        check(len(code) % 16 == 0 and len(code) >= 16 and gprs > 0,
              "%s/%s has code and registers" % (f, name), (len(code), gprs))
        check(shared == sh, "%s/%s shared bytes are %d" % (f, name, sh), shared)
        check(local >= lo, "%s/%s local bytes cover %d" % (f, name, lo), local)
    rc, js, err = run(["--sm", "120", "--json"], read(f))
    doc = json.loads(js) if rc == 0 else {}
    check(doc.get("schema_version") == 3 and doc.get("sm") == 120,
          "%s --json has the schema version and the sm" % f, js[:80])
    schema = json.load(open(os.path.join(data, "..", "..", "nvptx-compile.schema.json")))
    check(validate(doc, schema) is None, "%s --json follows its schema" % f,
          validate(doc, schema))
    k = {x["name"]: x for x in doc.get("kernels", [])}
    check(all(k[n]["param_bytes"] == kernels[n][0] and
              k[n]["code_bytes"] == len(c) and k[n]["gprs"] == g
              for n, c, g, _, _ in entries) if k else False,
          "%s --json agrees with the frame" % f)

# ---- the golden framed answer -----------------------------------------------
golden = os.path.join(data, "golden", "vector_add.sm120.nvptximg")
rc, out, err = run(["--sm", "120"], read("vector_add.ptx"))
if os.environ.get("NVPTX_COMPILE_TEST_UPDATE"):
    os.makedirs(os.path.dirname(golden), exist_ok=True)
    with open(golden, "wb") as f:
        f.write(out)
try:
    want = open(golden, "rb").read()
except OSError:
    want = None
check(want is not None and out == want, "vector_add sm_120 is the golden answer",
      "missing" if want is None else "differs from %s" % golden)
check(run(["--sm", "120"], read("vector_add.ptx"))[1] == out,
      "the compiler is deterministic")

# ---- every SM it knows ------------------------------------------------------
for sm in (50, 52, 53, 60, 61, 62, 70, 72, 75, 80, 86, 87, 89, 90, 100, 101,
           103, 110, 120, 121):
    rc, out, err = run(["--sm", str(sm)], GOOD.replace("sm_70", "sm_%d" % min(sm, 70)))
    entries = parse_frame(out) if rc == 0 else err
    check(isinstance(entries, list) and entries[0][0] == "k",
          "a kernel compiles for sm_%d" % sm, err)

# ---- the PTX target against the device ---------------------------------------
check(run(["--sm", "86"], read("vector_add.ptx"))[0] == 1,
      "refusal: PTX for sm_120 on an sm_86 device")
rc, out, err = run(["--sm", "86"], read("vector_add.ptx"))
check("targets sm_120" in err and "sm_86" in err and out == b"",
      "refusal: the diagnostic names both", err)
check(run(["--sm", "121"], HEADER.replace("sm_70", "sm_120a") + ENTRY + "\tret;\n}\n")[0] == 1,
      "refusal: sm_120a runs only on sm 12.0")
check(run(["--sm", "120"], HEADER.replace("sm_70", "sm_120a") + ENTRY + "\tret;\n}\n")[0] == 0,
      "sm_120a runs on sm 12.0")
check(run(["--sm", "121"], HEADER.replace("sm_70", "sm_120f") + ENTRY + "\tret;\n}\n")[0] == 0,
      "sm_120f runs on sm 12.1")

# ---- the refusals -------------------------------------------------------------
def refused(name, args, text, want_rc, want_err):
    rc, out, err = run(args, text)
    check(rc == want_rc and out == b"" and want_err in err, "refusal: " + name,
          "rc=%d out=%d err=%r" % (rc, len(out), err))

refused("bad PTX", ["--sm", "120"], ".version 9.0\n.target sm_120\n.visible .entry k( {\n",
        1, "nvptx-compile: ")
rc, out, err = run(["--sm", "120"], HEADER + ".visible .entry k()\n{\n\tmov.u32 %r1, 1\n\tret;\n}\n")
check(rc == 1 and err.split(": ", 1)[1].count(":") >= 2, "refusal: bad PTX names line and column", err)
refused("empty input", ["--sm", "120"], "", 1, "nvptx-compile: ")
refused("unsupported op", ["--sm", "120"],
        HEADER + ".visible .entry k()\n{\n\tfoo.bar %r1;\n\tret;\n}\n", 1,
        "the instruction foo is not supported yet")

# vote.sync and redux.sync: the NIR builder lowers them and NAK encodes the
# vote and the reduction, the bitwise reductions included.
VOTE = (HEADER + ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
        "\t.reg .b32 %r<8>;\n\t.reg .pred %p<3>;\n\tld.param.u64 %rd1, [p];\n"
        "\tmov.u32 %r1, %tid.x;\n\tsetp.lt.u32 %p1, %r1, 8;\n"
        "\tvote.sync.ballot.b32 %r2, %p1, 0xffffffff;\n"
        "\tvote.sync.all.pred %p2, %p1, 0xffffffff;\n"
        "\tredux.sync.add.s32 %r3, %r1, 0xffffffff;\n"
        "\tredux.sync.and.b32 %r4, %r2, 0xffffffff;\n"
        "\tredux.sync.or.b32 %r5, %r2, 0xffffffff;\n"
        "\tredux.sync.xor.b32 %r6, %r2, 0xffffffff;\n"
        "\tst.global.b32 [%rd1], %r6;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], VOTE)
check(rc == 0 and out.startswith(b"NVPTXIMG"),
      "the vote and the reductions compile through NAK", "rc=%d %s" % (rc, err))
refused("bar.arrive", ["--sm", "120"],
        HEADER + ".visible .entry k()\n{\n\tbar.arrive 0, 64;\n\tret;\n}\n", 1,
        "bar.arrive is not supported")
refused("recursion", ["--sm", "120"],
        HEADER + ".func f()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
        ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n", 1,
        "recursion is not supported")
rc, out, err = run(["--sm", "120"], HEADER + ".visible .entry k()\n{\n"
                   "\tmembar.sys;\n\tfence.acquire.sys;\n\tret;\n}\n")
check(rc == 0 and isinstance(parse_frame(out), list),
      "a fence at the system scope compiles (MEMBAR.SYS)", "rc=%d %s" % (rc, err))
refused("unknown SM", ["--sm", "99"], GOOD, 1, "the SM 99 is not known")
refused("unknown SM names the ones it knows", ["--sm", "99"], GOOD, 1, " 120 ")

# The limit of the input: the size itself is taken, one byte more is not.
LIMIT = 64 * 1024 * 1024
pad = LIMIT - len(GOOD) - 3
big = GOOD.encode() + b"//" + b"x" * pad + b"\n"
check(len(big) == LIMIT and run(["--sm", "120"], big)[0] == 0,
      "an input of the limit itself is taken")
refused("an input one byte over the limit", ["--sm", "120"], big + b"x", 1,
        "larger than")
refused("SM zero", ["--sm", "0"], GOOD, 1, "the SM 0 is not known")
refused("no kernel", ["--sm", "120"], HEADER + ".func f()\n{\n\tret;\n}\n", 1,
        "the module has no kernel")
refused("oversized params", ["--sm", "120"],
        HEADER + ".visible .entry k(.param .align 1 .b8 p[40000])\n{\n\tret;\n}\n", 1,
        "weigh 40000 bytes")
refused("a store to a parameter", ["--sm", "120"],
        HEADER + ".visible .entry k(.param .u32 p)\n{\n\t.reg .b32 %r<2>;\n"
        "\tmov.u32 %r1, 1;\n\tst.param.u32 [p], %r1;\n\tret;\n}\n", 1,
        "a store to the parameter space")
refused("a block over 1024 threads", ["--sm", "120"],
        HEADER + ".visible .entry k() .reqntid 2048, 1, 1;\n{\n\tret;\n}\n", 1,
        "the limit is 1024")
refused("a kernel name too long for libcuda", ["--sm", "120"],
        HEADER + ".visible .entry " + "k" * 300 + "()\n{\n\tret;\n}\n", 1,
        "is longer than 255 bytes")
refused("too much shared memory", ["--sm", "120"],
        HEADER + ".visible .entry k()\n{\n\t.shared .align 4 .b8 s[70000];\n\tret;\n}\n", 1,
        "bytes of shared memory")
refused("a count whose size wraps 64 bits", ["--sm", "120"],
        HEADER + ".visible .entry k()\n{\n\t.shared .b64 big[2305843009213693953];\n\tret;\n}\n", 1,
        "the array size is out of range")
refused("an alignment of 3 on a 64-bit object", ["--sm", "120"],
        HEADER + ".visible .entry k()\n{\n\t.shared .align 3 .b64 x[8];\n\tret;\n}\n", 1,
        "not a power of two")
refused("an alignment of 3 on the dynamic shared memory", ["--sm", "120"],
        HEADER + ".extern .shared .align 3 .b64 smem[];\n.visible .entry k()\n{\n\tret;\n}\n", 1,
        "not a power of two")
_chain = "".join(".func f%d()\n{\n\tcall.uni f%d, ();\n\tret;\n}\n" % (i, i + 1) for i in range(65))
refused("a call chain of 66 reached first by a shallow path", ["--sm", "120"],
        HEADER + _chain + ".func f65()\n{\n\tret;\n}\n"
        ".visible .entry k()\n{\n\tcall.uni f65, ();\n\tcall.uni f0, ();\n\tret;\n}\n", 1,
        "the limit is 64 calls")
_rc, _out, _err = run(["--sm", "120"],
        HEADER + ".visible .entry k(.param .u64 p)\n{\n\t.reg .f32 %f<2>;\n\t.reg .b32 %r<2>;\n"
        "\t.reg .b64 %rd<2>;\n\tld.param.u64 %rd1, [p];\n\tmov.f32 %f1, 0f3F800000;\n"
        "\tmov.b32 %r1, %f1;\n\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
check(_rc == 0, "mov.b32 reads the bits of a float register", _err)
refused("no --sm", [], GOOD, 2, "usage:")
refused("--sm without a value", ["--sm"], GOOD, 2, "usage:")
refused("--sm that is not a number", ["--sm", "abc"], GOOD, 2, "is not an SM number")
refused("an unknown option", ["--sm", "120", "--bogus"], GOOD, 2, "usage:")

rc, out, err = run(["--help"])
check(rc == 0 and b"usage: nvptx-compile" in out, "--help prints the usage")

# A param limit that fits is taken.
rc, out, err = run(["--sm", "120"], HEADER + ".visible .entry k(.param .align 1 .b8 p[32764])\n{\n\tret;\n}\n")
check(rc == 0 and isinstance(parse_frame(out), list), "parameters at the limit compile", err)

# A module of several kernels answers every one, in order.
two = HEADER + "".join(
    ".visible .entry k%d(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<2>;\n"
    "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n\tst.global.u32 [%%rd1], %%r1;\n\tret;\n}\n" % i
    for i in range(3))
rc, out, err = run(["--sm", "120"], two)
entries = parse_frame(out)
check(isinstance(entries, list) and [e[0] for e in entries] == ["k0", "k1", "k2"],
      "a module of three kernels answers three", err)

# ---- dynamic shared memory: the contract of libcuda ------------------------
DYN = (HEADER + ".extern .shared .align 16 .b8 smem[];\n"
       ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
       "\t.reg .b32 %r<3>;\n\t.shared .align 4 .b8 st[20];\n"
       "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %tid.x;\n"
       "\tmov.u64 %rd2, smem;\n\tst.shared.u32 [%rd2+4], %r1;\n"
       "\tbar.sync 0;\n\tld.shared.u32 %r2, [%rd2+4];\n"
       "\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], DYN)
entries = parse_frame(out)
check(rc == 0 and isinstance(entries, list) and entries[0][3] == 32,
      "dynamic shared: shared_bytes is the static memory padded to the array", err)
rc, js, err = run(["--sm", "120", "--json"], DYN)
doc = json.loads(js)
schema = json.load(open(os.path.join(data, "..", "..", "nvptx-compile.schema.json")))
check(validate(doc, schema) is None and
      doc["kernels"][0]["dynamic_shared"] == {"used": True, "offset": 32, "align": 16}
      and doc["kernels"][0]["shared_bytes"] == 32,
      "dynamic shared: --json gives where the array starts", doc)
big = HEADER + ".visible .entry k()\n{\n\t.shared .align 4 .b8 s[60000];\n\tret;\n}\n"
doc = json.loads(run(["--sm", "120", "--json"], big)[1])
check(validate(doc, schema) is None and doc["kernels"][0]["dynamic_shared"]["offset"] == 60000,
      "a large static shared memory still follows the schema", doc)
doc = json.loads(run(["--sm", "120", "--json"], GOOD)[1])
check(doc["kernels"][0]["dynamic_shared"] == {"used": False, "offset": 0, "align": 1},
      "no dynamic shared memory: --json says so", doc)
bad_doc = json.loads(run(["--sm", "120", "--json"], DYN)[1])
bad_doc["kernels"][0]["dynamic_shared"]["used"] = "yes"
check(validate(bad_doc, schema) is not None, "the schema refuses a used that is not a boolean")
del bad_doc["kernels"][0]["dynamic_shared"]
check(validate(bad_doc, schema) is not None, "the schema requires dynamic_shared")

# ---- the register limit of a block that is set at launch ---------------------
# NAK limits the registers by the size of the block: a kernel whose block is
# set at launch is compiled for the largest block it allows (.maxntid, or
# 1024 when it names none), so that every launch the kernel permits can run.
# The kernel below keeps more values alive than a block of 1024 threads
# allows, so it spills when the block is large and does not when it is small.
def many_live(directive, n=70):
    body = [".version 9.0", ".target sm_120", ".address_size 64",
            ".visible .entry k(.param .u64 p) " + directive,
            "{", "\t.reg .b64 %rd<3>;", "\t.reg .f32 %%f<%d>;" % (n + 4),
            "\tld.param.u64 %rd1, [p];"]
    for i in range(n):
        body.append("\tld.global.f32 %%f%d, [%%rd1+%d];" % (i + 1, 4 * i))
    body.append("\tbar.sync 0;")
    body.append("\tadd.f32 %%f%d, %%f1, %%f2;" % (n + 1))
    for i in range(2, n):
        body.append("\tadd.f32 %%f%d, %%f%d, %%f%d;" % (n + 1, n + 1, i + 1))
    body.append("\tst.global.f32 [%%rd1], %%f%d;" % (n + 1))
    body.append("\tret;")
    body.append("}")
    return "\n".join(body) + "\n"


def registers(directive):
    """The registers and the local bytes of the kernel, or None."""
    rc, js, err = run(["--sm", "120", "--json"], many_live(directive))
    if rc != 0:
        print("not ok - the kernel of the register limit compiles: " + err)
        return None
    k = json.loads(js)["kernels"][0]
    return k["gprs"], k["local_bytes"]


small = registers(".maxntid 32, 1, 1;")
large = registers(".maxntid 1024, 1, 1;")
above = registers(".maxntid 2048, 1, 1;")
unset = registers("")
check(small is not None and large is not None and
      small[0] > large[0] and small[1] == 0 and large[1] > 0,
      "maxntid: the registers of a kernel grow with the size of its block",
      (small, large))
check(unset == large,
      "maxntid: a block that is set at launch is the limit of the hardware",
      (unset, large))
check(above == large,
      "maxntid: a bound above 1024 threads falls back to 1024",
      (above, large))

# ---- the parameter layout the helper reports is the one of the builder -------
MIX = (HEADER + ".visible .entry k(.param .u8 a, .param .u64 b, .param .u32 c,"
       " .param .align 16 .b8 d[24], .param .u16 e)\n{\n\tret;\n}\n")
rc, js, err = run(["--sm", "120", "--json"], MIX)
doc = json.loads(js)
check([p["offset"] for p in doc["kernels"][0]["params"]] == [0, 8, 16, 32, 56] and
      [p["size"] for p in doc["kernels"][0]["params"]] == [1, 8, 4, 24, 2] and
      doc["kernels"][0]["param_bytes"] == 58,
      "mixed alignments: the helper reports the offsets of ptx_param_layout", js)
refused("a parameter without bytes", ["--sm", "120"],
        HEADER + ".visible .entry k(.param .pred p)\n{\n\tret;\n}\n", 1,
        "the parameter p has no layout: its type has no bytes")

schema = json.load(open(os.path.join(data, "..", "..", "nvptx-compile.schema.json")))
good_doc = json.loads(run(["--sm", "120", "--json"], read("vector_add.ptx"))[1])
check(validate(good_doc, schema) is None, "the schema takes a real document")
good_doc["schema_version"] = 4
check(validate(good_doc, schema) is not None,
      "the schema check refuses a wrong schema_version")

# ---- the trap: the BPT instruction and its tail -----------------------------
# The BPT with the TRAP mode, the immediate 1 and the always-true guard has one
# word on every target from 75 upward.  The control bits (105 to 127) are the
# scheduler's choice, so the tests compare bits 0 to 104 and the guard bits of
# the instruction.
BPT_BITS = (0x0000795c, 0x00000004, 0x00300000, 0x00000000)
TRUE_PRED = 7


def words(code):
    return [int.from_bytes(code[i:i + 4], "little") for i in range(0, len(code), 4)]


def instruction(code, off):
    """Bits 0 to 104 of the instruction at off: the four words with the
    control bits (105 to 127) cleared."""
    w = words(code[off:off + 16])
    return (w[0], w[1], w[2], w[3] & 0x1ff)


def opcode(code, off):
    return int.from_bytes(code[off:off + 2], "little") & 0xfff


def guard_bits(code, off):
    return (int.from_bytes(code[off:off + 4], "little") >> 12) & 0xf


def bpt_at(code):
    return [off for off in range(0, len(code) - 15, 16)
            if instruction(code, off) == BPT_BITS]


def trap_module(target):
    return (".version 9.0\n.target sm_%s\n.address_size 64\n" % target +
            ".visible .entry k()\n{\n\ttrap;\n}\n")


# The trap as the last statement is the BPT.TRAP and a branch to itself.
for sm in (120, 90):
    rc, out, err = run(["--sm", str(sm)], trap_module(sm))
    entries = parse_frame(out) if rc == 0 else err
    check(rc == 0 and isinstance(entries, list), "trap compiles for sm_%d" % sm, err)
    if not isinstance(entries, list):
        continue
    code = entries[0][1]
    at = bpt_at(code)
    check(len(at) == 1 and instruction(code, at[0]) == BPT_BITS,
          "trap encodes the BPT on sm_%d" % sm,
          [instruction(code, o) for o in at])
    check(at and guard_bits(code, at[0]) == TRUE_PRED,
          "the trap is unguarded: the always-true predicate on sm_%d" % sm,
          at and guard_bits(code, at[0]))
    check(len(code) == 32 and at == [0] and opcode(code, 16) == 0x947,
          "trap as the last statement is the BPT and a branch after it on sm_%d"
          % sm, [hex(w) for w in words(code)])

# brkpt is the same BPT.TRAP and the following code, no tail.
BRKPT = (".version 9.0\n.target sm_120\n.address_size 64\n"
         ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
         "\t.reg .b32 %r<2>;\n\tld.param.u64 %rd1, [p];\n\tbrkpt;\n"
         "\tmov.b32 %r1, 7;\n\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], BRKPT)
entries = parse_frame(out) if rc == 0 else err
check(rc == 0 and isinstance(entries, list), "brkpt compiles", err)
if isinstance(entries, list):
    code = entries[0][1]
    at = bpt_at(code)
    check(len(at) == 1 and instruction(code, at[0]) == BPT_BITS,
          "brkpt encodes the BPT",
          [instruction(code, o) for o in at])
    check(at and at[0] + 16 < len(code) and opcode(code, at[0] + 16) != 0x947,
          "brkpt is followed by the code after it, with no tail",
          at and [hex(opcode(code, at[0] + 16))])

# A conditional brkpt that continues needs the threads that skip it to come
# together again around it, which the compiler does not build: the form is
# refused rather than emitted in another shape.
GUARDED_BRKPT = (".version 9.0\n.target sm_120\n.address_size 64\n"
                 ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
                 "\t.reg .b32 %r<3>;\n\t.reg .pred %p<2>;\n"
                 "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %tid.x;\n"
                 "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 brkpt;\n"
                 "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
refused("a guarded brkpt is refused", ["--sm", "120"],
        GUARDED_BRKPT, 1, "the conditional brkpt is not supported yet")

# A trap guarded at run time is not a guarded BPT: a branch skips it and
# the BPT itself is unguarded.
GUARDED = (".version 9.0\n.target sm_120\n.address_size 64\n"
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
           "\t.reg .b32 %r<2>;\n\t.reg .pred %p<2>;\n"
           "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %tid.x;\n"
           "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 trap;\n"
           "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], GUARDED)
entries = parse_frame(out) if rc == 0 else err
check(rc == 0 and isinstance(entries, list), "a guarded trap compiles", err)
if isinstance(entries, list):
    code = entries[0][1]
    at = bpt_at(code)
    check(len(at) == 1 and guard_bits(code, at[0]) == TRUE_PRED,
          "a guarded trap is never a guarded BPT", [instruction(code, o) for o in at])
    check(at and any(opcode(code, o) == 0x947
                     for o in range(0, at[0], 16)),
          "a branch skips the trap", at and [hex(opcode(code, o))
                                             for o in range(0, at[0], 16)])

# ---- the dry run -------------------------------------------------------------
# The dry run reports the instruction forms a module uses and which of them
# the builder has no lowering for.  It builds nothing, so it answers for a
# module the builder refuses.  The classification is of the opcode, so the
# tests use an opcode the builder can never lower (a made-up one) and
# opcodes it lowers; the day an opcode is added to the builder, no test here
# has to change.
DRY = (HEADER + ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
       "\t.reg .b32 %r<2>;\n"
       "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, 0;\n\tmov.u32 %r2, 0;\n"
       "\tfoo.bar %r1;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], DRY)
check(rc == 0 and err == "", "the dry run of a module succeeds", "rc=%d %s" % (rc, err))
check(not out.startswith(b"NVPTXIMG"), "the dry run writes no code", out[:40])
lines = out.decode(errors="replace").splitlines()
check(lines and lines[0] == "sm 120: instruction forms 4, without a NIR lowering 1",
      "the dry run names the sm and counts the forms", lines[:1])
mov_lines = [l for l in lines if l.startswith("mov.u32 ")]
check(len(mov_lines) == 1 and mov_lines[0].startswith("mov.u32 2 uses, line ") and
      mov_lines[0].endswith("the opcode has a NIR lowering"),
      "the dry run counts the uses of a form", mov_lines)
check(any(l.startswith("foo.bar ") and l.endswith("the opcode has no NIR lowering")
          for l in lines),
      "the dry run names a form the builder cannot lower", lines)
check(any(l.startswith("ld.param.u64 1 use, line ") and
          l.endswith("the opcode has a NIR lowering") for l in lines),
      "the dry run names a form the builder lowers", lines)
check(any(l.startswith("ret 1 use, line ") for l in lines),
      "the dry run names the end of the function", lines)

# A module the builder refuses: the dry run still answers.
rc, out, err = run(["--sm", "120", "--dry"],
                    HEADER + ".visible .entry k()\n{\n\tfoo.bar %r1;\n\tret;\n}\n")
check(rc == 0 and "foo.bar" in out.decode(errors="replace"),
      "the dry run of a module the builder refuses still answers", out[:200])

# The refused module is not lowered: a build of it refuses the form, and the
# report says the opcode has no lowering.
rc, out, err = run(["--sm", "120", "--dry"],
                   HEADER + ".visible .entry k()\n{\n\tfoo.bar %r1;\n\tret;\n}\n")
check("foo.bar" in out.decode(errors="replace") and
      "no NIR lowering" in out.decode(errors="replace"),
      "the dry run says a made-up opcode has no lowering", out[:300])
rc, out, err = run(["--sm", "120"],
                   HEADER + ".visible .entry k()\n{\n\tfoo.bar %r1;\n\tret;\n}\n")
check(rc == 1 and "the instruction foo is not supported" in err,
      "a build refuses the form the dry run reported as unlowered", err)

# More forms than the table starts with, with repeats of the first and the last:
# the counts of the report are the counts of the uses.
MANY = HEADER + ".visible .entry k()\n{\n" + "".join(
    "\tfoo%d.bar %%r1;\n" % i for i in range(100)) + \
    "\tfoo0.bar %r1;\n\tfoo0.bar %r1;\n\tfoo99.bar %r1;\n\tret;\n}\n"
rc, out, err = run(["--sm", "120", "--dry"], MANY)
text = out.decode(errors="replace")
check(rc == 0 and "instruction forms 101," in text and
      "foo0.bar 3 uses" in text and "foo99.bar 2 uses" in text and
      "foo50.bar 1 use," in text,
      "the dry run counts the uses of more forms than the table starts with",
      text[:300])

# The pointer of a stack slot that is shared on one path and global on the
# other (clang -O0): the load through it is refused, never built for one space.
with open(os.path.join(data, "spill_join_clang_o0.ptx")) as f:
    rc, out, err = run(["--sm", "80"], f.read())
check(rc == 1 and "names one state space on one way into this code" in err,
      "a pointer kept in memory with two spaces is refused", err[:200])

# A module that does not parse has no report: the dry run refuses it.
rc, out, err = run(["--sm", "120", "--dry"], HEADER + ".visible .entry k(\n")
check(rc == 1 and out == b"" and err != "",
      "the dry run of a module that does not parse is refused", err)

# A report that cannot be written is an error, not a truncated success.
# (the report is larger than the buffer of stdout, so a write fails before the
# flush at the end)
BIG = HEADER + ".visible .entry k()\n{\n" + "".join(
    "\tfoo%d.bar %%r1;\n" % i for i in range(3000)) + "\tret;\n}\n"
with open("/dev/full", "wb") as full:
    p = subprocess.run([helper, "--sm", "120", "--dry"], input=BIG.encode(),
                       stdout=full, stderr=subprocess.PIPE)
check(p.returncode == 1 and b"cannot write the report" in p.stderr,
      "the dry run reports a report it cannot write", p.stderr)

# The documented limit: the answer is about the opcode, so a form of a
# lowered opcode that a build refuses is reported as lowered.  This pins the
# limitation the README and the man page state.
NOSPACE = HEADER + ".visible .entry k()\n{\n\t.reg .b64 %rd<3>;\n"
NOSPACE += "\t.reg .b32 %r<2>;\n\tld.b32 %r1, [%rd2];\n\tret;\n}\n"
rc, out, err = run(["--sm", "120", "--dry"], NOSPACE)
check(rc == 0 and "ld.b32 1 use" in out.decode(errors="replace") and
      "the opcode has a NIR lowering" in out.decode(errors="replace"),
      "the dry run answers about the opcode of a form", out[:200])
rc, out, err = run(["--sm", "120"], NOSPACE)
check(rc == 1 and "does not name the state space" in err,
      "a build refuses the form the dry run reported as lowered", err)

# The forms clang emits for llama.cpp's kernels reach the dry run (step 4 of
# #2433).  mma.sync carries nine modifiers: more than the parser took before.
MMA = (HEADER + ".visible .entry k()\n{\n\t.reg .f32 %f<9>;\n"
       "\t.reg .b32 %r<5>;\n"
       "\tmma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
       "{%f1, %f2, %f3, %f4}, {%r1, %r2}, {%r3}, {%f5, %f6, %f7, %f8};\n"
       "\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], MMA)
check(rc == 0 and "mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32" in
      out.decode(errors="replace"),
      "the dry run reports the mma.sync form", err[:200])

# The initializer of a module declaration is taken, so the modules of the
# quantized kernels reach the dry run: vset4 is in mmvq, vsub4 in mmvq and
# mmq, trap in the modules that carry the constant tables.
def dry_initializer(name, decls, insn, form, lowered):
    text = (HEADER + ".const .align 1 .b8 kv[4] = {1, 2, 3, 4};\n"
            ".visible .entry k()\n{\n" + decls + "\t" + insn + "\n\tret;\n}\n")
    rc, out, err = run(["--sm", "120", "--dry"], text)
    check(rc == 0 and form in out.decode(errors="replace"), name, err[:200])
    check(any(l.startswith(form + " ") and
              l.endswith("the opcode has a NIR lowering")
              for l in out.decode(errors="replace").splitlines()) == lowered,
          name + ": lowered" if lowered else name + ": not lowered", out[:200])

dry_initializer("the dry run reports the vset4 form", "\t.reg .b32 %r<5>;\n",
                "vset4.u32.u32.ne %r1, %r2, %r3, %r4;", "vset4.u32.u32.ne", True)
dry_initializer("the dry run reports the vsub4 form", "\t.reg .b32 %r<5>;\n",
                "vsub4.u32.u32.u32 %r1, %r2, %r3, %r4;", "vsub4.u32.u32.u32", True)
dry_initializer("the dry run reports the trap form", "", "trap;", "trap", True)

# A build keeps the values of an initializer: the image is version 2, the
# entry line ends with the bytes of the constant data and the data follows
# the code (ptx_launch.h); the report says how many bytes there are.
INIT = (HEADER + ".const .align 1 .b8 kv[4] = {1, 2, 3, 4};\n"
        ".visible .entry k()\n{\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], INIT)
head = out.split(b"\n", 2)
fields = head[1].decode(errors="replace").split(" ") if len(head) > 2 else []
check(rc == 0 and head[0] == b"NVPTXIMG 2" and len(fields) == 7 and
      fields[6] == "4",
      "a build with a table writes image version 2 and the size of the data",
      (rc, out[:60], err[:200]))
check(rc == 0 and out.find(b"\n\x01\x02\x03\x04\n") > 0,
      "the image carries the bytes of the table after the code", out[:60])
rc, js, err = run(["--sm", "120", "--json"], INIT)
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and doc["kernels"][0]["const_bytes"] == 4 and
      doc["abi"]["const_cbuf_index"] == 1 and
      validate(doc, schema) is None,
      "--json reports the constant data and follows the schema", js[:200])
rc, out, err = run(["--sm", "120"], INIT.replace("{1, 2, 3, 4}", "{1, 2, 3, 4, 5}"))
check(rc == 1 and "the array holds" in err,
      "a build refuses more values than elements and says why", err[:200])
rc, out, err = run(["--sm", "120"], HEADER + ".visible .entry k()\n{\n\tret;\n}\n")
check(rc == 0 and out.startswith(b"NVPTXIMG 1\n"),
      "a build with no table stays image version 1", out[:20])

BRX = (HEADER + ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
       "\tbrx.idx %r1, $L_brx_0;\n"
       "$L_brx_0: .branchtargets\n\t$L0,\n\t$L1;\n"
       "$L0:\n\tret;\n$L1:\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], BRX)
check(rc == 0 and "brx.idx" in out.decode(errors="replace"),
      "the dry run reports the brx.idx form", err[:200])
check(any(l.startswith("brx.idx ") and
          l.endswith("the opcode has a NIR lowering")
          for l in out.decode(errors="replace").splitlines()),
      "the dry run reports brx.idx as lowered", out[:200])

# .noreturn stands between the parameter list and the body, so the modules of
# fattn and fattn-mma reach the dry run: ldmatrix and cp.async are behind it.
LDMATRIX = (HEADER + ".func f()\n.noreturn;\n"
            ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
            "\t.reg .b64 %rd<2>;\n"
            "\tldmatrix.sync.aligned.m8n8.x4.b16 "
            "{%r1, %r2, %r3, %r4}, [%rd1];\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], LDMATRIX)
check(rc == 0 and "ldmatrix.sync.aligned.m8n8.x4.b16" in
      out.decode(errors="replace"),
      "the dry run reports the ldmatrix form", err[:200])

CPASYNC = (HEADER + ".func f()\n.noreturn;\n"
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\t.reg .b64 %rd<2>;\n"
           "\tcp.async.cg.shared.global [%r1], [%rd1], 16;\n"
           "\tcp.async.wait_all;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], CPASYNC)
check(rc == 0 and "cp.async.cg.shared.global" in out.decode(errors="replace") and
      "cp.async.wait_all" in out.decode(errors="replace"),
      "the dry run reports the cp.async forms", err[:200])

# ldmatrix lowers to NAK's LDSM through the shared-matrix NIR intrinsic.
LDMATRIX = (HEADER + ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
            "\t.reg .b32 %r<5>;\n\t.shared .align 16 .b8 smem[64];\n"
            "\tld.param.u64 %rd1, [p];\n"
            "\tldmatrix.sync.aligned.m8n8.x4.b16 {%r1, %r2, %r3, %r4}, [smem];\n"
            "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], LDMATRIX)
check(rc == 0 and "ldmatrix.sync.aligned.m8n8.x4.b16" in
      out.decode(errors="replace"),
      "the dry run reports the ldmatrix form", err[:200])
check(any(l.startswith("ldmatrix.sync.aligned.m8n8.x4.b16 ") and
          l.endswith("the opcode has a NIR lowering")
          for l in out.decode(errors="replace").splitlines()),
      "the dry run reports ldmatrix as lowered", out[:200])

# mma lowers to NAK's HMMA and IMMA through the cooperative-matrix intrinsic.
MMA = (HEADER + ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
       "\t.reg .b32 %r<11>;\n\tld.param.u64 %rd1, [p];\n"
       "\tmma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
       "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
       "{%r1, %r2, %r3, %r4};\n"
       "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], MMA)
check(rc == 0 and "mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32" in
      out.decode(errors="replace"),
      "the dry run reports the mma form", err[:200])
check(any(l.startswith("mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 ") and
          l.endswith("the opcode has a NIR lowering")
          for l in out.decode(errors="replace").splitlines()),
      "the dry run reports mma as lowered", out[:200])

# The other two forms of the README's table, compiled through the dry run.
MMA_F16 = (HEADER + ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
           "\t.reg .b32 %r<11>;\n\tld.param.u64 %rd1, [p];\n"
           "\tmma.sync.aligned.m16n8k16.row.col.f16.f16.f16.f16 "
           "{%r1, %r2}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, {%r1, %r2};\n"
           "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], MMA_F16)
check(rc == 0 and "mma.sync.aligned.m16n8k16.row.col.f16.f16.f16.f16" in
      out.decode(errors="replace"),
      "the dry run reports the f16-accumulate mma form", err[:200])
MMA_S8 = (HEADER + ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
          "\t.reg .b32 %r<11>;\n\tld.param.u64 %rd1, [p];\n"
          "\tmma.sync.aligned.m16n8k32.row.col.s32.s8.s8.s32 "
          "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
          "{%r1, %r2, %r3, %r4};\n"
          "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry"], MMA_S8)
check(rc == 0 and "mma.sync.aligned.m16n8k32.row.col.s32.s8.s8.s32" in
      out.decode(errors="replace"),
      "the dry run reports the integer mma form", err[:200])

# A call of our libdevice: the module declares it .extern, the libdevice
# (a PTX module, compiled from lib/cuda-native/libdevice) defines it.
LIB_CALL = (HEADER + ".extern .func (.param .b32 func_retval0) __nv_min "
            "(.param .b32 __nv_min_param_0, .param .b32 __nv_min_param_1);\n"
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
            "\t.reg .b32 %r<6>;\n\tld.param.u64 %rd1, [p];\n"
            "\tmov.b32 %r1, 5;\n\tmov.b32 %r2, 7;\n\t{\n"
            "\t.param .b32 param0;\n\t.param .b32 param1;\n"
            "\t.param .b32 retval0;\n"
            "\tst.param.b32 [param1], %r2;\n\tst.param.b32 [param0], %r1;\n"
            "\tcall.uni (retval0), __nv_min, (param0, param1);\n"
            "\tld.param.b32 %r3, [retval0];\n\t}\n"
            "\tst.global.b32 [%rd1], %r3;\n\tret;\n}\n")
LIB = os.path.join(data, "libdevice", "min.ptx")
rc, out, err = run(["--sm", "120"], LIB_CALL)
check(rc == 1 and "has no body" in err,
      "a libdevice call without the libdevice is refused", err[:200])
rc, out, err = run(["--sm", "120", "--libdevice", LIB], LIB_CALL)
check(rc == 0 and out.startswith(b"NVPTXIMG 1"),
      "the libdevice call resolves against our libdevice", err[:200])
rc, out, err = run(["--sm", "120", "--dry", "--libdevice", LIB], LIB_CALL)
check(rc == 0 and "not in the module or the libdevice" not in err,
      "the dry run finds the call in the libdevice", err[:200])
rc, out, err = run(["--sm", "120", "--dry", "--libdevice", LIB],
                   LIB_CALL.replace("__nv_min", "__nv_nope"))
check(rc == 0 and
      "warning: the call of __nv_nope is not in the module or the libdevice"
      in err and "1 call cannot be linked" in err,
      "the dry run names a call the libdevice does not define, once",
      err[:200])

# The declarations a linked function names are copied with it.
LIB_TAB = os.path.join(data, "libdevice", "tab.ptx")
TAB_CALL = (HEADER + ".extern .func (.param .b32 func_retval0) __nv_tab "
            "(.param .b32 __nv_tab_param_0);\n"
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
            "\t.reg .b32 %r<6>;\n\tld.param.u64 %rd1, [p];\n"
            "\tmov.b32 %r1, 5;\n\t{\n\t.param .b32 param0;\n"
            "\t.param .b32 retval0;\n"
            "\tst.param.b32 [param0], %r1;\n"
            "\tcall.uni (retval0), __nv_tab, (param0);\n"
            "\tld.param.b32 %r2, [retval0];\n\t}\n"
            "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--libdevice", LIB_TAB], TAB_CALL)
check(rc == 0 and out.startswith(b"NVPTXIMG 2"),
      "the declarations of a linked function are copied with it and its "
      "table is compiled", err[:200])

# The dry run follows the calls of the linked functions, once each.
LIB_CALLS = os.path.join(data, "libdevice", "calls.ptx")
A_CALL = (HEADER + ".extern .func (.param .b32 func_retval0) __nv_a "
          "(.param .b32 __nv_a_param_0);\n"
          ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
          "\t.reg .b32 %r<6>;\n\tld.param.u64 %rd1, [p];\n"
          "\tmov.b32 %r1, 5;\n\t{\n\t.param .b32 param0;\n"
          "\t.param .b32 retval0;\n"
          "\tst.param.b32 [param0], %r1;\n"
          "\tcall.uni (retval0), __nv_a, (param0);\n"
          "\tld.param.b32 %r2, [retval0];\n\t}\n"
          "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120", "--dry", "--libdevice", LIB_CALLS], A_CALL)
check(rc == 0 and err.count("the call of __nv_b") == 1,
      "the dry run follows the calls of the linked functions, once",
      err[:200])

# The SM is checked before the report: a dry run of an unknown SM is refused,
# so the report cannot name an SM the schema does not take.
rc, out, err = run(["--sm", "10", "--dry", "--json"], DRY)
check(rc == 1 and out == b"" and "the SM 10 is not known" in err,
      "a dry run of an unknown SM is refused", "rc=%d %r" % (rc, err))

# The JSON of the dry run.
rc, js, err = run(["--sm", "120", "--dry", "--json"], DRY)
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and doc.get("schema_version") == 1 and doc.get("sm") == 120,
      "the dry run --json has the schema version and the sm", js[:120])
dry_schema = json.load(open(os.path.join(data, "..", "..",
                                         "nvptx-compile.dry.schema.json")))
check(validate(doc, dry_schema) is None, "the dry run --json follows its schema",
      validate(doc, dry_schema))
forms = {f["name"]: f for f in doc.get("forms", [])}
check(forms.get("mov.u32", {}).get("count") == 2 and
      forms.get("mov.u32", {}).get("lowered") is True and
      forms.get("foo.bar", {}).get("lowered") is False and
      doc.get("unlowered_forms") == 1,
      "the dry run --json names the forms and the unlowered ones", doc)


def described(schema, path="$"):
    """Every property of a schema says what it is (the dry report is read by
    people who did not write it)."""
    for k, v in schema.get("properties", {}).items():
        if not v.get("description"):
            return path + "." + k + " has no description"
        e = described(v, path + "." + k)
        if e:
            return e
    if isinstance(schema.get("items"), dict):
        return described(schema["items"], path + "[]")
    return None


check(described(dry_schema) is None, "every property of the dry schema says what it is",
      described(dry_schema))

# The address of an initialized object that the builder can no longer follow.
# A table is constant data, read through the constant buffer of the launch; an
# access through an address that may be the address of a table, made where the
# builder does not know which one, would read global memory at an offset and run
# with a wrong value.  It is refused, with the register named.  The accesses the
# builder follows (a mov and an add of an offset, a loop, ld.const) still build.
TABLES = (HEADER + ".const .align 4 .b32 ta[4] = {1, 2, 3, 4};\n"
          ".const .align 4 .b32 tb[4] = {5, 6, 7, 8};\n")


def table_kernel(body):
    return (TABLES + ".visible .entry k(.param .u64 p, .param .u32 c)\n{\n"
            "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<4>;\n\t.reg .pred %p<3>;\n"
            "\tld.param.u64 %rd1, [p];\n\tcvta.to.global.u64 %rd1, %rd1;\n"
            "\tld.param.u32 %r1, [c];\n\tsetp.ne.u32 %p1, %r1, 0;\n" + body +
            "\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n")


SELECT = ("\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n"
          "\tselp.u64 %rd4, %rd2, %rd3, %p1;\n")
CONST_REFUSAL = "may be the address of an initialized object"
for what, body in (
        ("a select of two tables, read with ld.global",
         SELECT + "\tld.global.u32 %r2, [%rd4+4];\n"),
        ("a select of two tables, read through the generic address",
         SELECT + "\tld.u32 %r2, [%rd4+4];\n"),
        ("a select of two tables, moved and read with ld.global",
         SELECT + "\tmov.u64 %rd5, %rd4;\n\tld.global.u32 %r2, [%rd5];\n"),
        ("a select of two tables, indexed and read with ld.global",
         SELECT + "\tcvt.u64.u32 %rd6, %r1;\n\tshl.b64 %rd6, %rd6, 2;\n"
         "\tadd.u64 %rd5, %rd4, %rd6;\n\tld.global.u32 %r2, [%rd5];\n")):
    rc, out, err = run(["--sm", "120"], table_kernel(body))
    # A generic access is refused before, for it names no space at all.
    want = ("does not name the state space" if "generic" in what else CONST_REFUSAL)
    check(rc == 1 and want in err, "refusal: " + what, (rc, err[:200]))

rc, out, err = run(["--sm", "120"], table_kernel(
    "\tmov.u32 %r2, 0;\n" + SELECT + "\tst.global.u64 [%rd1+8], %rd4;\n"))
check(rc == 1 and "may hold the address of an initialized object" in err,
      "refusal: the address of a table is stored to global memory", (rc, err[:200]))

for what, body in (
        ("a table read at an offset the builder follows",
         "\tmov.u64 %rd2, ta;\n\tadd.u64 %rd2, %rd2, 8;\n"
         "\tld.global.u32 %r2, [%rd2];\n"),
        ("a table read in a loop",
         "\tmov.u64 %rd4, ta;\n\tmov.u32 %r3, 0;\n\tmov.u32 %r2, 0;\n"
         "LOOP:\n\tld.global.u32 %r2, [%rd4];\n\tadd.u64 %rd4, %rd4, 4;\n"
         "\tadd.u32 %r3, %r3, 1;\n\tsetp.lt.u32 %p2, %r3, 3;\n\t@%p2 bra LOOP;\n"),
        ("a select of two tables read with ld.const",
         SELECT + "\tld.const.u32 %r2, [%rd4+4];\n")):
    rc, out, err = run(["--sm", "120"], table_kernel(body))
    check(rc == 0, "a build: " + what, (rc, err[:200]))

# The address of a parameter of the kernel (mov of its name, cvta.param) is an
# offset into constant buffer 0, which no global access reads.  clang takes the
# address of a by-value parameter and selects between it and a global pointer:
# an access through it that the builder cannot follow is refused, never built as
# a global load at the offset.
PARAM_KERNEL = (HEADER + ".visible .entry k(.param .u64 g, .param .align 8 .b8 s[16], "
                ".param .u32 c, .param .u64 out)\n{\n\t.reg .pred %p<4>;\n"
                "\t.reg .b32 %r<9>;\n\t.reg .b64 %rd<20>;\n"
                "\tld.param.u64 %rd1, [g];\n\tmov.b64 %rd2, s;\n"
                "\tadd.s64 %rd3, %rd2, 8;\n\tcvta.param.u64 %rd4, %rd3;\n"
                "\tld.param.u32 %r1, [c];\n\tsetp.eq.u32 %p1, %r1, 0;\n")
PARAM_END = "\tld.param.u64 %rd7, [out];\n\tst.global.b64 [%rd7], %rd6;\n\tret;\n}\n"
for what, body in (
        ("a select of a global pointer and the address of a parameter",
         "\tselp.b64 %rd5, %rd1, %rd4, %p1;\n\tld.global.b64 %rd6, [%rd5];\n"),
        ("the address of a parameter read as a global address",
         "\tld.global.b64 %rd6, [%rd4];\n"),
        ("the address of a parameter moved and read as a global address",
         "\tmov.b64 %rd5, %rd4;\n\tld.global.b64 %rd6, [%rd5];\n")):
    rc, out, err = run(["--sm", "80"], PARAM_KERNEL + body + PARAM_END)
    check(rc == 1 and ("parameter" in err), "refusal: " + what, (rc, err[:240]))
for what, body in (
        ("the address of a parameter turned into a global address by cvta",
         "\tcvta.to.global.u64 %rd5, %rd4;\n\tld.global.b64 %rd6, [%rd5];\n"),
        ("the address of a parameter turned into a global address, selected",
         "\tcvta.to.global.u64 %rd5, %rd4;\n\tselp.b64 %rd5, %rd5, %rd1, %p1;\n"
         "\tld.global.b64 %rd6, [%rd5];\n"),
        ("the address of a parameter read as a shared address",
         "\tld.shared.b64 %rd6, [%rd4];\n"),
        ("the address of a parameter read as a local address",
         "\tld.local.b64 %rd6, [%rd4];\n")):
    rc, out, err = run(["--sm", "80"], PARAM_KERNEL + body + PARAM_END)
    check(rc == 1 and "parameter" in err, "refusal: " + what, (rc, err[:240]))
rc, out, err = run(["--sm", "80"], PARAM_KERNEL + "\tld.param.b64 %rd6, [s+8];\n" + PARAM_END)
check(rc == 0, "a build: a by-value parameter read with ld.param", (rc, err[:200]))
# clang reads the fields of a by-value parameter through its address with
# ld.param: that is the parameter space read through the address of a
# parameter, which is right, and it still builds.
rc, out, err = run(["--sm", "80"], PARAM_KERNEL + "\tselp.b64 %rd5, %rd2, %rd2, %p1;\n"
                   "\tld.param.b64 %rd6, [%rd5+8];\n" + PARAM_END)
check(rc == 0, "a build: ld.param through the address of a parameter, selected",
      (rc, err[:200]))
rc, out, err = run(["--sm", "80"], PARAM_KERNEL + "\tld.param.b64 %rd6, [%rd2+8];\n" + PARAM_END)
check(rc == 0, "a build: ld.param through the address of a parameter (mov of its name)",
      (rc, err[:200]))

# The fences survive to the final code.  The test reads the code NAK emits
# (NAK_DEBUG=print lists the final instructions, each with its delay): a fence
# that builds with status 0 and leaves no MEMBAR in it is a fence lost without
# a word.  Nothing but the fence stands between the two accesses.
ALL_SMS = [50, 52, 53, 60, 61, 62, 70, 72, 75, 80, 86, 87, 89, 90, 100, 101,
           103, 110, 120, 121]
SCOPE_WIDTH = {"cta": 0, "gpu": 1, "sys": 2}
MEMBAR_RE = re.compile(r"\bmembar\.\S*?\.(cta|gpu|sys)\b")
STORE_RE = re.compile(r"\bst\.global\b")
ATOM_RE = re.compile(r"\batom\.")


def final_code(sm, text):
    """The status and the final instructions of a module at one SM."""
    rc, lines, _ = final_code_err(sm, text)
    return rc, lines


def final_code_err(sm, text):
    """final_code, and the diagnostic the compiler printed (-1 on a timeout)."""
    env = dict(os.environ, NAK_DEBUG="print")
    try:
        p = subprocess.run([helper, "--sm", str(sm)], input=text.encode(),
                           capture_output=True, env=env, timeout=120)
    except subprocess.TimeoutExpired:
        return -1, [], "timed out"
    err = p.stderr.decode(errors="replace")
    return (p.returncode, [ln.strip() for ln in err.splitlines() if "// delay=" in ln],
            err)


def positions(lines, regex):
    """The index of each line of the final code that the pattern matches."""
    return [i for i, ln in enumerate(lines) if regex.search(ln)]


def membars(lines):
    """(index, scope) of each MEMBAR of the final code."""
    found = []
    for i, ln in enumerate(lines):
        m = MEMBAR_RE.search(ln)
        if m:
            found.append((i, m.group(1)))
    return found


def fence_between(lines, first, second, asked):
    """Is there a MEMBAR of the asked scope or wider between the two indexes?"""
    return any(first < i < second and SCOPE_WIDTH[s] >= SCOPE_WIDTH[asked]
               for i, s in membars(lines))


def fence_pre(sm):
    return (".version 9.0\n.target sm_%d\n.address_size 64\n" % sm + ENTRY +
            "\tld.param.u64 %rd1, [p];\n\tcvta.to.global.u64 %rd1, %rd1;\n"
            "\tst.global.u32 [%rd1], 1;\n")


FENCE_POST = "\tst.global.u32 [%rd1+4], 2;\n\tret;\n}\n"
FENCE_FORMS = [(op, scope) for op in ("membar.%s", "fence.sc.%s", "fence.acq_rel.%s",
                                      "fence.acquire.%s", "fence.release.%s")
               for scope in ("cta", "gpu", "sys")]
for sm in ALL_SMS:
    for op, scope in FENCE_FORMS:
        text = op % ("gl" if (op.startswith("membar") and scope == "gpu") else scope)
        rc, lines = final_code(sm, fence_pre(sm) + "\t" + text + ";\n" + FENCE_POST)
        stores = positions(lines, STORE_RE)
        check(rc == 0 and len(stores) == 2 and
              fence_between(lines, stores[0], stores[1], scope),
              "SM %d: %s stands between the two stores, of its scope or wider" %
              (sm, text), "rc=%d stores=%s membars=%s" % (rc, stores, membars(lines)))

# Two fences with a store between them: both survive.
for sm in ALL_SMS:
    rc, lines = final_code(sm, fence_pre(sm) + "\tmembar.gl;\n"
                           "\tst.global.u32 [%rd1+8], 3;\n\tmembar.sys;\n" + FENCE_POST)
    check(rc == 0 and len(membars(lines)) >= 2,
          "SM %d: two fences with a store between them leave two MEMBAR" % sm,
          "rc=%d membars=%s" % (rc, membars(lines)))

# The fences of an atomic: a release one before it, an acquire one after it, of
# the scope the atomic names or wider.
ATOM_FORMS = [("release", True, False), ("acquire", False, True),
              ("acq_rel", True, True)]
for sm in ALL_SMS:
    for sem, before, after in ATOM_FORMS:
        for scope in ("gpu", "sys"):
            text = fence_pre(sm) + ("\tatom.%s.%s.global.add.u32 %%r1, [%%rd1+4], 1;\n"
                                    "%s\tret;\n}\n" %
                                    (sem, scope,
                                     "\tst.global.u32 [%rd1+8], 2;\n" if after else ""))
            rc, lines = final_code(sm, text)
            first = positions(lines, STORE_RE)[0:1]
            atom = positions(lines, ATOM_RE)
            last = positions(lines, STORE_RE)[-1:] if after else []
            ok_before = (not before) or (first and atom and
                                         fence_between(lines, first[0], atom[0], scope))
            ok_after = (not after) or (last and atom and
                                       fence_between(lines, atom[-1], last[0], scope))
            check(rc == 0 and atom and ok_before and ok_after,
                  "SM %d: atom.%s.%s keeps its fence%s of the scope or wider" %
                  (sm, sem, scope, "s" if before and after else ""),
                  "rc=%d atom=%s membars=%s" % (rc, atom, membars(lines)))

# Nothing with an effect vanishes.  Every module of the corpus (tests/data/*.ptx)
# is built at SM 120 and at the SM it targets; for each kind of instruction with
# an effect that the PTX has, the final code has one of that kind.  A module the
# compiler refuses on purpose is named here and must stay refused.
REFUSED_ON_PURPOSE = {"spill_join_clang_o0.ptx": "names one state space on one way"}
EFFECTS = (
    ("a store to global or shared memory",
     r"^\s*(@\S+\s+)?st(\.\w+)*\.(global|shared)\b", r"\bst\.(global|shared)\b"),
    ("an atom or a red", r"^\s*(@\S+\s+)?(atom|red)\b", r"\b(atom|red)\."),
    ("a fence", r"^\s*(@\S+\s+)?(membar|fence)\b", r"\bmembar\."),
    ("a barrier", r"^\s*(@\S+\s+)?(bar|barrier)\.sync\b", r"\bbar\.sync\b"),
    ("a trap", r"^\s*(@\S+\s+)?trap\b", r"\bbpt\.trap\b"),
    ("a nanosleep", r"^\s*(@\S+\s+)?nanosleep\b", r"\bnanosleep\b"),
)


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


corpus = sorted(n for n in os.listdir(data) if n.endswith(".ptx"))
check(len(corpus) >= 10, "the corpus of tests/data has its modules", str(corpus))
for name in corpus:
    text = read(name).decode()
    code = strip_comments(text)
    target = re.search(r"^\.target\s+sm_(\d+)", code, re.M)
    for sm in sorted({120, int(target.group(1)) if target else 120}):
        rc, lines, err = final_code_err(sm, text)
        if name in REFUSED_ON_PURPOSE:
            check(rc == 1 and REFUSED_ON_PURPOSE[name] in err,
                  "SM %d: %s stays refused, with its diagnostic" % (sm, name),
                  "rc=%d %s" % (rc, err.splitlines()[:1]))
            continue
        check(rc == 0, "SM %d: %s builds" % (sm, name), "rc=%d" % rc)
        final = "\n".join(lines)
        for what, src, dst in EFFECTS:
            if re.search(src, code, re.M):
                check(re.search(dst, final) is not None,
                      "SM %d: %s of %s is in the final code" % (sm, what, name),
                      "no line of the final code matches %s (%d lines)" % (dst, len(lines)))

# The other ways the address of a table could get away from the builder, each
# refused or followed to the end: passed to a function, returned by one, stored
# to shared, global or local memory and loaded again, put in the initializer of
# a table, taken apart into halves, masked.
ID_FUNC = (".func (.param .b64 func_retval0) idf(.param .b64 a)\n{\n"
           "\t.reg .b64 %rd<3>;\n\tld.param.b64 %rd1, [a];\n"
           "\tst.param.b64 [func_retval0+0], %rd1;\n\tret;\n}\n")
TAB_FUNC = (".func (.param .b64 func_retval0) gettab()\n{\n\t.reg .b64 %rd<3>;\n"
            "\tmov.u64 %rd1, ta;\n\tst.param.b64 [func_retval0+0], %rd1;\n\tret;\n}\n")
CALL_ID = ("\tmov.u64 %rd2, ta;\n\t{\n\t.param .b64 param0;\n\t.param .b64 retval0;\n"
           "\tst.param.b64 [param0+0], %rd2;\n\tcall.uni (retval0), idf, (param0);\n"
           "\tld.param.b64 %rd4, [retval0+0];\n\t}\n\tld.global.u32 %r2, [%rd4];\n")
CALL_GET = ("\t{\n\t.param .b64 retval0;\n\tcall.uni (retval0), gettab, ();\n"
            "\tld.param.b64 %rd4, [retval0+0];\n\t}\n\tld.global.u32 %r2, [%rd4];\n")


def kernel_with(funcs, body, decls=""):
    return (TABLES + funcs + ".visible .entry k(.param .u64 p, .param .u32 c)\n{\n"
            "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<8>;\n\t.reg .pred %p<3>;\n" + decls +
            "\tld.param.u64 %rd1, [p];\n\tcvta.to.global.u64 %rd1, %rd1;\n"
            "\tld.param.u32 %r1, [c];\n\tsetp.ne.u32 %p1, %r1, 0;\n" + body +
            "\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n")


for what, funcs, body, decls, want in (
        ("the address of a table passed to a function", ID_FUNC, CALL_ID, "",
         "passed to a function"),
        ("the address of a table returned by a function", TAB_FUNC, CALL_GET, "",
         "passed to a function"),
        ("the address of a table stored to shared memory", "",
         "\tmov.u64 %rd2, ta;\n\tst.shared.u64 [sh], %rd2;\n\tld.shared.u64 %rd4, [sh];\n"
         "\tld.global.u32 %r2, [%rd4];\n", "\t.shared .align 8 .b8 sh[8];\n",
         "may hold the address"),
        ("the address of a table stored to global memory by an atomic", "",
         "\tmov.u64 %rd2, ta;\n\tatom.global.exch.b64 %rd5, [%rd1+16], %rd2;\n"
         "\tmov.u32 %r2, 0;\n", "", "may hold the address"),
        ("the address of a table stored as a vector", "",
         "\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n"
         "\tst.global.v2.u64 [%rd1+16], {%rd2, %rd3};\n\tmov.u32 %r2, 0;\n", "",
         "may hold the address"),
        ("the address of a table taken apart and put together", "",
         "\tmov.u64 %rd2, ta;\n\tmov.b64 {%r4, %r5}, %rd2;\n\tmov.b64 %rd6, {%r4, %r5};\n"
         "\tld.global.u32 %r2, [%rd6];\n", "", CONST_REFUSAL),
        ("the address of a table cut to 32 bits and widened", "",
         "\tmov.u64 %rd2, ta;\n\tcvt.u32.u64 %r4, %rd2;\n\tcvt.u64.u32 %rd6, %r4;\n"
         "\tld.global.u32 %r2, [%rd6];\n", "", CONST_REFUSAL),
        ("the address of a table masked", "",
         "\tmov.u64 %rd2, ta;\n\tand.b64 %rd6, %rd2, 0xffffffff;\n"
         "\tld.global.u32 %r2, [%rd6];\n", "", CONST_REFUSAL)):
    rc, out, err = run(["--sm", "120"], kernel_with(funcs, body, decls))
    check(rc == 1 and want in err, "refusal: " + what, (rc, err[:240]))

# The initializer of a table holds the address of another: not represented, and
# refused with the object named, never zero filled.
rc, out, err = run(["--sm", "120"], TABLES + ".const .align 8 .u64 ptrs[2] = {ta, tb};\n"
                   ".visible .entry k()\n{\n\tret;\n}\n")
check(rc == 1 and "ptrs" in err, "refusal: a table of pointers to tables names the "
      "object", (rc, err[:240]))

# Through local memory the builder follows the address: it either reads the table
# with a constant load or refuses; it never builds a global load of the offset.
rc, lines = final_code(120, kernel_with(
    "", "\tmov.u64 %rd2, ta;\n\tst.local.u64 [sp], %rd2;\n\tld.local.u64 %rd4, [sp];\n"
        "\tld.global.u32 %r2, [%rd4];\n", "\t.local .align 8 .b8 sp[8];\n"))
check(rc == 1 or (rc == 0 and any("ldc" in ln for ln in lines) and
                  not any("ld.global" in ln for ln in lines)),
      "the address of a table stored to local memory and loaded is followed (a "
      "constant load) or refused", "rc=%d lines=%d" % (rc, len(lines)))

# An initialized .global object is a table as well; red stores a value as an
# atom does; a compare of two table addresses is a truth value, not an address.
GTAB = (HEADER + ".global .align 4 .b32 ga[4] = {1, 2, 3, 4};\n"
        ".global .align 4 .b32 gb[4] = {5, 6, 7, 8};\n")
rc, out, err = run(["--sm", "120"], kernel_with("", "\tmov.u64 %rd2, ga;\n\tmov.u64 %rd3, gb;\n"
                   "\tselp.u64 %rd4, %rd2, %rd3, %p1;\n\tld.global.u32 %r2, [%rd4];\n"
                   ).replace(TABLES, GTAB))
check(rc == 1 and CONST_REFUSAL in err,
      "refusal: a select of two initialized .global objects, read with ld.global",
      (rc, err[:200]))
rc, out, err = run(["--sm", "120"], kernel_with("", "\tmov.u64 %rd2, ta;\n"
                   "\tred.global.add.u64 [%rd1+16], %rd2;\n\tmov.u32 %r2, 0;\n"))
check(rc == 1 and "may hold the address" in err,
      "refusal: the address of a table is the value of a red", (rc, err[:200]))
rc, out, err = run(["--sm", "120"], kernel_with("", SELECT +
                   "\tsetp.eq.u64 %p2, %rd4, %rd2;\n\tselp.u32 %r2, 1, 0, %p2;\n"))
check(rc == 0, "a build: a compare of two table addresses is stored as a truth value",
      (rc, err[:200]))

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(0 if bad == 0 else 1)
