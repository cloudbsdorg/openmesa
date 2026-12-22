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
import struct
import subprocess
import sys

helper, data = sys.argv[1], sys.argv[2]
ok = bad = 0

NAME_MAX = 256
ENTRY_MAX_BYTES = 16 * 1024 * 1024
MAX_ENTRIES = 4096
GPRS_MAX = 255
GIB = 1 << 30  # the most shared or local bytes an entry names, libcuda's cap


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




def abi_limits():
    """The limits and offsets of the launch, as the compiler reports them in
    the abi of --json: the one place they are written.  The limits of the
    answer that are not in it (NAME_MAX, ENTRY_MAX_BYTES, MAX_ENTRIES, GPRS_MAX
    and GIB above) are those of libcuda's cuda_code_parse, mirrored by hand."""
    rc, js, err = run(["--sm", "120", "--json"],
                      ".version 9.0\n.target sm_70\n.address_size 64\n"
                      ".visible .entry k()\n{\n\tret;\n}\n")
    if rc != 0 or b'"abi"' not in js:
        print("not ok - the compiler cannot report its abi: rc=%d %s" % (rc, err))
        sys.exit(1)
    return json.loads(js)["abi"]


ABI = abi_limits()
MODDATA_MAX_BYTES = ABI["moddata_max_bytes"]
MODDATA_MAX_VARS = ABI["moddata_max_vars"]
MODDATA_MAX_ALIGN = ABI["moddata_max_align"]
CONST_MAX_BYTES = ABI["max_const_bytes"]
MODDATA_OFFSET = ABI["moddata_offset"]
MODDATA_MAX_INIT = ABI["moddata_max_init"]

# The schema repeats the limits of the compiler: they must be the same.
_schema = json.load(open(os.path.join(data, "..", "..", "nvptx-compile.schema.json")))
_md = _schema["properties"]["module_data"]["properties"]
check(_md["bytes"]["maximum"] == MODDATA_MAX_BYTES and
      _md["align"]["maximum"] == MODDATA_MAX_ALIGN and
      _md["vars"]["maxItems"] == MODDATA_MAX_VARS and
      _md["vars"]["items"]["properties"]["name"]["maxLength"] == ABI["moddata_max_name"],
      "the schema has the limits of the module data region the compiler reports")


class Reader:
    """The bytes of an answer and the place libcuda has read up to."""

    def __init__(self, out):
        self.out = out
        self.pos = 0

    def line(self):
        i = self.out.find(b"\n", self.pos)
        if i < 0:
            return None
        t = self.out[self.pos:i].decode(errors="replace")
        self.pos = i + 1
        return t

    def take(self, n):
        """n bytes and the line feed after them, or None."""
        end = self.pos + n
        if n < 0 or n > len(self.out) - self.pos - 1 or \
                self.out[end:end + 1] != b"\n":
            return None
        data = self.out[self.pos:end]
        self.pos = end + 1
        return data


def numbers(fields):
    return all(x.isascii() and x.isdigit() for x in fields)


def parse_var(rd, names, end, total):
    """One var line and its bytes: (name, offset, size, init) or a reason."""
    t = rd.line()
    f = t.split(" ") if t is not None else []
    if len(f) != 5 or f[0] != "var" or not numbers(f[2:]):
        return "bad var line: %s" % t
    name = f[1]
    off, size, ninit = (int(x) for x in f[2:])
    if (len(name) >= NAME_MAX or name in names or size == 0 or off < end or
            off + size > total or ninit not in (0, size)):
        return "var out of range: " + t
    init = rd.take(ninit) if ninit else None
    if ninit and init is None:
        return "shorter than the var says"
    names.add(name)
    return (name, off, size, init)


def parse_module(rd, t):
    """The module line and its var lines: (bytes, align, vars) or a reason."""
    f = t.split(" ")
    if len(f) != 4 or not numbers(f[1:]):
        return "bad module line: " + t
    total, align, nvars = (int(x) for x in f[1:])
    if (nvars == 0 or nvars > MODDATA_MAX_VARS or total == 0 or
            total > MODDATA_MAX_BYTES or align == 0 or align & (align - 1) or
            align > MODDATA_MAX_ALIGN):
        return "module line out of range: " + t
    vars_, names, end = [], set(), 0
    for _ in range(nvars):
        v = parse_var(rd, names, end, total)
        if isinstance(v, str):
            return v
        vars_.append(v)
        end = v[1] + v[2]
    return (total, align, vars_)


def parse_consts(rd, t, names):
    """The consts line and its cvar lines: [(name, offset, size)] or a reason."""
    f = t.split(" ")
    if len(f) != 2 or not numbers(f[1:]) or not 0 < int(f[1]) <= MODDATA_MAX_VARS:
        return "bad consts line: " + t
    cvars, end = [], 0
    for _ in range(int(f[1])):
        c = rd.line()
        g = c.split(" ") if c is not None else []
        if len(g) != 4 or g[0] != "cvar" or not numbers(g[2:]):
            return "bad cvar line: %s" % c
        off, size = int(g[2]), int(g[3])
        if (len(g[1]) >= NAME_MAX or g[1] in names or size == 0 or off < end or
                off + size > CONST_MAX_BYTES):
            return "cvar out of range: " + c
        names.add(g[1])
        cvars.append((g[1], off, size))
        end = off + size
    return cvars


