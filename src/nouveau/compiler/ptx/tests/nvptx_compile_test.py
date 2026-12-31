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


class Module(tuple):
    """(bytes, align, vars) of the module line; .relocs are the addresses in
    the values of the variables: [(var name, byte)]."""
    relocs = ()


def module_line(t):
    """(bytes, align, nvars, nrelocs) of a module line, or a reason."""
    f = t.split(" ")
    if len(f) not in (4, 5) or not numbers(f[1:]):
        return "bad module line: " + t
    total, align, nvars = (int(x) for x in f[1:4])
    nrelocs = int(f[4]) if len(f) == 5 else 0
    bad_size = (nvars == 0 or nvars > MODDATA_MAX_VARS or total == 0 or
                total > MODDATA_MAX_BYTES)
    bad_align = align == 0 or align & (align - 1) or align > MODDATA_MAX_ALIGN
    if bad_size or bad_align or (len(f) == 5 and nrelocs == 0):
        return "module line out of range: " + t
    return total, align, nvars, nrelocs


def parse_reloc(rd, vars_, total):
    """One reloc line: (var name, byte) or a reason."""
    line = rd.line()
    g = line.split(" ") if line is not None else []
    if len(g) != 3 or g[0] != "reloc" or not numbers(g[2:]):
        return "bad reloc line: %s" % line
    var = next((v for v in vars_ if v[0] == g[1]), None)
    at = int(g[2])
    if var is None or var[3] is None or at + 8 > var[2]:
        return "a reloc outside the values of its var: " + line
    if int.from_bytes(var[3][at:at + 8], "little") >= total:
        return "a reloc to an offset outside the region: " + line
    return (g[1], at)