def parse_entry(rd, version, t):
    """One entry line, its code and constant data, or a reason."""
    f = t.split(" ")
    if len(f) != (7 if version == 2 else 6) or f[0] != "entry":
        return "bad entry line: " + t
    name = f[1]
    if not numbers(f[2:]):
        return "bad entry line: " + t
    n, gprs, shared, local = (int(x) for x in f[2:6])
    const = int(f[6]) if version == 2 else 0
    if (len(name) >= NAME_MAX or n == 0 or n > ENTRY_MAX_BYTES or
            gprs > GPRS_MAX or shared > GIB or local > GIB or
            const > CONST_MAX_BYTES):
        return "entry out of range: " + t
    code = rd.take(n)
    if code is None:
        return "shorter than the entry says"
    cdata = rd.take(const) if version == 2 else b""
    if cdata is None:
        return "shorter than the entry's constant data says"
    return (name, code, gprs, shared, local, cdata)


def parse_entries(rd, version, t):
    entries = []
    while t != "end":
        if t is None:
            return "no end line"
        e = parse_entry(rd, version, t)
        if isinstance(e, str):
            return e
        if len(entries) >= MAX_ENTRIES:
            return "too many kernels"
        entries.append(e)
        t = rd.line()
    return entries


def parse_image(out):
    """libcuda's cuda_code_parse, version 1 and 2: a dict with the version,
    the module data region (bytes, align, [(name, offset, size, init)]) and
    the entries [(name, code, gprs, shared, local, const)], or a string that
    says why libcuda would refuse the answer."""
    rd = Reader(out)
    head = rd.line()
    if head not in ("NVPTXIMG 1", "NVPTXIMG 2"):
        return "does not start with NVPTXIMG 1 or NVPTXIMG 2"
    version = int(head[-1])
    module, consts = (0, 1, []), []
    t = rd.line()
    if t is not None and t.startswith("module "):
        module = parse_module(rd, t) if version == 2 else \
            "a module line in a version 1 answer"
        if isinstance(module, str):
            return module
        t = rd.line()
    if t is not None and t.split(" ")[0] == "consts":
        consts = parse_consts(rd, t, {v[0] for v in module[2]}) if version == 2 else \
            "a consts line in a version 1 answer"
        if isinstance(consts, str):
            return consts
        t = rd.line()
    entries = parse_entries(rd, version, t)
    if isinstance(entries, str):
        return entries
    if rd.pos != len(out):
        return "bytes after the end line"
    if consts and any(len(e[5]) < consts[-1][1] + consts[-1][2] for e in entries):
        return "a cvar is past the constant data of an entry"
    return {"version": version, "module": module, "consts": consts,
            "entries": entries}


def parse_frame(out):
    """The entries of an answer as (name, code, gprs, shared, local), or the
    reason libcuda would refuse it."""
    img = parse_image(out)
    if isinstance(img, str):
        return img
    return [e[:5] for e in img["entries"]]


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
    ("reduce_part.ptx", {"_Z12reduce_partPKfPfi": (20, 0, 0)}),
    ("loop_sum.ptx", {"loop_sum": (12, 0, 0)}),
    ("shared_local.ptx", {"shared_local": (8, 256, 16)}),
    ("reduce_sum.ptx", {"_Z10reduce_sumPKfPfi": (20, 1024, 0),
                        "_Z14reduce_max_i32PKiPii": (20, 0, 0)}),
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
    check(doc.get("schema_version") == 5 and doc.get("sm") == 120,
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
refused("a fence at the system scope", ["--sm", "120"],
        HEADER + ".visible .entry k()\n{\n\tmembar.sys;\n\tret;\n}\n", 1,
        "NIR has no system scope")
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
good_doc["schema_version"] += 1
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


# The relative offset of a BRA (sm70_encode.rs: target ip - ip - 4, the ips in
# words of 32 bits).  The field is bits 34 to 81; from sm_100 its low 8 bits
# are bits 16 to 23 and the rest is bits 34 to 81 above them.  A branch to the
# instruction before it is the offset of one instruction and the 4 words.
BRA_SELF_OFFSET = -2 * 4
BRA_FIRST_SPLIT_SM = 100


def bra_offset(code, off, sm):
    w = int.from_bytes(code[off:off + 16], "little")
    high = (w >> 34) & ((1 << 48) - 1)
    if sm >= BRA_FIRST_SPLIT_SM:
        value, bits = ((w >> 16) & 0xff) | (high << 8), 56
    else:
        value, bits = high, 48
    return value - (1 << bits) if value >> (bits - 1) else value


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
    check(len(code) == 32 and bra_offset(code, 16, sm) == BRA_SELF_OFFSET,
          "the branch after the trap goes back to the BPT on sm_%d" % sm,
          len(code) == 32 and bra_offset(code, 16, sm))

# The targets below sm_75 have no trap in their encoders: a module with a trap
# or a brkpt is refused by name, where the back end would stop on it.
for sm in (50, 70):
    for insn in ("trap", "brkpt"):
        refused("%s on sm_%d is refused" % (insn, sm), ["--sm", str(sm)],
                (".version 9.0\n.target sm_%d\n.address_size 64\n" % sm +
                 ".visible .entry k()\n{\n\t%s;\n\tret;\n}\n" % insn), 1,
                "the instruction %s has no encoding on sm_%d: compile for "
                "sm_75 or above (--sm 75)" % (insn, sm))
# The first target that has it takes the module.
rc, out, err = run(["--sm", "75"], trap_module(75))
check(rc == 0, "trap compiles for sm_75, the first target that has it", err)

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

# The refused module: the report says the form has no lowering, and a build of
# the same module refuses that form by name.
UNLOWERED = HEADER + ".visible .entry k()\n{\n\tfoo.bar %r1;\n\tret;\n}\n"
rc, out, err = run(["--sm", "120", "--dry"], UNLOWERED)
foo_lines = [l for l in out.decode(errors="replace").splitlines()
             if l.startswith("foo.bar ")]
check(rc == 0 and len(foo_lines) == 1 and
      foo_lines[0].endswith("the opcode has no NIR lowering"),
      "the dry run reports the form of a refused module as unlowered", foo_lines)
rc, out, err = run(["--sm", "120"], UNLOWERED)
check(rc == 1 and "the instruction foo is not supported yet" in err,
      "a build refuses the form the dry run reported as unlowered", err)

# The refuse path of the dry run: input that does not parse is refused with the
# line and column, as a build is, and the report is not started.
rc, out, err = run(["--sm", "120", "--dry"], ".version 9.0\n.target sm_120\n.visible .entry k( {\n")
check(rc == 1 and out == b"" and err.startswith("nvptx-compile: ") and
      err.split(": ", 1)[1].count(":") >= 2,
      "a dry run of input that does not parse is refused with its line", err)

# A report that cannot be written: the early writes of a long report fail on a
# full device, and the last flush has nothing left to write.  The tool must
# still say so and exit with an error.
LONG_REPORT = HEADER + ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n" + "".join(
    "\top%d.u32 %%r1;\n" % i for i in range(800)) + "\tret;\n}\n"
if os.path.exists("/dev/full"):
    with open("/dev/full", "wb") as full:
        p = subprocess.run([helper, "--sm", "120", "--dry"],
                           input=LONG_REPORT.encode(), stdout=full,
                           stderr=subprocess.PIPE)
    check(p.returncode == 1 and b"cannot write the report" in p.stderr,
          "a dry run whose report cannot be written exits with an error",
          (p.returncode, p.stderr[:200]))
else:
    print("skip: this host has no /dev/full: the report write failure is not run")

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
lines = out.split(b"\n", 4)
fields = lines[3].decode(errors="replace").split(" ") if len(lines) > 4 else []
check(rc == 0 and lines[0] == b"NVPTXIMG 2" and lines[1] == b"consts 1" and
      lines[2] == b"cvar kv 0 4" and len(fields) == 7 and fields[6] == "4",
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

# ---- module data: .global objects (Track #2433, item A3) -----------------------
# The objects of .global live in one region of device memory that the launch
# places: the image is version 2, a "module" line and one "var" line per object
# come before the first entry, and an initialized object is followed by its
# bytes (nvptx-compile(1)).
MODS = (HEADER + ".global .align 8 .b64 tab[4] = {1, 2, 3, 4};\n"
        ".global .align 4 .b32 plain[3];\n"
        ".const .align 4 .b32 kc[2] = {7, 9};\n"
        ".const .align 1 .b8 kb[3] = {1, 2, 3};\n"
        ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<4>;\n"
        "\tld.param.u64 %rd1, [p];\n\tmov.u64 %rd2, tab;\n"
        "\tld.global.b64 %rd3, [%rd2+8];\n"
        "\tst.global.b64 [%rd1], %rd3;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], MODS)
img = parse_image(out) if rc == 0 else err
check(isinstance(img, dict) and img["version"] == 2, "a module with .global objects is image version 2",
      (rc, err[:200], img if isinstance(img, str) else ""))
if isinstance(img, dict):
    total, align, vars_ = img["module"]
    check(total == 44 and align == 8 and [v[:3] for v in vars_] ==
          [("tab", 0, 32), ("plain", 32, 12)],
          "the module line and the var lines give the region", (total, align, vars_))
    check(vars_[0][3] == b"".join(i.to_bytes(8, "little") for i in (1, 2, 3, 4)) and
          vars_[1][3] is None,
          "the initialized object carries its bytes, little endian, and the other none",
          vars_)
    check(img["entries"][0][5][:8] == (7).to_bytes(4, "little") + (9).to_bytes(4, "little"),
          "the entry has the constant data of the .const objects", img["entries"][0][5])
rc, js, err = run(["--sm", "120", "--json"], MODS)
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and validate(doc, schema) is None and
      doc["module_data"]["bytes"] == 44 and doc["module_data"]["align"] == 8 and
      doc["module_data"]["const_vars"] == [{"name": "kc", "offset": 0, "size": 8},
                                           {"name": "kb", "offset": 8, "size": 3}] and
      doc["abi"]["moddata_offset"] == MODDATA_OFFSET and
      [v["initialized"] for v in doc["module_data"]["vars"]] == [True, False],
      "--json reports the region and follows the schema", js[:300])
rc, js, err = run(["--sm", "120", "--json"], HEADER + ".visible .entry k()\n{\n\tret;\n}\n")
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and doc["module_data"] == {"bytes": 0, "align": 1, "vars": [], "const_vars": []},
      "--json of a module without objects reports an empty region", js[:200])