def parse_module(rd, t):
    """The module line, its var lines and its reloc lines: a Module or a reason."""
    head = module_line(t)
    if isinstance(head, str):
        return head
    total, align, nvars, nrelocs = head
    vars_, names, end = [], set(), 0
    for _ in range(nvars):
        v = parse_var(rd, names, end, total)
        if isinstance(v, str):
            return v
        vars_.append(v)
        end = v[1] + v[2]
    relocs = []
    for _ in range(nrelocs):
        r = parse_reloc(rd, vars_, total)
        if isinstance(r, str):
            return r
        relocs.append(r)
    module = Module((total, align, vars_))
    module.relocs = relocs
    return module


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
    module = (0, 1, [])
    t = rd.line()
    if t is not None and t.startswith("module "):
        module = parse_module(rd, t) if version == 2 else \
            "a module line in a version 1 answer"
        if isinstance(module, str):
            return module
        t = rd.line()
    entries = parse_entries(rd, version, t)
    if isinstance(entries, str):
        return entries
    if rd.pos != len(out):
        return "bytes after the end line"
    return {"version": version, "module": module, "entries": entries}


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
    check(doc.get("schema_version") == 4 and doc.get("sm") == 120,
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
# redux.sync is a form of sm_80 (middle/forms.c), vote.sync of sm_70: two programs,
# so that a wrong target of one cannot be hidden by the other.
SYNC_PROLOGUE = (".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
                 "\t.reg .b32 %r<8>;\n\t.reg .pred %p<3>;\n\tld.param.u64 %rd1, [p];\n"
                 "\tmov.u32 %r1, %tid.x;\n\tsetp.lt.u32 %p1, %r1, 8;\n")
VOTE = (HEADER + SYNC_PROLOGUE +
        "\tvote.sync.ballot.b32 %r2, %p1, 0xffffffff;\n"
        "\tvote.sync.all.pred %p2, %p1, 0xffffffff;\n"
        "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n")
REDUX = (HEADER.replace("sm_70", "sm_80") + SYNC_PROLOGUE +
         "\tvote.sync.ballot.b32 %r2, %p1, 0xffffffff;\n"
         "\tredux.sync.add.s32 %r3, %r1, 0xffffffff;\n"
         "\tredux.sync.and.b32 %r4, %r2, 0xffffffff;\n"
         "\tredux.sync.or.b32 %r5, %r2, 0xffffffff;\n"
         "\tredux.sync.xor.b32 %r6, %r2, 0xffffffff;\n"
         "\tst.global.b32 [%rd1], %r6;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], VOTE)
check(rc == 0 and out.startswith(b"NVPTXIMG"),
      "the vote compiles through NAK at sm_70", "rc=%d %s" % (rc, err))
rc, out, err = run(["--sm", "120"], REDUX)
check(rc == 0 and out.startswith(b"NVPTXIMG"),
      "the reductions compile through NAK at sm_80", "rc=%d %s" % (rc, err))
rc, out, err = run(["--sm", "120"], REDUX.replace("sm_80", "sm_75"))
check(rc == 1 and "redux.sync needs a target of sm_80" in err,
      "redux.sync at sm_75 is refused with the first target", "rc=%d %s" % (rc, err))
refused("bar.arrive", ["--sm", "120"],
        HEADER + ".visible .entry k()\n{\n\tbar.arrive 0, 64;\n\tret;\n}\n", 1,
        "bar.arrive is not supported")
refused("recursion", ["--sm", "120"],
        HEADER + ".func f()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
        ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n", 1,
        "deeper than the 3 copies of a function that this compiler builds")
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
# the shared memory of a kernel is what the kernel and its callees name: the shared objects of the other kernels of the module (clang writes each as
# a static at module scope) take no room.  Two kernels of 40000 bytes each, a function that uses a third object, and a kernel that calls it.
TWO_SHARED = (HEADER + ".shared .align 16 .b8 sa[40000];\n.shared .align 16 .b8 sb[40000];\n.shared .align 4 .b8 sc[1024];\n"
              ".func use_c()\n{\n\t.reg .b32 %r<3>;\n\tmov.u32 %r1, 5;\n\tst.shared.b32 [sc+8], %r1;\n\tret;\n}\n"
              ".visible .entry ka(.param .u64 p)\n{\n\t.reg .b32 %r<3>;\n\tmov.u32 %r1, 1;\n\tst.shared.b32 [sa+4], %r1;\n\tret;\n}\n"
              ".visible .entry kb(.param .u64 p)\n{\n\t.reg .b32 %r<3>;\n\tmov.u32 %r1, 2;\n\tst.shared.b32 [sb+4], %r1;\n\tcall use_c, ();\n\tret;\n}\n")
rc_sh, out_sh, err_sh = run(["--sm", "120", "--json"], TWO_SHARED)
try:
    sizes = {k["name"]: k["shared_bytes"] for k in json.loads(out_sh)["kernels"]}
except Exception:
    sizes = {}
check(rc_sh == 0 and sizes == {"ka": 40000, "kb": 41024},
      "each kernel has the room of the shared objects it and its callees name, not of the other kernels'", (rc_sh, sizes, err_sh[:120]))

# the callee of two kernels counts once for each; a callee reached through another callee counts; and where the set of names cannot be determined (an
# initializer that holds a name: refused today, and the layout would count every object if it were not) every object counts, as it did
SHARED_CHAIN = (HEADER + ".shared .align 4 .b8 sf[512];\n.shared .align 4 .b8 sh[256];\n.shared .align 4 .b8 sx[8192];\n"
                ".func h()\n{\n\t.reg .b32 %r<2>;\n\tmov.u32 %r1, 3;\n\tst.shared.b32 [sh], %r1;\n\tret;\n}\n"
                ".func g()\n{\n\t.reg .b32 %r<2>;\n\tmov.u32 %r1, 4;\n\tst.shared.b32 [sf], %r1;\n\tcall h, ();\n\tret;\n}\n"
                ".visible .entry ka(.param .u64 p)\n{\n\tcall g, ();\n\tret;\n}\n"
                ".visible .entry kb(.param .u64 p)\n{\n\t.reg .b32 %r<2>;\n\tmov.u32 %r1, 1;\n\tst.shared.b32 [sx], %r1;\n\tcall g, ();\n\tret;\n}\n"
                ".visible .entry kc(.param .u64 p)\n{\n\tret;\n}\n")
rc_ch, out_ch, err_ch = run(["--sm", "120", "--json"], SHARED_CHAIN)
try:
    sizes_ch = {k["name"]: k["shared_bytes"] for k in json.loads(out_ch)["kernels"]}
except Exception:
    sizes_ch = {}
check(rc_ch == 0 and sizes_ch == {"ka": 768, "kb": 8960, "kc": 0},
      "a callee shared by two kernels and a callee reached through another callee are counted for each kernel, and a kernel that names none has none",
      (rc_ch, sizes_ch, err_ch[:120]))
SHARED_TABLE = SHARED_CHAIN.replace(".func h()", ".global .align 8 .u64 table[1] = {h};\n.func h()", 1)
rc_tb2, out_tb2, err_tb2 = run(["--sm", "120", "--json"], SHARED_TABLE)
check(rc_tb2 == 1 and "the address of h" in err_tb2,
      "a table of function addresses is refused by name, so no kernel reaches a function (and its shared objects) by one the scan cannot see", (rc_tb2, err_tb2[:120]))

# where an initializer holds a name that the scan cannot follow (the address of a data object here), every shared object counts for every kernel: the
# fail-safe is measured, 4000 + 4000 bytes for a kernel that names one of them
SHARED_OPEN = (HEADER + ".global .align 4 .b32 gv;\n.global .align 8 .u64 tab[1] = {gv};\n"
               ".shared .align 16 .b8 sa[4000];\n.shared .align 16 .b8 sb[4000];\n"
               ".visible .entry ka(.param .u64 p)\n{\n\t.reg .b32 %r<3>;\n\tmov.u32 %r1, 1;\n\tst.shared.b32 [sa+4], %r1;\n\tret;\n}\n")
rc_op, out_op, err_op = run(["--sm", "120", "--json"], SHARED_OPEN)
try:
    sizes_op = {k["name"]: k["shared_bytes"] for k in json.loads(out_op)["kernels"]}
except Exception:
    sizes_op = {}
check(rc_op == 0 and sizes_op == {"ka": 8000},
      "where an initializer holds a name the scan cannot follow, every shared object counts for the kernel", (rc_op, sizes_op, err_op[:120]))
# a function that calls itself ends the scan (and the build refuses it by name)
refused("a function that calls itself and uses a shared object", ["--sm", "120"],
        HEADER + ".shared .align 4 .b8 sa[256];\n.func f()\n{\n\t.reg .b32 %r<2>;\n\tmov.u32 %r1, 3;\n\tst.shared.b32 [sa], %r1;\n\tcall f, ();\n\tret;\n}\n"
        ".visible .entry ka(.param .u64 p)\n{\n\tcall f, ();\n\tret;\n}\n", 1, "f calls f here")

# a module with no kernel (device functions only, or nothing) is an image with no entry; with data and no kernel it is refused by name
for what, text in (("functions only", HEADER + ".func f()\n{\n\tret;\n}\n"), ("nothing", HEADER)):
    rc_nk, img_nk, err_nk = run(["--sm", "120"], text)
    check(rc_nk == 0 and img_nk == b"NVPTXIMG 1\nend\n", "a module with no kernel (" + what + ") is an image with no entry", (rc_nk, err_nk[:100], img_nk[:40]))
refused("no kernel but data", ["--sm", "120"], HEADER + ".global .align 4 .b32 g;\n.func f()\n{\n\tret;\n}\n", 1,
        "the module has no kernel and holds 1 data declarations")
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
good_doc["schema_version"] = 3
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
check(rc == 1 and "an address that comes from a table or from a parameter of the kernel (or of a local object)" in err,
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
check(rc == 0,
      "a build lowers the form the dry run reported as lowered (a plain pointer is global)", err)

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

# ---- module data: .global objects (Track #2433, item A3) -----------------------
# The objects of .global live in one region of device memory that the launch
# places: the image is version 2, a "module" line and one "var" line per object
# come before the first entry, and an initialized object is followed by its
# bytes (nvptx-compile(1)).
MODS = (HEADER + ".global .align 8 .b64 tab[4] = {1, 2, 3, 4};\n"
        ".global .align 4 .b32 plain[3];\n"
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
    check(img["entries"][0][5] == b"", "the entry has no constant data", img["entries"][0][5])
rc, js, err = run(["--sm", "120", "--json"], MODS)
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and validate(doc, schema) is None and
      doc["module_data"]["bytes"] == 44 and doc["module_data"]["align"] == 8 and
      doc["abi"]["moddata_offset"] == MODDATA_OFFSET and
      [v["initialized"] for v in doc["module_data"]["vars"]] == [True, False],
      "--json reports the region and follows the schema", js[:300])
rc, js, err = run(["--sm", "120", "--json"], HEADER + ".visible .entry k()\n{\n\tret;\n}\n")
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and doc["module_data"] == {"bytes": 0, "align": 1, "vars": [], "relocs": []},
      "--json of a module without objects reports an empty region", js[:200])

# A table of pointers: the values hold offsets in the region and the image says
# where the base of the region is added (reloc lines, nvptx-compile(1)).
PTRS = (HEADER + ".global .align 4 .b32 a[4] = {1, 2, 3, 4};\n"
        ".global .align 4 .b32 pad[1];\n"
        ".global .align 8 .b32 b[2] = {5, 6};\n"
        ".global .align 8 .u64 tbl[3] = {b, a, tbl};\n"
        ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
        "\tld.param.u64 %rd1, [p];\n\tld.global.u64 %rd2, [tbl+8];\n"
        "\tst.global.u64 [%rd1], %rd2;\n\tret;\n}\n")
rc, out, err = run(["--sm", "120"], PTRS)
img = parse_image(out) if rc == 0 else err
check(isinstance(img, dict) and img["module"].relocs == [("tbl", 0), ("tbl", 8), ("tbl", 16)],
      "the addresses in the values of an object are in the image as relocs", (rc, err[:200], img))
if isinstance(img, dict):
    tbl = [v for v in img["module"][2] if v[0] == "tbl"][0]
    offsets = [int.from_bytes(tbl[3][i:i + 8], "little") for i in (0, 8, 16)]
    check(tbl[1] == 32 and offsets == [24, 0, 32],
          "the values of a table of pointers are the offsets of its targets (b at 24, a at 0, tbl at 32)",
          (tbl[1], offsets))
rc, js, err = run(["--sm", "120", "--json"], PTRS)
doc = json.loads(js) if rc == 0 else {}
check(rc == 0 and validate(doc, schema) is None and
      doc["module_data"]["relocs"] == [{"var": "tbl", "at": 0}, {"var": "tbl", "at": 8}, {"var": "tbl", "at": 16}],
      "--json lists the relocs and follows the schema", js[:300])
for why, text, msg in (
        ("a name that is no object", PTRS.replace("{b, a, tbl}", "{b, nothing, tbl}"), "the module declares no object of that name"),
        ("a .const object", PTRS.replace(".global .align 4 .b32 a[4]", ".const .align 4 .b32 a[4]"), "an object of another state space"),
        ("a 32-bit element", PTRS.replace(".u64 tbl[3]", ".u32 tbl[3]"), "holds 32-bit values"),
        ("a .const object that holds one", PTRS.replace(".global .align 8 .u64 tbl[3]", ".const .align 8 .u64 tbl[3]"),
         "only the values of a .global object hold addresses")):
    rc, out, err = run(["--sm", "120"], text)
    check(rc == 1 and msg in err, "the address of %s in a value is refused" % why, (rc, err[:200]))

# Both a table and an object: one image, both parts.
rc, out, err = run(["--sm", "120"], MODS.replace(".global .align 4 .b32 plain[3];",
                   ".const .align 1 .b8 kv[4] = {1, 2, 3, 4};"))
img = parse_image(out) if rc == 0 else err
check(isinstance(img, dict) and img["entries"][0][5] == bytes([1, 2, 3, 4]) and
      img["module"][0] == 32, "a .const table and a .global object in one image",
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
    "direct_const_noinit.ptx": ("const", None, ZEROS),
    "direct_const_init.ptx": ("const", None, I64),
    "const_init.ptx": ("const", None, I64),
}


def a3_data_ok(img, where, name, want):
    if where == "region":
        vars_ = img["module"][2]
        return (len(vars_) == 1 and vars_[0][0] == name and vars_[0][3] == want and
                img["entries"][0][5] == b"")
    return img["entries"][0][5] == want and img["module"] == (0, 1, [])


check(sorted(A3_MODULES) == sorted(f for f in os.listdir(MODDIR) if f.endswith(".ptx")),
      "the table names every module of tests/data/moddata")
for fn, (where, name, want) in sorted(A3_MODULES.items()):
    rc, out, err = run(["--sm", "121"], open(os.path.join(MODDIR, fn), "rb").read())
    img = parse_image(out) if rc == 0 else err
    good_img = isinstance(img, dict) and img["version"] == 2 and a3_data_ok(img, where, name, want)
    check(good_img, "the A3 module %s compiles to an image libcuda reads, with its data" % fn,
          img if isinstance(img, str) else "the data is not what the PTX says")

# The reader refuses what is not a well formed image (the checks of libcuda).
good = run(["--sm", "120"], MODS)[1]
check(isinstance(parse_image(good), dict), "the image the mutations start from is good",
      parse_image(good))


def mutate(name, f, why):
    r = parse_image(f(good))
    check(isinstance(r, str) and why in r, "a reader refuses " + name, r)


def cut_var_bytes(b):
    """The image with the bytes of the first var cut short, line feed kept."""
    start = b.index(b"var tab 0 32 32\n") + len(b"var tab 0 32 32\n")
    return b[:start + 16] + b"\n" + b[b.index(b"var plain"):]


def swap(old, new):
    """A mutation that replaces one text of the image; the text must be
    there, so that a change of the module a mutation starts from is loud."""
    def mutation(b):
        assert old in b, "the image no longer has " + repr(old)
        return b.replace(old, new, 1)
    return mutation


mutate("an unknown version", swap(b"NVPTXIMG 2", b"NVPTXIMG 3"), "does not start with")
mutate("a module line in a version 1 image", swap(b"NVPTXIMG 2", b"NVPTXIMG 1"), "version 1")
mutate("a module line with a missing number", swap(b"module 44 8 2", b"module 44 8"),
       "bad module line")
mutate("a region of zero bytes", swap(b"module 44 8 2", b"module 0 8 2"), "out of range")
mutate("more variables than the limit", swap(b"module 44 8 2", b"module 44 8 %d" % (MODDATA_MAX_VARS + 1)),
       "out of range")
mutate("an alignment that is not a power of two", swap(b"module 44 8 2", b"module 44 6 2"),
       "out of range")
mutate("a region over the limit", swap(b"module 44 8 2", b"module %d 8 2" % (MODDATA_MAX_BYTES + 1)),
       "out of range")
mutate("a var past the end of the region", swap(b"var plain 32 12 0", b"var plain 40 12 0"),
       "var out of range")
mutate("two vars that overlap", swap(b"var plain 32 12 0", b"var plain 16 12 0"),
       "var out of range")
mutate("two vars of one name", swap(b"var plain", b"var tab"), "var out of range")
mutate("a var whose bytes are neither none nor all", swap(b"var tab 0 32 32", b"var tab 0 32 7"),
       "var out of range")
mutate("a var that is not a var line", swap(b"var plain 32 12 0", b"vac plain 32 12 0"),
       "bad var line")
mutate("fewer bytes than the var says", cut_var_bytes, "shorter than the var says")
mutate("an image cut before its end line", lambda b: b[:-4], "no end line")
mutate("bytes after the end line", lambda b: b + b"x", "bytes after")
mutate("a version 2 entry line without the constant size",
       lambda b: re.sub(rb"(\nentry k \d+ \d+ \d+ \d+) \d+\n", rb"\1\n", b, count=1),
       "bad entry line")
mutate("a var line with a digit that is not an ASCII digit",
       swap(b"var plain 32 12 0", "var plain \u00b2 12 0".encode()), "bad var line")
mutate("an entry with a negative code size",
       lambda b: re.sub(rb"\nentry k \d+ ", b"\nentry k -8 ", b, count=1), "bad entry line")
mutate("an entry with a code size that is not a number",
       lambda b: re.sub(rb"\nentry k \d+ ", b"\nentry k x ", b, count=1), "bad entry line")

# The refusals of the builder for a .global object.
refused("a .const object with the address of an object as a value", ["--sm", "120"],
        HEADER + ".global .align 4 .b32 t[1] = {1};\n.const .align 8 .u64 p[1] = {t};\n"
        ".visible .entry k()\n{\n\tret;\n}\n", 1, "only the values of a .global object hold addresses")
INIT_MAX = ABI["moddata_max_init_bytes"]
refused("a small text with values for a whole gigabyte is refused", ["--sm", "120"],
        HEADER + ".global .align 1 .b8 t[%d] = {1};\n.visible .entry k()\n{\n\tret;\n}\n" % MODDATA_MAX_BYTES,
        1, "carries at most")
rc, out, err = run(["--sm", "120"], HEADER + ".global .align 1 .b8 t[%d];\n.visible .entry k()\n{\n\tret;\n}\n" % MODDATA_MAX_BYTES)
check(rc == 0 and len(out) < 4096, "a gigabyte of zeros costs nothing in the image", (rc, len(out), err[:100]))
rc, out, err = run(["--sm", "120"], HEADER + ".global .align 1 .b8 t[%d] = {1};\n.visible .entry k()\n{\n\tret;\n}\n" % INIT_MAX)
check(rc == 0 and len(out) > INIT_MAX, "values up to the limit of the image are carried", (rc, len(out), err[:100]))
many = "".join(".global .align 1 .b8 v%d[1];\n" % i for i in range(MODDATA_MAX_VARS + 1))
refused("more .global objects than the limit", ["--sm", "120"],
        HEADER + many + ".visible .entry k()\n{\n\tret;\n}\n", 1, "more than %d" % MODDATA_MAX_VARS)
refused("kernels that lay the .global objects out differently", ["--sm", "120"],
        HEADER + ".visible .entry a()\n{\n\tret;\n}\n"
        ".visible .entry b()\n{\n\t.global .align 4 .b8 inner[4];\n\tret;\n}\n", 1,
        "lays the .global objects of the module out differently")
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
refused("a .global object declared in two functions", ["--sm", "120"],
        HEADER + ".func f()\n{\n\t.global .align 4 .b8 dup[4];\n\tret;\n}\n"
        ".visible .entry k()\n{\n\t.global .align 4 .b8 dup[4];\n\tcall.uni f, ();\n\tret;\n}\n",
        1, "declared in two places")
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

# ldmatrix takes the address of a lane as a 32-bit register too (the low 32 bits of a pointer converted to the shared space, which is what
# clang writes for an address passed through inline assembly): the code is the code of the 64-bit register that holds the same pointer.
def ldmatrix_with(address_lines, address):
    return (".version 8.7\n.target sm_120\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<4>;\n\t.reg .b32 %r<8>;\n"
            "\t.shared .align 16 .b8 smem[512];\n\tld.param.u64 %rd1, [p];\n\tmov.u64 %rd2, smem;\n"
            "\tcvt.u32.u32 %r6, %tid.x;\n\tshl.b32 %r6, %r6, 4;\n\tcvt.u64.u32 %rd3, %r6;\n\tadd.u64 %rd2, %rd2, %rd3;\n" + address_lines +
            "\tldmatrix.sync.aligned.m8n8.x2.shared.b16 {%r1, %r2}, [" + address + "];\n"
            "\tst.global.b32 [%rd1], %r1;\n\tst.global.b32 [%rd1+4], %r2;\n\tret;\n}\n")


rc32, out32, err32 = run(["--sm", "120"], ldmatrix_with("\tcvt.u32.u64 %r7, %rd2;\n\tadd.u32 %r7, %r7, 16;\n", "%r7"))
rc64, out64, err64 = run(["--sm", "120"], ldmatrix_with("\tadd.u64 %rd2, %rd2, 16;\n", "%rd2"))
check(rc32 == 0 and rc64 == 0 and out32.startswith(b"NVPTXIMG") and out32 == out64,
      "ldmatrix with a 32-bit address register makes the code of the 64-bit register that holds the same pointer", (rc32, err32[:200], rc64, err64[:200]))
# and with the displacement in the address: [%r7+16] is the code of [%rd2+16], and 16 is not 0 (an ignored or doubled displacement shows)
rc32o, out32o, err32o = run(["--sm", "120"], ldmatrix_with("\tcvt.u32.u64 %r7, %rd2;\n", "%r7+16"))
rc64o, out64o, err64o = run(["--sm", "120"], ldmatrix_with("", "%rd2+16"))
rc32z, out32z, err32z = run(["--sm", "120"], ldmatrix_with("\tcvt.u32.u64 %r7, %rd2;\n", "%r7"))
check(rc32o == 0 and rc64o == 0 and rc32z == 0 and out32o.startswith(b"NVPTXIMG") and out32o == out64o and out32o != out32z,
      "ldmatrix with a 32-bit register and a displacement makes the code of the 64-bit register with it, and not the code without it",
      (rc32o, err32o[:200], rc64o, err64o[:200], rc32z))

# LEA.X with a constant-buffer THIRD operand: the encoder writes the constant buffer of the third operand where the second operand's goes
# (form 3 of the ALU encoding, "TODO set_src_cx" in sm70_encode.rs), and the RTX 3060 stopped the kernel of cublasSgemv, which had two of
# them, with "Illegal Instruction Encoding".  The legalizer of LEA copies that operand into a register now: no code of any capability has
# the instruction.  The program is the part of that kernel that makes it (a 64-bit address from a parameter and a pointer).
def lea_with_other_than_register_third_operand(code):
    """(the LEA instructions of the code, those with a constant-buffer (form 3) or a uniform-register (form 7) THIRD operand: the sum of both).  The constant buffer of the second
    operand is form 5 and its uniform register form 6 (encode_alu_base: a register third operand), so form 3 and form 7 are the third operand's."""
    total = bad = 0
    for j in range(0, len(code) - 15, 16):
        op = struct.unpack("<Q", code[j:j + 8])[0] & 0xfff
        if (op & 0x1ff) == 0x011:
            total += 1
            bad += ((op >> 9) & 7) in (3, 7)
    return total, bad


def code_of(image):
    start = image.index(b"NVPTXIMG")
    first = image.index(b"\n", start)
    second = image.index(b"\n", first + 1)
    size = int(image[first + 1:second].split()[2])
    return image[second + 1:second + 1 + size]


with open(os.path.join(data, "lea_form3.ptx")) as f:
    LEA_FORM3 = f.read()
for sm in ("75", "80", "86", "87", "89", "90", "100", "120", "121"):
    program_l3 = LEA_FORM3.replace("sm_86", "sm_" + sm)
    if sm == "121":
        program_l3 = program_l3.replace(".version 8.7", ".version 8.8")
    rc_l3, img_l3, err_l3 = run(["--sm", sm], program_l3)
    lea_total, lea_bad = lea_with_other_than_register_third_operand(code_of(img_l3)) if img_l3.startswith(b"NVPTXIMG") else (0, -1)
    # the program must make LEA instructions at all (a change that lowers its additions to IADD3 would pass the count of the bad ones)
    check(rc_l3 == 0 and lea_total > 0 and lea_bad == 0,
          "the code has LEA instructions and none has a constant-buffer (form 3) or uniform-register (form 7) third operand at sm_" + sm, (rc_l3, err_l3[:100], lea_total, lea_bad))

# The third operand of a LEA is a general register at every capability: a uniform register there is form 7 of the ALU encoding, and the RTX 3060
# refused it ("Illegal Instruction Encoding", Xid 13: the row "leau" of the forms kit, a byte copy whose pointers advance by a uniform stride) as it
# refused the constant-buffer form 3.  Two programs make a LEA.X with a uniform third operand when it is left alone: the loop of a copy kernel of
# the inference program, reduced (lea_ureg.ptx), and the stride copy of the forms kit (lea_uniform_stride.ptx).  No LEA of the code has form 3 or
# form 7 (the opcodes 0xe11 and 0x611 are the LEA.X forms of the uniform register and of the constant buffer), and the code has LEAs at all.
def opcodes_of(image):
    code = code_of(image)
    return [struct.unpack("<Q", code[j:j + 8])[0] & 0xfff for j in range(0, len(code) - 15, 16)]


for name in ("lea_ureg.ptx", "lea_uniform_stride.ptx"):
    with open(os.path.join(data, name)) as f:
        text_u = f.read()
    for sm in ("75", "80", "86", "87", "89", "90", "100", "120", "121"):
        program_u = text_u.replace("sm_120", "sm_" + sm).replace(".target sm_70", ".target sm_" + sm)
        if sm == "121":
            program_u = program_u.replace(".version 8.7", ".version 8.8")
        rc_u, img_u, err_u = run(["--sm", sm], program_u)
        total_u, bad_u = lea_with_other_than_register_third_operand(code_of(img_u)) if img_u.startswith(b"NVPTXIMG") else (0, -1)
        ops_u = opcodes_of(img_u) if img_u.startswith(b"NVPTXIMG") else []
        check(rc_u == 0 and total_u > 0 and bad_u == 0 and ops_u.count(0xe11) == 0 and ops_u.count(0x611) == 0,
              name + ": no LEA has a uniform-register or constant-buffer third operand at sm_" + sm, (rc_u, err_u[:100], total_u, bad_u))

# bar.warp.sync: the hardware WARPSYNC with the member mask, between the release and the acquire of the memory accesses.  It is not proven on
# a card, so it is refused unless CUDA_NATIVE_PTX_UNVERIFIED names warp-sync.  The IR of NAK (NAK_DEBUG=print) shows it.
def warp_barrier_program(barrier):
    return (".version 8.7\n.target sm_120\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<3>;\n"
            "\tld.param.u64 %rd1, [p];\n\tld.global.b32 %r1, [%rd1];\n\tst.global.b32 [%rd1+4], %r1;\n" + barrier +
            "\tld.global.b32 %r2, [%rd1+4];\n\tst.global.b32 [%rd1+8], %r2;\n\tret;\n}\n")


def nak_ir(program):
    p = subprocess.run([helper, "--sm", "120"], input=program.encode(), capture_output=True,
                       env=dict(os.environ, NAK_DEBUG="print", CUDA_NATIVE_PTX_UNVERIFIED="warp-sync"))
    return p.returncode, p.stdout, p.stderr.decode(errors="replace")


def run_unverified(program, switch="warp-sync"):
    p = subprocess.run([helper, "--sm", "120"], input=program.encode(), capture_output=True,
                       env=dict(os.environ, CUDA_NATIVE_PTX_UNVERIFIED=switch))
    return p.returncode, p.stdout, p.stderr.decode(errors="replace")


rc_c, img_c, ir_c = nak_ir(warp_barrier_program("\tbar.warp.sync -1;\n"))
rc_r, img_r, ir_r = nak_ir(warp_barrier_program("\t.reg .b32 %m;\n\tmov.u32 %m, %ctaid.x;\n\tbar.warp.sync %m;\n"))
rc_n, img_n, ir_n = nak_ir(warp_barrier_program(""))
rc_s, img_s, ir_s = nak_ir(warp_barrier_program("\tbar.warp.sync 7;\n"))
def barrier_order(ir):
    """The membars and the warpsync of the last NAK IR of the kernel, in order: the release, the wait, the acquire."""
    last = ir[ir.rindex("NAK IR"):]
    return [("warpsync" if "warpsync" in l else "membar") for l in last.splitlines() if "warpsync" in l or "membar" in l]


check(barrier_order(ir_c)[-3:] == ["membar", "warpsync", "membar"], "the WARPSYNC is between a release and an acquire membar", barrier_order(ir_c))
for old_sm, expect in (("61", False), ("70", True), ("75", True), ("120", True)):
    prog = warp_barrier_program("\tbar.warp.sync -1;\n").replace("sm_120", "sm_" + old_sm)
    p_sm = subprocess.run([helper, "--sm", old_sm], input=prog.encode(), capture_output=True,
                          env=dict(os.environ, NAK_DEBUG="print", CUDA_NATIVE_PTX_UNVERIFIED="warp-sync"))
    check(p_sm.returncode == 0 and (b"warpsync" in p_sm.stderr) == expect and b"membar" in p_sm.stderr,
          "WARPSYNC is made from sm_70 on and not before (sm_" + old_sm + "), the membars always", (p_sm.returncode, expect))
check(rc_c == 0 and "warpsync 0xffffffff" in ir_c and "membar" in ir_c and "warpsync" not in ir_n,
      "bar.warp.sync -1 makes a WARPSYNC of the whole warp with the memory barriers, and the program without it has none", (rc_c, ir_c[-160:]))
check(rc_s == 0 and "warpsync 0x7" in ir_s, "bar.warp.sync 7 makes a WARPSYNC with the mask 7", (rc_s, ir_s[-160:]))
check(rc_r == 0 and re.search(r"warpsync %r\d+", ir_r) is not None, "bar.warp.sync with a register makes a WARPSYNC of that register", (rc_r, ir_r[-160:]))
rc_a, img_a, err_a = run_unverified(warp_barrier_program("\tbar.warp.sync 0xffffffff;\n"))
check(rc_c == 0 and rc_a == 0 and img_a == img_c and img_a != img_n and img_s != img_c,
      "the constants -1 and 0xffffffff make one code, which is not the code without the barrier and not the code of the mask 7", (rc_a, err_a[:100]))
# the member mask is 32 bits: a 64-bit register or a constant over 32 bits is refused
rc_w, _, err_w = run_unverified(warp_barrier_program("\t.reg .b64 %w;\n\tmov.u64 %w, 7;\n\tbar.warp.sync %w;\n"))
check(rc_w == 1 and err_w, "a 64-bit register as the member mask is refused", (rc_w, err_w[:120]))
rc_w, _, err_w = run_unverified(warp_barrier_program("\tbar.warp.sync 0x100000000;\n"))
check(rc_w == 1 and "member mask" in err_w, "a constant of more than 32 bits as the member mask is refused", (rc_w, err_w[:120]))
# where the warp is provably together the form is accepted (the card ran it there), whatever the switch says; in divergent code (a branch on the
# thread number, or a loop that some lanes leave) it is refused by name whatever the switch says: no switch opens it
DIVERGENT = "\t.reg .pred %pq;\n\tmov.u32 %r2, %tid.x;\n\tand.b32 %r2, %r2, 1;\n\tsetp.ne.u32 %pq, %r2, 0;\n\t@!%pq bra SKIP;\n\tbar.warp.sync -1;\nSKIP:\n"
UNIFORM_IF = ("\t.reg .pred %pq;\n\tmov.u32 %r2, %ctaid.x;\n\tsetp.ne.u32 %pq, %r2, 0;\n\t@!%pq bra SKIP;\n\tbar.warp.sync -1;\nSKIP:\n")
for switch in ("", "scale-thread", "warp-syncs", "warp", "warp-sync"):
    rc_d, img_d, err_d = run_unverified(warp_barrier_program("\tbar.warp.sync -1;\n"), switch)
    check(rc_d == 0 and img_d.startswith(b"NVPTXIMG"), "bar.warp.sync where the warp is together is accepted (switch '" + switch + "')", (rc_d, err_d[:160]))
    rc_u, img_u, err_u = run_unverified(warp_barrier_program(UNIFORM_IF), switch)
    check(rc_u == 0 and img_u.startswith(b"NVPTXIMG"), "bar.warp.sync under a branch on the block number is accepted (switch '" + switch + "')", (rc_u, err_u[:160]))
for switch in ("", "scale-thread", "warp-syncs", "warp", "warp-sync", "scale-thread,warp-sync"):
    rc_d, _, err_d = run_unverified(warp_barrier_program(DIVERGENT), switch)
    check(rc_d == 1 and "not provably executed by the whole warp together" in err_d and "UNVERIFIED" not in err_d and "move it out of the branch" in err_d,
          "bar.warp.sync under a branch on the thread number is refused whatever the switch says (switch '" + switch + "')", (rc_d, err_d[:160]))

# what is the same for the warp only because of the input is not "together": a branch on a value loaded from memory (the lanes may see different
# values when another block writes it, and the compiler cannot know what the input holds) is refused; a branch on the parameter, and a loop with
# a count that is a constant, are accepted; a loop that the lanes leave at different times is refused
LOADED = ("\t.reg .pred %pq;\n\tld.global.u32 %r2, [%rd1+16];\n\tsetp.ne.u32 %pq, %r2, 0;\n\t@!%pq bra SKIP;\n\tbar.warp.sync -1;\nSKIP:\n")
PARAM_IF = ("\t.reg .pred %pq;\n\tsetp.ne.u64 %pq, %rd1, 0;\n\t@!%pq bra SKIP;\n\tbar.warp.sync -1;\nSKIP:\n")
LOOP_UNIFORM = ("\t.reg .pred %pq;\n\tmov.u32 %r2, 0;\nAGAIN:\n\tbar.warp.sync -1;\n\tadd.u32 %r2, %r2, 1;\n\tsetp.lt.u32 %pq, %r2, 4;\n\t@%pq bra AGAIN;\n")
LOOP_DIVERGENT = ("\t.reg .pred %pq;\n\tmov.u32 %r2, %tid.x;\nAGAIN:\n\tbar.warp.sync -1;\n\tsub.u32 %r2, %r2, 1;\n\tsetp.ne.u32 %pq, %r2, 0;\n\t@%pq bra AGAIN;\n")
MASK_TID = "\tmov.u32 %r2, %tid.x;\n\tbar.warp.sync %r2;\n"
MASK_PARAM = "\tcvt.u32.u64 %r2, %rd1;\n\tor.b32 %r2, %r2, -1;\n\tbar.warp.sync %r2;\n"
# a function that holds the barrier is built into the kernel, so its barrier is where the call is: a call under a branch on the thread number is
# refused, a call at the top is accepted
def helper_program(call_site):
    return (".version 8.7\n.target sm_120\n.address_size 64\n.func helper()\n{\n\tbar.warp.sync -1;\n\tret;\n}\n"
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .pred %pq;\n\t.reg .b32 %r<3>;\n\tmov.u32 %r1, %tid.x;\n\tand.b32 %r1, %r1, 1;\n"
            "\tsetp.ne.u32 %pq, %r1, 0;\n" + call_site + "\tret;\n}\n")


rc_h1, _, err_h1 = run(["--sm", "120"], helper_program("\t@!%pq bra SKIP;\n\tcall helper, ();\nSKIP:\n"))
check(rc_h1 == 1 and "not provably executed by the whole warp together" in err_h1, "a function with the barrier called under a branch on the thread number is refused", (rc_h1, err_h1[:140]))
rc_h2, img_h2, err_h2 = run(["--sm", "120"], helper_program("\tcall helper, ();\n"))
check(rc_h2 == 0 and img_h2.startswith(b"NVPTXIMG"), "a function with the barrier called where the warp is together is accepted", (rc_h2, err_h2[:140]))
# an early return: the lanes that stay meet the barrier alone when the condition depends on the thread number; with a condition the same for the
# warp it is accepted; a break out of a loop followed by a barrier after the loop is accepted (the lanes meet again at the join of the loop)
RET_DIVERGENT = "\t.reg .pred %pq;\n\tmov.u32 %r2, %tid.x;\n\tsetp.ge.u32 %pq, %r2, 17;\n\t@%pq ret;\n\tbar.warp.sync -1;\n"
RET_UNIFORM = "\t.reg .pred %pq;\n\tmov.u32 %r2, %ctaid.x;\n\tsetp.ge.u32 %pq, %r2, 3;\n\t@%pq ret;\n\tbar.warp.sync -1;\n"
BREAK_THEN_BARRIER = ("\t.reg .pred %pq, %pl;\n\tmov.u32 %r2, %tid.x;\n\tsetp.ge.u32 %pq, %r2, 17;\n\tmov.u32 %r1, 0;\nAGAIN:\n\tadd.u32 %r1, %r1, 1;\n"
                      "\t@%pq bra OUT;\n\tsetp.lt.u32 %pl, %r1, 4;\n\t@%pl bra AGAIN;\nOUT:\n\tbar.warp.sync -1;\n")
for name, body, ok_expected in (("a branch on a value loaded from memory", LOADED, False), ("a branch on a kernel parameter", PARAM_IF, True),
                                ("a loop with a constant count", LOOP_UNIFORM, True), ("a loop that the lanes leave at different times", LOOP_DIVERGENT, False),
                                ("a return that only some lanes take, before it", RET_DIVERGENT, False), ("a return that all lanes take or none, before it", RET_UNIFORM, True),
                                ("a divergent break out of a loop, the barrier after the loop", BREAK_THEN_BARRIER, True),
                                ("a member mask that differs between the lanes", MASK_TID, False), ("a member mask made from a kernel parameter", MASK_PARAM, True)):
    rc_p, img_p, err_p = run_unverified(warp_barrier_program(body), "")
    check((rc_p == 0 and img_p.startswith(b"NVPTXIMG")) == ok_expected and (ok_expected or ("not provably executed" in err_p and "the mask" in err_p)),
          "bar.warp.sync under " + name + (" is accepted" if ok_expected else " is refused"), (rc_p, err_p[:140]))
for other in ("\tbar.warp.sync;\n", "\tbar.warp.arrive 7;\n", "\tbar.warp 7;\n"):
    for switch in ("warp-sync", ""):
        rc_x, _, err_x = run_unverified(warp_barrier_program(other), switch)
        check(rc_x == 1 and err_x and "not provably executed" not in err_x,
              "a barrier of the warp of another form is refused as that form, not for the switch (switch '" + switch + "'): " + other.strip(),
              (rc_x, err_x[:100]))

# "p ? *p : field": a selp between a pointer and the address of a field of the kernel parameter, and one load through the result (clang writes
# a scalar that is read through a pointer or taken from the parameter this way).  It is built as two accesses behind the predicate of the
# selp: the global load runs only on the side where the pointer is not null (a global load from address 0 is a fault on a card), the
# parameter is read on the other.  Checked in the NIR that NAK is given after its own optimisation (NAK_DEBUG=print), where a pass may
# have moved a load: the global load is in the block that the test "pointer is not zero" leads to, and in no other block.
SELP_PARAM = (".version 8.7\n.target sm_120\n.address_size 64\n.visible .entry k(.param .align 8 .b8 job[16], .param .u64 outp)\n{\n"
              "\t.reg .pred %p<3>;\n\t.reg .b32 %r<3>;\n\t.reg .b64 %rd<10>;\n\tmov.u64 %rd1, job;\n\tcvta.param.u64 %rd2, %rd1;\n"
              "\tld.param.u64 %rd3, [job+8];\n\tcvta.to.global.u64 %rd4, %rd3;\n\tsetp.eq.u64 %p1, %rd4, 0;\n"
              "\tselp.b64 %rd5, %rd2, %rd4, %p1;\n\tACCESS\n\tld.param.u64 %rd6, [outp];\n\tcvta.to.global.u64 %rd7, %rd6;\n"
              "\tst.global.b32 [%rd7], %r1;\n\tret;\n}\n")


def final_nir_blocks(program):
    """The blocks of the NIR of the compute shader as NAK is given it: (the text of each block by its name, the `goto` that ends the first)."""
    p = subprocess.run([helper, "--sm", "120"], input=program.encode(), capture_output=True, env=dict(os.environ, NAK_DEBUG="print"))
    text = p.stderr.decode(errors="replace")
    start = text.find("NIR for compute shader:")
    if start < 0:
        return p.returncode or 1, {}
    section = text[start:text.index("NAK IR:", start)]
    blocks, name = {}, None
    for line in section.splitlines():
        m = re.search(r"block (b\d+):", line)
        if m:
            name = m.group(1)
            blocks[name] = []
        elif name:
            blocks[name].append(line)
    return p.returncode, blocks


rc_sp, blocks_sp = final_nir_blocks(SELP_PARAM.replace("ACCESS", "ld.b32 %r1, [%rd5];"))
gotos = [(b, re.search(r"goto (b\d+) if %(\d+) else (b\d+)", "\n".join(lines))) for b, lines in blocks_sp.items()]
gotos = [(b, m) for b, m in gotos if m]
if rc_sp == 0 and len(gotos) == 1:
    head, m = gotos[0]
    taken, other, cond = m.group(1), m.group(3), m.group(2)
    tested = re.search(r"%" + cond + r" = ine %\d+, %\d+ \(0x0\)", "\n".join(blocks_sp[head])) is not None
    where = [b for b, lines in blocks_sp.items() if any("load_global_nv" in l for l in lines)]
    check(tested and where == [taken] and not any("load_global_nv" in l for l in blocks_sp[other]) and
          any("ldc_nv" in l and "base=32" in l for l in blocks_sp[other]),
          "p ? *p : field is two accesses: the global load only in the block taken when the pointer is not zero, the parameter read in the other",
          (tested, where, taken, other))
    check(all("access=none" in l for lines in blocks_sp.values() for l in lines if "load_global_nv" in l),
          "the global load of the split is not marked as one that may be speculated", None)
else:
    check(False, "p ? *p : field compiles and has one branch on the pointer", (rc_sp, [b for b, _ in gotos]))
# a store through such a selp has no copy that writes the parameter: it stays refused, by name
rc_st, _, err_st = run(["--sm", "120"], SELP_PARAM.replace("ACCESS", "mov.b32 %r1, 7;\n\tst.b32 [%rd5], %r1;"))
check(rc_st == 1 and "through" in err_st, "a store through the selp of a pointer and a parameter address is refused", (rc_st, err_st[:120]))

# an atom or a red through a selp of a pointer and a parameter address has no copy that may write a constant buffer: refused by name
for access in ("atom.global.add.u32 %r1, [%rd5], 1;", "atom.add.u32 %r1, [%rd5], 1;", "red.global.add.u32 [%rd5], 1;"):
    rc_at, _, err_at = run(["--sm", "120"], SELP_PARAM.replace("ACCESS", access + "\n\tmov.b32 %r1, 5;"))
    check(rc_at == 1 and "through" in err_at, "a selp of a pointer and a parameter address stays refused for " + access.split()[0], (rc_at, err_at[:120]))


# The same for the other sources, each in a program of its own: the address of a table with a pointer is split (as the parameter address is);
# a parameter address with a shared one, and a parameter address with a table address, have no global load to put behind the predicate and
# stay refused.
def selp_two(first, second, decls):
    return (".version 8.7\n.target sm_120\n.address_size 64\n" + decls + ".visible .entry k(.param .align 8 .b8 job[16], .param .u64 outp)\n{\n"
            "\t.reg .pred %p<3>;\n\t.reg .b32 %r<3>;\n\t.reg .b64 %rd<12>;\n\tmov.u64 %rd1, job;\n\tcvta.param.u64 %rd2, %rd1;\n"
            "\tld.param.u64 %rd3, [job+8];\n\tcvta.to.global.u64 %rd4, %rd3;\n\tmov.u64 %rd9, tab;\n\tcvta.const.u64 %rd10, %rd9;\n"
            "\tmov.u64 %rd11, sh;\n\tcvta.shared.u64 %rd8, %rd11;\n\tsetp.eq.u64 %p1, %rd4, 0;\n"
            "\tselp.b64 %rd5, " + first + ", " + second + ", %p1;\n\tld.b32 %r1, [%rd5];\n\tld.param.u64 %rd6, [outp];\n"
            "\tcvta.to.global.u64 %rd7, %rd6;\n\tst.global.b32 [%rd7], %r1;\n\tret;\n}\n")


SELP_DECLS = ".const .align 4 .b8 tab[16] = {1,0,0,0,2,0,0,0,3,0,0,0,4,0,0,0};\n.shared .align 4 .b8 sh[16];\n"
rc_tp, img_tp, err_tp = run(["--sm", "120"], selp_two("%rd10", "%rd4", SELP_DECLS))
check(rc_tp == 0 and img_tp.startswith(b"NVPTXIMG"), "a selp of a table address and a pointer is split for a read", (rc_tp, err_tp[:120]))
rc_tb, blocks_tb = final_nir_blocks(selp_two("%rd10", "%rd4", SELP_DECLS))
loads_tb = [b for b, lines in blocks_tb.items() if any("load_global_nv" in l for l in lines)]
check(rc_tb == 0 and len(loads_tb) == 1 and len(blocks_tb) >= 4,
      "the table-and-pointer split has its global load in one block of its own (a branch on the pointer, a join)", (rc_tb, loads_tb, len(blocks_tb)))
rc_ps, _, err_ps = run(["--sm", "120"], selp_two("%rd2", "%rd8", SELP_DECLS))
check(rc_ps == 1 and "through" in err_ps, "a selp of a parameter address and a shared address stays refused", (rc_ps, err_ps[:120]))
rc_pt, _, err_pt = run(["--sm", "120"], selp_two("%rd2", "%rd10", SELP_DECLS))
check(rc_pt == 1 and "through" in err_pt, "a selp of a parameter address and a table address stays refused", (rc_pt, err_pt[:120]))
# the value of the split reaches the result: the continuation block takes the global load from the block of the pointer and the parameter
# read from the other (the phi), and the load takes the pointer itself as its address
if rc_sp == 0 and len(gotos) == 1:
    cont = "\n".join(l for b, lines in blocks_sp.items() for l in lines if " = phi " in l)
    load_ids = [re.search(r"(%\d+) = @load_global_nv", l).group(1) for lines in blocks_sp.values() for l in lines if "load_global_nv" in l]
    ldc_ids = [re.search(r"(%\d+) = @ldc_nv.*base=32,", l).group(1) for lines in blocks_sp.values() for l in lines if re.search(r"@ldc_nv.*base=32,", l)]
    check(len(load_ids) == 1 and len(ldc_ids) == 1 and re.search(taken + r": " + load_ids[0] + r", " + other + r": " + ldc_ids[0], cont) is not None,
          "the result of the split takes the global load from the pointer's block and the parameter read from the other", (cont, load_ids, ldc_ids))

# An atom with no state space (an unoptimised build writes it so: the pointer is spilled to the stack and read back) takes the space of its
# address: a plain pointer is global, an address made by cvta.shared is shared; the code is the code of the instruction that names the
# space.  An address of local memory has no atomic and is refused by name.
def atom_program(body):
    return (".version 8.7\n.target sm_86\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<6>;\n"
            "\t.shared .align 4 .b8 sh[16];\n\t.local .align 4 .b8 lo[16];\n\tld.param.u64 %rd1, [p];\n\tmov.u32 %r2, 1;\n" + body +
            "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")


rc_ag, img_ag, err_ag = run(["--sm", "86"], atom_program("\tatom.add.u32 %r1, [%rd1], %r2;\n"))
rc_an, img_an, err_an = run(["--sm", "86"], atom_program("\tatom.global.add.u32 %r1, [%rd1], %r2;\n"))
check(rc_ag == 0 and rc_an == 0 and img_ag.startswith(b"NVPTXIMG") and img_ag == img_an,
      "an atom with no space through a plain pointer is the atom.global", (rc_ag, err_ag[:100], rc_an))
rc_sg, img_sg, err_sg = run(["--sm", "86"], atom_program("\tmov.u64 %rd3, sh;\n\tcvta.shared.u64 %rd4, %rd3;\n\tatom.add.u32 %r1, [%rd4], %r2;\n"))
rc_sn, img_sn, err_sn = run(["--sm", "86"], atom_program("\tmov.u64 %rd3, sh;\n\tatom.shared.add.u32 %r1, [%rd3], %r2;\n"))
check(rc_sg == 0 and rc_sn == 0 and img_sg.startswith(b"NVPTXIMG") and img_sg == img_sn and img_sg != img_ag,
      "an atom with no space through a cvta.shared address is the atom.shared, and not the atom.global", (rc_sg, err_sg[:100], rc_sn, err_sn[:100]))
rc_lg, _, err_lg = run(["--sm", "86"], atom_program("\tmov.u64 %rd3, lo;\n\tcvta.local.u64 %rd4, %rd3;\n\tatom.add.u32 %r1, [%rd4], %r2;\n"))
check(rc_lg == 1 and "needs .global or .shared" in err_lg, "an atom with no space through a local address is refused by name", (rc_lg, err_lg[:120]))

# A pointer of no known origin (read from memory) used with no state space takes the global space, and the compiler says so on standard error,
# by name and with the count; a pointer made global by cvta.to.global is known and has no warning.
def plain_pointer_program(access):
    return (".version 8.7\n.target sm_86\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<6>;\n"
            "\tld.param.u64 %rd1, [p];\n\tcvta.to.global.u64 %rd1, %rd1;\n\tld.global.u64 %rd2, [%rd1+8];\n" + access +
            "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n")


rc_w2, img_w2, err_w2 = run(["--sm", "86"], plain_pointer_program("\tld.b32 %r1, [%rd2];\n\tatom.add.u32 %r2, [%rd2], %r1;\n"))
check(rc_w2 == 0 and "warning: 2 accesses through a pointer of no known origin take the global space" in err_w2,
      "two accesses through a pointer read from memory, with no space, are counted in a warning", (rc_w2, err_w2[:200]))
rc_w1, img_w1, err_w1 = run(["--sm", "86"], plain_pointer_program("\tld.global.b32 %r1, [%rd2];\n"))
check(rc_w1 == 0 and "global space" not in err_w1, "an access that names .global has no warning", (rc_w1, err_w1[:200]))
rc_w0, img_w0, err_w0 = run(["--sm", "86"], atom_program("\tcvta.to.global.u64 %rd2, %rd1;\n\tld.b32 %r1, [%rd2];\n\tatom.add.u32 %r3, [%rd2], %r1;\n"))
check(rc_w0 == 0 and "global space" not in err_w0, "an access through a pointer made global by cvta.to.global has no warning", (rc_w0, err_w0[:200]))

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


FENCE_FIRST_SM = 70
FENCE_POST = "\tst.global.u32 [%rd1+4], 2;\n\tret;\n}\n"
FENCE_FORMS = [(op, scope) for op in ("membar.%s", "fence.sc.%s", "fence.acq_rel.%s",
                                      "fence.acquire.%s", "fence.release.%s")
               for scope in ("cta", "gpu", "sys")]
for sm in ALL_SMS:
    for op, scope in FENCE_FORMS:
        text = op % ("gl" if (op.startswith("membar") and scope == "gpu") else scope)
        rc, lines = final_code(sm, fence_pre(sm) + "\t" + text + ";\n" + FENCE_POST)
        if sm < FENCE_FIRST_SM and not op.startswith("membar"):
            # fence.* is a form of sm_70 and later (middle/forms.c): refused below it, with the target
            check(rc == 1, "SM %d: %s is refused below sm_%d" % (sm, text, FENCE_FIRST_SM),
                  "rc=%d" % rc)
            continue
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
REFUSED_ON_PURPOSE = {"spill_join_clang_o0.ptx": "an address that comes from a table or from a parameter of the kernel (or of a local object)"}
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

# The environment of the user does not change what is compiled: PTX_FDIV64_PATH once chose the short path of the f64 division alone,
# which is wrong outside its window.  The answer is the same bytes with the variable unset, short and long.
F64_ENV_PTX = (".version 8.0\n.target sm_86\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n"
               "\t.reg .b64 %rd<2>;\n\t.reg .f64 %d<4>;\n\tld.param.u64 %rd1, [p];\n"
               "\tld.global.f64 %d1, [%rd1];\n\tld.global.f64 %d2, [%rd1+8];\n"
               "\tdiv.rn.f64 %d3, %d1, %d2;\n\tsqrt.rn.f64 %d3, %d3;\n\trcp.rz.f64 %d3, %d3;\n"
               "\tst.global.f64 [%rd1], %d3;\n\tret;\n}\n")


def answer_with_env(value):
    env = dict(os.environ)
    env.pop("PTX_FDIV64_PATH", None)
    if value is not None:
        env["PTX_FDIV64_PATH"] = value
    p = subprocess.run([helper, "--sm", "86"], input=F64_ENV_PTX.encode(), capture_output=True, env=env)
    return p.returncode, p.stdout


rc_unset, out_unset = answer_with_env(None)
check(rc_unset == 0 and len(out_unset) > 0, "f64 div, sqrt and rcp build without the variable", "rc=%d" % rc_unset)
for value in ("short", "long", "nonsense"):
    rc_v, out_v = answer_with_env(value)
    check(rc_v == 0 and out_v == out_unset,
          "PTX_FDIV64_PATH=%s in the environment gives the same code as no variable" % value,
          "rc=%d, %d bytes against %d" % (rc_v, len(out_v), len(out_unset)))

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(0 if bad == 0 else 1)