# Both a table and an object: one image, both parts.
rc, out, err = run(["--sm", "120"], MODS.replace(".global .align 4 .b32 plain[3];",
                   ".const .align 1 .b8 kv[4] = {1, 2, 3, 4};"))
img = parse_image(out) if rc == 0 else err
check(isinstance(img, dict) and img["entries"][0][5][:4] == bytes([1, 2, 3, 4]) and
      img["consts"][0] == ("kv", 0, 4) and img["module"][0] == 32, "a .const table and a .global object in one image",
      (rc, err[:200]))

# The package of item A3: modules the compiler refused, now in
# tests/data/moddata.  Each is checked for the record of its data and the
# bytes of it: a var line and its values for a .global object, the constant
# data of the entry for a .const one.
MODDIR = os.path.join(data, "moddata")
I64 = b"".join(i.to_bytes(8, "little") for i in (1, 2, 3, 4))
F64 = struct.pack("<dd", 1.0, 2.0)  # the raw bytes of the table of global_init_f64.ptx
ZEROS = bytes(32)
A3_MODULES = {
    # file: (where the data is, the object, its bytes or None for zeros)
    "direct_global_noinit.ptx": ("region", "tab", None),
    "global_noinit.ptx": ("region", "tab", None),
    "direct_global_init.ptx": ("region", "tab", I64),
    "global_init.ptx": ("region", "tab", I64),
    "global_init_f64.ptx": ("region", "tabd", F64),
    "direct_const_noinit.ptx": ("const", "tab", ZEROS),
    "direct_const_init.ptx": ("const", "tab", I64),
    "const_init.ptx": ("const", "tab", I64),
}


def a3_data_ok(img, where, name, want):
    if where == "region":
        vars_ = img["module"][2]
        return (len(vars_) == 1 and vars_[0][0] == name and vars_[0][3] == want and
                img["entries"][0][5] == b"")
    return (img["entries"][0][5] == want and img["module"] == (0, 1, []) and
            img["consts"] == [(name, 0, len(want))])


# libdevice_tables.ptx is the clang 21 -O3 PTX of exp, log, sin and atan on double
# with our libdevice (tests/data/moddata/libdevice_tables.cu is its source:
# regenerate it with the cuda-native clang from the current libdevice.cu); it
# is the ninth case of module_data_red_test.sh and stops at the recursion of
# cn_ph_bits until the compiler has calls that recurse, so it is not in the table.
LIBDEVICE_FIXTURE = "libdevice_tables.ptx"
check(sorted(A3_MODULES) == sorted(f for f in os.listdir(MODDIR)
                                   if f.endswith(".ptx") and f != LIBDEVICE_FIXTURE),
      "the table names every module of tests/data/moddata")

# The red test of the A3 item (module_data_red_test.sh, kept as it was handed
# over: its sha256 is in the check below) runs on the same compiler: every case
# passes, the libdevice one may fail only for the recursion of cn_ph_bits.
RED_SH = os.path.join(MODDIR, "module_data_red_test.sh")
RED_SHA256 = "40289a72392d31a6a69c8b793b0c35b6715c43d44227d6000312d4f205db0fde"
import hashlib
red_sha = hashlib.sha256(open(RED_SH, "rb").read()).hexdigest()
check(red_sha == RED_SHA256,
      "module_data_red_test.sh is the file that was handed over",
      "its sha256 is %s, pinned %s: restore the file, or update RED_SHA256 if "
      "the edit was meant" % (red_sha, RED_SHA256))
red = subprocess.run(["sh", RED_SH, helper], capture_output=True)
red_lines = red.stdout.decode(errors="replace").splitlines()
red_bad = [l for l in red_lines if l.startswith("FAIL")]
check(sum(1 for l in red_lines if l.startswith("ok ")) + len(red_bad) == 9 and
      all("libdevice" in l and "recursion is not supported" in l for l in red_bad),
      "module_data_red_test.sh: all nine cases run, and only the libdevice one may fail, "
      "at the recursion", "\n".join(red_lines))
for fn, (where, name, want) in sorted(A3_MODULES.items()):
    rc, out, err = run(["--sm", "121"], open(os.path.join(MODDIR, fn), "rb").read())
    img = parse_image(out) if rc == 0 else err
    good_img = isinstance(img, dict) and img["version"] == 2 and a3_data_ok(img, where, name, want)
    check(good_img, "the A3 module %s compiles to an image libcuda reads, with its data" % fn,
          img if isinstance(img, str) else "the data is not what the PTX says")

# The reader refuses what is not a well formed image (the checks of libcuda).
# The mutations are made from the parsed good image, so that a change of MODS
# changes them and nothing else.
good = run(["--sm", "120"], MODS)[1]
G = parse_image(good)
check(isinstance(G, dict), "the image the mutations start from is good", G)
if not isinstance(G, dict):
    sys.exit(1)
TOTAL, ALIGN, VARS = G["module"]
CVARS = G["consts"]
check(CVARS == [("kc", 0, 8), ("kb", 8, 3)] and
      G["entries"][0][5] == (7).to_bytes(4, "little") + (9).to_bytes(4, "little") + bytes([1, 2, 3]),
      "the .const objects are listed with their offsets and are the constant data", CVARS)


def module_line(total=TOTAL, align=ALIGN, nvars=len(VARS)):
    return b"module %d %d %d" % (total, align, nvars)


def var_line(i, name=None, off=None, size=None, ninit=None):
    n, o, sz, init = VARS[i]
    return b"var %s %d %d %d" % ((name or n).encode(), o if off is None else off,
                                 sz if size is None else size,
                                 (sz if init else 0) if ninit is None else ninit)


def cvar_line(i, name=None, off=None, size=None):
    n, o, sz = CVARS[i]
    return b"cvar %s %d %d" % ((name or n).encode(), o if off is None else off,
                               sz if size is None else size)


def mutate(name, f, why):
    r = parse_image(f(good))
    check(isinstance(r, str) and why in r, "a reader refuses " + name, r)


def swap(old, new):
    """A mutation that replaces one text of the image; the text must be
    there, so that a change of the module a mutation starts from is loud."""
    def mutation(b):
        assert old in b, "the image no longer has " + repr(old)
        return b.replace(old, new, 1)
    return mutation


def cut_var_bytes(b):
    """The image with the bytes of the first var cut short, line feed kept."""
    start = b.index(var_line(0) + b"\n") + len(var_line(0)) + 1
    return b[:start + 16] + b"\n" + b[b.index(var_line(1)):]


mutate("an unknown version", swap(b"NVPTXIMG 2", b"NVPTXIMG 3"), "does not start with")
mutate("a module line in a version 1 image", swap(b"NVPTXIMG 2", b"NVPTXIMG 1"), "version 1")
mutate("a module line with a missing number", swap(module_line(), b"module %d %d" % (TOTAL, ALIGN)),
       "bad module line")
mutate("a region of zero bytes", swap(module_line(), module_line(total=0)), "out of range")
mutate("more variables than the limit", swap(module_line(), module_line(nvars=MODDATA_MAX_VARS + 1)),
       "out of range")
mutate("an alignment that is not a power of two", swap(module_line(), module_line(align=ALIGN - 2)),
       "out of range")
mutate("a region over the limit", swap(module_line(), module_line(total=MODDATA_MAX_BYTES + 1)),
       "out of range")
mutate("a var past the end of the region",
       swap(var_line(1), var_line(1, off=TOTAL - VARS[1][2] + 4)), "var out of range")
mutate("two vars that overlap", swap(var_line(1), var_line(1, off=VARS[0][1] + 4)),
       "var out of range")
mutate("two vars of one name", swap(var_line(1), var_line(1, name=VARS[0][0])), "var out of range")
mutate("a var whose bytes are neither none nor all", swap(var_line(0), var_line(0, ninit=7)),
       "var out of range")
mutate("a var that is not a var line", swap(var_line(1), b"vac" + var_line(1)[3:]), "bad var line")
mutate("fewer bytes than the var says", cut_var_bytes, "shorter than the var says")
mutate("an image cut before its end line", lambda b: b[:-4], "no end line")
mutate("bytes after the end line", lambda b: b + b"x", "bytes after")
mutate("a version 2 entry line without the constant size",
       lambda b: re.sub(rb"(\nentry k \d+ \d+ \d+ \d+) \d+\n", rb"\1\n", b, count=1),
       "bad entry line")
mutate("a var line with a digit that is not an ASCII digit",
       swap(var_line(1), "var plain \u00b2 12 0".encode()), "bad var line")
mutate("an entry with a negative code size",
       lambda b: re.sub(rb"\nentry k \d+ ", b"\nentry k -8 ", b, count=1), "bad entry line")
mutate("an entry with a code size that is not a number",
       lambda b: re.sub(rb"\nentry k \d+ ", b"\nentry k x ", b, count=1), "bad entry line")
# the .const objects
mutate("a consts line with no number", swap(b"consts %d" % len(CVARS), b"consts"), "bad consts line")
mutate("more consts than the limit", swap(b"consts %d" % len(CVARS), b"consts %d" % (MODDATA_MAX_VARS + 1)),
       "bad consts line")
mutate("a cvar past the constant data", swap(cvar_line(1), cvar_line(1, off=len(G["entries"][0][5]))),
       "past the constant data")
mutate("two cvars that overlap", swap(cvar_line(1), cvar_line(1, off=CVARS[0][1] + 4)),
       "cvar out of range")
mutate("two cvars of one name", swap(cvar_line(1), cvar_line(1, name=CVARS[0][0])), "cvar out of range")
mutate("a cvar of the name of a var", swap(cvar_line(1), cvar_line(1, name=VARS[0][0])), "cvar out of range")
mutate("a cvar of no bytes", swap(cvar_line(1), cvar_line(1, size=0)), "cvar out of range")
mutate("a cvar that is not a cvar line", swap(cvar_line(1), b"cvr" + cvar_line(1)[4:]), "bad cvar line")
mutate("fewer cvar lines than consts says", swap(b"consts %d" % len(CVARS), b"consts %d" % (len(CVARS) + 1)),
       "bad cvar line")

# The refusals of the builder for a .global object.
refused("a .global object with the address of an object as a value", ["--sm", "120"],
        HEADER + ".global .align 4 .b32 t[1] = {1};\n.global .align 8 .u64 p[1] = {t};\n"
        ".visible .entry k()\n{\n\tret;\n}\n", 1, "is the address of t")
many = "".join(".global .align 1 .b8 v%d[1];\n" % i for i in range(MODDATA_MAX_VARS + 1))
refused("more .global objects than the limit", ["--sm", "120"],
        HEADER + many + ".visible .entry k()\n{\n\tret;\n}\n", 1, "more than %d" % MODDATA_MAX_VARS)
refused("kernels that lay the .global objects out differently", ["--sm", "120"],
        HEADER + ".visible .entry a()\n{\n\tret;\n}\n"
        ".visible .entry b()\n{\n\t.global .align 4 .b8 inner[4];\n\tret;\n}\n", 1,
        "lays the objects of the module out differently")
refused("a .global object declared twice is refused", ["--sm", "120"],
        HEADER + ".global .align 4 .b8 x[4];\n.global .align 4 .b8 x[4];\n"
        ".visible .entry k()\n{\n\tret;\n}\n", 1, "declared twice")
rc, out, err = run(["--sm", "120"], HEADER + ".const .align 1 .b8 z[16];\n"
                   ".visible .entry k()\n{\n\tret;\n}\n")
img = parse_image(out) if rc == 0 else err
check(isinstance(img, dict) and img["version"] == 2 and img["entries"][0][5] == bytes(16),
      "a .const object without values is 16 bytes of zero constant data", img if isinstance(img, str) else "")
rc, out, err = run(["--sm", "120"], HEADER + ".extern .const .align 1 .b8 z[16];\n"
                   ".visible .entry k()\n{\n\tret;\n}\n")
check(rc == 0 and out.startswith(b"NVPTXIMG 1\n"), "an extern .const declaration takes no constant data", err)
refused("a kernel that uses an extern .global object", ["--sm", "120"],
        HEADER + ".extern .global .align 4 .b8 e[4];\n.visible .entry k()\n{\n\t.reg .b64 %rd<2>;\n"
        "\tmov.u64 %rd1, e;\n\tret;\n}\n", 1, "is not declared")
many_init = "".join(".global .align 1 .b8 v%d[%d] = {1};\n" % (i, 1 << 20) for i in range(17))
refused("the values of the .global objects over their limit", ["--sm", "120"],
        HEADER + many_init + ".visible .entry k()\n{\n\tret;\n}\n", 1,
        "may take %d bytes in all" % ABI["moddata_max_init"])
refused("a .const object of the name of a .global object", ["--sm", "120"],
        HEADER + ".func f()\n{\n\t.global .align 4 .b8 dup[4];\n\tret;\n}\n"
        ".const .align 4 .b8 dup[4];\n.visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n",
        1, "the object dup is declared twice")
refused("a .const object of the name of a .global object at module scope", ["--sm", "120"],
        HEADER + ".global .align 4 .b8 x[4];\n.const .align 4 .b8 x[4];\n"
        ".visible .entry k()\n{\n\tret;\n}\n", 1, "the object x is declared twice")
refused("a .global object over the region says where the read-only data may go", ["--sm", "120"],
        HEADER + ".global .align 1 .b8 big[%d];\n.visible .entry k()\n{\n\tret;\n}\n"
        % (MODDATA_MAX_BYTES + 1), 1, "read-only data of up to %d bytes in .const" % CONST_MAX_BYTES)

# The .const objects the image lists are those of the module: a .const object
# of a function is the function's own.
LOCAL_CONST = (HEADER + ".visible .entry a()\n{\n\t.const .align 1 .b8 t[4] = {1, 2, 3, 4};\n\tret;\n}\n"
               ".visible .entry b()\n{\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], LOCAL_CONST)
img = parse_image(out) if rc == 0 else err
check(isinstance(img, dict) and img["consts"] == [],
      "a .const object of one function is accepted and not listed", img if isinstance(img, str) else img["consts"])
refused("a .const array of no elements", ["--sm", "120"],
        HEADER + ".const .align 4 .b8 z[0];\n.visible .entry k()\n{\n\tret;\n}\n", 1,
        "the array size is out of range")
rc, js, err = run(["--sm", "120", "--json"], HEADER + ".const .align 1 .b8 t[4];\n"
                  ".visible .entry k()\n{\n\tret;\n}\n")
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and validate(doc, schema) is None and
      [v["name"] for v in doc["module_data"]["const_vars"]] == ["t"],
      "--json lists the .const objects and follows the schema", (rc, err[:200], js[:300]))
rc, out, err = run(["--sm", "120"], HEADER + ".const .align 1 .b8 %s[4];\n.visible .entry k()\n{\n\tret;\n}\n"
                   % ("n" * 255))
img = parse_image(out) if rc == 0 else err
check(isinstance(img, dict) and img["consts"][0][0] == "n" * 255,
      "a .const object with a name of the longest length is listed", err[:200])
refused("a .const object with a name over the limit", ["--sm", "120"],
        HEADER + ".const .align 1 .b8 %s[4];\n.visible .entry k()\n{\n\tret;\n}\n" % ("n" * 256),
        1, "(256 bytes) is longer than 255 bytes: shorten it")
refused("a .global object with a name over the limit says the same", ["--sm", "120"],
        HEADER + ".global .align 1 .b8 %s[4];\n.visible .entry k()\n{\n\tret;\n}\n" % ("n" * 256),
        1, "(256 bytes) is longer than 255 bytes: shorten it")
refused("a .global object declared in two functions", ["--sm", "120"],
        HEADER + ".func f()\n{\n\t.global .align 4 .b8 dup[4];\n\tret;\n}\n"
        ".visible .entry k()\n{\n\t.global .align 4 .b8 dup[4];\n\tcall.uni f, ();\n\tret;\n}\n",
        1, "the object dup is declared twice (the first at line")
refused("the address of a .global object in a 32-bit register", ["--sm", "120"],
        HEADER + ".global .align 4 .b8 t[4];\n.visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
        "\tmov.u32 %r1, t;\n\tret;\n}\n", 1, "64 bits wide")
refused("a .global object of 4 GiB", ["--sm", "120"],
        HEADER + ".global .align 1 .b8 t[4294967295];\n.visible .entry k()\n{\n\tret;\n}\n",
        1, "does not fit in the region")
refused("a .global object with a name over the limit", ["--sm", "120"],
        HEADER + ".global .align 1 .b8 %s[1];\n.visible .entry k()\n{\n\tret;\n}\n"
        % ("n" * (ABI["moddata_max_name"] + 1)), 1, "is longer than")
refused("a .global region over the limit", ["--sm", "120"],
        HEADER + ".global .align 1 .b8 t[%d];\n.visible .entry k()\n{\n\tret;\n}\n"
        % (MODDATA_MAX_BYTES + 1), 1,
        "does not fit in the region")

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

# What a libdevice may not do to a module: another signature than the prototype
# it replaces, another initializer than the declaration it meets, another
# target than the device, and a chain of calls too deep for the link.
import atexit
import shutil
import tempfile


def with_libdevice(text, name="lib.ptx"):
    d = tempfile.mkdtemp(prefix="nvptx-lib-")
    atexit.register(shutil.rmtree, d, True)
    path = os.path.join(d, name)
    with open(path, "w") as f:
        f.write(text)
    return path


def lib_func(name, params, rets="(.param .b32 func_retval0)", body="", target="sm_120",
             decls=""):
    return (".version 9.0\n.target %s\n.address_size 64\n" % target + decls +
            ".visible .func %s %s(%s)\n{\n\t.reg .b32 %%r<6>;\n%s\tret;\n}\n"
            % (rets, name, params, body))


def lib_caller(name, proto_params, proto_rets="(.param .b32 func_retval0)",
               decls="", extra=""):
    return (HEADER + decls + ".extern .func %s %s(%s);\n" % (proto_rets, name,
                                                                proto_params) +
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
            "\t.reg .b32 %r<6>;\n\tld.param.u64 %rd1, [p];\n"
            "\tmov.b32 %r1, 5;\n\t{\n\t.param .b32 param0;\n"
            "\t.param .b32 param1;\n\t.param .b32 retval0;\n"
            "\tst.param.b32 [param0], %r1;\n" + extra +
            "\tcall.uni (retval0), " + name + ", (param0);\n"
            "\tld.param.b32 %r2, [retval0];\n\t}\n"
            "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n")


SIG_LIB = with_libdevice(lib_func("__nv_sig", ".param .b32 a",
                                   body="\tld.param.b32 %r1, [a];\n"
                                        "\tst.param.b32 [func_retval0], %r1;\n"))
rc, out, err = run(["--sm", "120", "--libdevice", SIG_LIB],
                   lib_caller("__nv_sig", ".param .b32 a"))
check(rc == 0, "a prototype with the libdevice's signature links", err[:200])
rc, out, err = run(["--sm", "120", "--libdevice", SIG_LIB],
                   lib_caller("__nv_sig", ".param .b64 a"))
check(rc == 1 and "the prototype of __nv_sig" in err and "another width or size" in err,
      "a prototype with a parameter of another width is refused", err[:300])
rc, out, err = run(["--sm", "120", "--libdevice", SIG_LIB],
                   lib_caller("__nv_sig", ".param .align 16 .b32 a"))
check(rc == 1 and "the prototype of __nv_sig" in err,
      "a prototype with a parameter of another alignment is refused", err[:300])
rc, out, err = run(["--sm", "120", "--libdevice", SIG_LIB],
                   lib_caller("__nv_sig", ".param .b32 a, .param .b32 b"))
check(rc == 1 and "takes 2 parameters and the libdevice's definition 1" in err,
      "a prototype with another count of parameters is refused", err[:300])
rc, out, err = run(["--sm", "120", "--libdevice", SIG_LIB],
                   lib_caller("__nv_sig", ".param .b32 a",
                              "(.param .b32 r0, .param .b32 r1)"))
check(rc == 1 and "returns 2 values and the libdevice's definition 1" in err,
      "a prototype with another count of return values is refused", err[:300])

TAB_DECL = ".const .align 4 .b32 tab[2];\n"
rc, out, err = run(["--sm", "120", "--libdevice", LIB_TAB],
                   lib_caller("__nv_tab", ".param .b32 __nv_tab_param_0", decls=TAB_DECL))
check(rc == 1 and "the symbol tab is declared differently" in err,
      "a declaration without the libdevice's initializer is refused", err[:300])
rc, out, err = run(["--sm", "120", "--libdevice", LIB_TAB],
                   lib_caller("__nv_tab", ".param .b32 __nv_tab_param_0",
                              decls=".const .align 4 .b32 tab[2] = { 1, 2 };\n"))
check(rc == 0, "a declaration with the libdevice's own initializer links", err[:300])
rc, out, err = run(["--sm", "120", "--libdevice", LIB_TAB],
                   lib_caller("__nv_tab", ".param .b32 __nv_tab_param_0",
                              decls=".const .align 4 .b32 tab[2] = { 3, 4 };\n"))
check(rc == 1 and "the symbol tab is declared differently" in err,
      "a declaration with other values than the libdevice's is refused", err[:300])
rc, out, err = run(["--sm", "120", "--libdevice", LIB_TAB],
                   lib_caller("__nv_tab", ".param .b32 __nv_tab_param_0",
                              decls=".const .align 4 .v2 .b32 tab[2] = { 1, 2 };\n"))
check(rc == 1 and "the symbol tab is declared differently" in err,
      "a declaration of another vector width than the libdevice's is refused",
      err[:300])

rc, out, err = run(["--sm", "80", "--libdevice", SIG_LIB],
                   lib_caller("__nv_sig", ".param .b32 a"))
check(rc == 1 and "the libdevice: the PTX targets sm_120 and the device is sm_80" in err,
      "a libdevice of a newer target than the device is refused", err[:300])

CHAIN = 70
chain = ".version 9.0\n.target sm_120\n.address_size 64\n"
for i in range(CHAIN):
    callee = ("\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
              "\tst.param.b32 [param0], %%r1;\n"
              "\tcall.uni (retval0), __nv_c%d, (param0);\n"
              "\tld.param.b32 %%r1, [retval0];\n\t}\n" % (i + 1)) if i + 1 < CHAIN else ""
    chain += (".visible .func (.param .b32 func_retval0) __nv_c%d(.param .b32 a)\n"
              "{\n\t.reg .b32 %%r<6>;\n\tld.param.b32 %%r1, [a];\n%s"
              "\tst.param.b32 [func_retval0], %%r1;\n\tret;\n}\n" % (i, callee))
CHAIN_LIB = with_libdevice(chain)
rc, out, err = run(["--sm", "120", "--libdevice", CHAIN_LIB],
                   lib_caller("__nv_c0", ".param .b32 a"))
check(rc == 1 and "nested deeper than 64 functions" in err,
      "a chain of libdevice calls deeper than the link allows is refused", err[:300])

# A trap in a libdevice function is checked against the device after the link.
TRAP_LIB = with_libdevice(lib_func("__nv_trap", ".param .b32 a", body="\ttrap;\n",
                                    target="sm_50"))
rc, out, err = run(["--sm", "70", "--libdevice", TRAP_LIB],
                   lib_caller("__nv_trap", ".param .b32 a"))
check(rc == 1 and "the instruction trap has no encoding on sm_70" in err,
      "a trap that a libdevice function brings is refused on a target below sm_75", err[:300])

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

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(0 if bad == 0 else 1)
