#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The kinds of the addresses of tables and of parameters (middle/constmark.c).

The address of an initialized object (a table: constant buffer 1) and the
address of a parameter of the kernel (constant buffer 0) are offsets into a
constant buffer, and no global access reads them.  Each case is a kernel and
the outcome the compiler must give: it builds and reads the buffer (a constant
load and no global load), or it is refused with the text of one reason.  The
cases are those of the reviews of 1e698d5 and 0ee483a97ed (a and b): clang's
output and hand written forms.

usage: nvptx_kinds_test.py NVPTX_COMPILE DATA_DIR
"""
import os
import subprocess
import sys

helper = sys.argv[1]
data = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "data")
ok = bad = 0

HEADER = ".version 9.0\n.target sm_80\n.address_size 64\n"
TABLES = (".const .align 4 .b32 ta[8] = {1, 2, 3, 4, 5, 6, 7, 8};\n"
          ".const .align 4 .b32 tb[8] = {9, 10, 11, 12, 13, 14, 15, 16};\n"
          ".global .align 4 .b32 ga[4] = {1, 2, 3, 4};\n"
          ".global .align 4 .b32 gb[4] = {5, 6, 7, 8};\n"
          ".global .align 4 .u32 cnt = 0;\n")

# The texts of the reasons (constaddr.c, constdata.c).
MIXED = "an address that comes from a table or from a parameter"
SPACE = "names a state space"
WRITES = "cannot be changed"
STORED = "which may hold the address of a table or of a parameter"
LEAK = "keeps the address of a table or of a parameter of the kernel in a local slot"
UNDEF = "whose value no instruction gives before it is read"


def compile_text(text):
    env = dict(os.environ, NAK_DEBUG="print")
    p = subprocess.run([helper, "--sm", "80"], input=text.encode(),
                       capture_output=True, env=env, timeout=120)
    err = p.stderr.decode(errors="replace")
    lines = [ln.strip() for ln in err.splitlines() if "// delay=" in ln]
    return p.returncode, err, lines


def kernel(body, decls="", funcs="", params="", extra_regs=""):
    return (HEADER + TABLES + funcs +
            ".visible .entry k(.param .u64 out, .param .u64 gp, .param .u64 li, "
            ".param .u32 c%s)\n{\n\t.reg .pred %%p<4>;\n\t.reg .b32 %%r<12>;\n"
            "\t.reg .b64 %%rd<24>;\n%s%s"
            "\tld.param.u64 %%rd1, [out];\n\tld.param.u64 %%rd8, [gp];\n"
            "\tld.param.u64 %%rd9, [li];\n\tld.param.u32 %%r1, [c];\n"
            "\tsetp.ne.u32 %%p1, %%r1, 0;\n" % (params, decls, extra_regs) +
            body + "\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n")


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


def builds(name, text, reads_constant=True, global_load=False):
    """The module builds, and it reads the constant buffer: a constant load, no global load.
    With global_load the read is of ordinary memory: a global load."""
    rc, err, lines = compile_text(text)
    final = "\n".join(lines)
    good = rc == 0 and (not reads_constant or
                        ("ld.global" not in final and "ldc" in final and
                         "c[0x1]" in final))
    if global_load:
        good = good and "ld.global" in final
    check(good, "builds: " + name, "rc=%d %s" % (rc, err.splitlines()[:1]))


def builds_region(name, text):
    """The module builds and reads a .global object from the module data region: a global
    load at the base the launch wrote in constant buffer 0 (0x18), no constant buffer 1."""
    rc, err, lines = compile_text(text)
    final = "\n".join(lines)
    check(rc == 0 and "ld.global" in final and "c[0x0][+0x18]" in final and "c[0x1]" not in final,
          "builds: " + name, "rc=%d %s" % (rc, err.splitlines()[:1]))


def refused(name, text, reason):
    rc, err, _ = compile_text(text)
    check(rc == 1 and reason in err, "refused: " + name, "rc=%d %s" % (rc, err.splitlines()[:1]))


SEL = "\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n\tselp.u64 %rd4, %rd2, %rd3, %p1;\n"
LD = "\tld.global.u32 %r2, [%rd4];\n"

# --- tables that are right ----------------------------------------------------
builds("a select of two tables, read with ld.global", kernel(SEL + LD))
builds("a select of two tables, read through the generic address", kernel(SEL + "\tld.u32 %r2, [%rd4+4];\n"))
builds("a select of two tables, moved and read", kernel(SEL + "\tmov.u64 %rd5, %rd4;\n" + LD.replace("rd4", "rd5")))
builds("min of two table addresses", kernel("\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n\tmin.u64 %rd4, %rd2, %rd3;\n" + LD))
builds("max of two table addresses", kernel("\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n\tmax.u64 %rd4, %rd2, %rd3;\n" + LD))
builds("a select of two tables, read with ld.const", kernel(SEL + "\tld.const.u32 %r2, [%rd4];\n"))
builds("a select of two tables, indexed by a 64-bit parameter (clang's t[i])",
       kernel(SEL + "\tadd.s64 %rd5, %rd4, %rd9;\n\tld.global.u32 %r2, [%rd5];\n"))
builds("the same after cvta.global", kernel(SEL + "\tcvta.global.u64 %rd5, %rd4;\n\tadd.s64 %rd6, %rd5, %rd9;\n"
                                           "\tld.global.u32 %r2, [%rd6];\n"))
builds("the table's address plus a 64-bit parameter", kernel("\tmov.u64 %rd2, ta;\n\tadd.s64 %rd5, %rd2, %rd9;\n"
                                                           "\tld.global.u32 %r2, [%rd5];\n"))
builds("a table read at a constant offset", kernel("\tmov.u64 %rd2, ta;\n\tld.global.u32 %r2, [%rd2+8];\n"))
builds("a table read by name", kernel("\tld.global.u32 %r2, [ta+4];\n"))
builds_region("an initialized .global object, read", kernel("\tmov.u64 %rd2, ga;\n\tld.global.u32 %r2, [%rd2+4];\n"))
builds_region("a select of two initialized .global objects",
       kernel("\tmov.u64 %rd2, ga;\n\tmov.u64 %rd3, gb;\n\tselp.u64 %rd4, %rd2, %rd3, %p1;\n" + LD))
builds("a pointer walked over a table in a loop",
       kernel("\tmov.u64 %rd4, ta;\n\tmov.u32 %r3, 0;\nLOOP:\n" + LD +
              "\tadd.u64 %rd4, %rd4, 4;\n\tadd.u32 %r3, %r3, 1;\n\tsetp.lt.u32 %p2, %r3, 3;\n\t@%p2 bra LOOP;\n"))
builds("an unguarded definition and a guarded one of the same kind",
       kernel("\tmov.u64 %rd4, ta;\n\t@%p1 mov.u64 %rd4, tb;\n" + LD))
builds("a chain of copies defined in reverse order in a loop (the fixed point)",
       kernel("\tmov.u32 %r3, 0;\nLOOP:\n\tld.global.u32 %r2, [%rd7];\n\tmov.u64 %rd7, %rd6;\n\tmov.u64 %rd6, %rd5;\n"
              "\tmov.u64 %rd5, ta;\n\tadd.u32 %r3, %r3, 1;\n\tsetp.lt.u32 %p2, %r3, 4;\n\t@%p2 bra LOOP;\n"))
builds("the difference of two addresses of one table is data",
       kernel("\tmov.u64 %rd2, ta;\n\tadd.u64 %rd3, %rd2, 16;\n\tsub.u64 %rd5, %rd3, %rd2;\n"
              "\tadd.u64 %rd6, %rd8, %rd5;\n\tld.global.u32 %r2, [%rd6];\n"), reads_constant=False,
       global_load=True)
builds("a compare of two table addresses is a truth value",
       kernel("\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n\tsetp.eq.u64 %p2, %rd2, %rd3;\n"
              "\tselp.u32 %r2, 1, 0, %p2;\n"), reads_constant=False)
# mad.lo of a plain index and stride plus an address is the address moved (an element of a
# table of structs), and the width of a shared address may change (clang's cvt.u32.u64)
builds("mad.lo of an index, a stride and a table address",
       kernel("\tmov.u64 %rd2, ta;\n\tmad.lo.s64 %rd5, %rd9, 4, %rd2;\n\tld.global.u32 %r2, [%rd5];\n"))
builds("mad.lo of an index, a stride and a table address, read at an offset",
       kernel("\tmov.u64 %rd2, ta;\n\tmad.lo.s64 %rd5, %rd9, 4, %rd2;\n\tld.global.u32 %r2, [%rd5+4];\n"))
refused("mad.lo with the address as a factor", kernel("\tmov.u64 %rd2, ta;\n\tmad.lo.s64 %rd5, %rd2, 4, %rd9;\n"
                                                       "\tld.global.u32 %r2, [%rd5];\n"), MIXED)
refused("mad.hi of a table address", kernel("\tmov.u64 %rd2, ta;\n\tmad.hi.s64 %rd5, %rd9, 4, %rd2;\n"
                                             "\tld.global.u32 %r2, [%rd5];\n"), MIXED)
refused("mad.lo of two table addresses", kernel("\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n"
                                                 "\tmad.lo.s64 %rd5, %rd9, 4, %rd2;\n\tadd.s64 %rd6, %rd5, %rd3;\n"
                                                 "\tld.global.u32 %r2, [%rd6];\n"), MIXED)
SHARED = ".shared .align 16 .b8 sh[256];\n"
SHARED_NARROW = ("\tmov.u64 %rd2, sh;\n\tmad.lo.s64 %rd5, %rd9, 4, %rd2;\n\tcvt.u32.u64 %r4, %rd5;\n"
                 "\tcvt.u64.u32 %rd6, %r4;\n\tld.u32 %r2, [%rd6];\n")
builds("a shared address moved by mad.lo, read", kernel(SHARED_NARROW, decls="\t" + SHARED), reads_constant=False)
refused("a table address narrowed by cvt and read through the 64-bit copy",
        kernel("\tmov.u64 %rd2, ta;\n\tcvt.u32.u64 %r4, %rd2;\n\tcvt.u64.u32 %rd5, %r4;\n"
               "\tld.global.u32 %r2, [%rd5];\n"), MIXED)
# only the 32 and 64 bit conversions of a shared address keep it: a narrower one loses the bits
# (an address of 0x10000 or more is 0 as 16 bits) and a sign extension is not the same value
HALF = "\t.reg .b16 %h<3>;\n"
SHARED_BIG = "\tmov.u64 %rd2, sh;\n\tadd.u64 %rd5, %rd2, 65536;\n"
for name, narrow, widen in (("cvt.u16.u64 and back", "cvt.u16.u64 %h1, %rd5;", "cvt.u64.u16 %rd6, %h1;"),
                            ("cvt.u16.u64 and cvt.u32.u16", "cvt.u16.u64 %h1, %rd5;", "cvt.u32.u16 %r4, %h1;\n\tcvt.u64.u32 %rd6, %r4;"),
                            ("cvt.s32.s64 and cvt.s64.s32", "cvt.s32.s64 %r4, %rd5;", "cvt.s64.s32 %rd6, %r4;")):
    refused("a shared address through " + name,
            kernel(SHARED_BIG + "\t" + narrow + "\n\t" + widen + "\n\tld.u32 %r2, [%rd6];\n",
                   decls="\t" + SHARED, extra_regs=HALF), MIXED)
builds("a shared address through cvt.u32.u64 and cvt.u64.u32",
       kernel(SHARED_BIG + "\tcvt.u32.u64 %r4, %rd5;\n\tcvt.u64.u32 %rd6, %r4;\n\tld.u32 %r2, [%rd6];\n",
              decls="\t" + SHARED), reads_constant=False)
# -O0: the address through a local slot named directly (the frame), and a lookup whose
# loaded value is data and is stored in a slot as well
FRAME = ".local .align 8 .b8 dep[32];\n"
SPILL = ("\tmov.u64 %rd10, dep;\n\tcvta.local.u64 %rd11, %rd10;\n"
         "\tmov.u64 %rd2, ta;\n\tst.local.u64 [%rd11+8], %rd2;\n\tld.local.u64 %rd4, [%rd11+8];\n")
builds("the address through a local slot (the -O0 spill), ld.global", kernel(SPILL + LD, decls="\t" + FRAME))
builds("the address through a local slot, the generic load", kernel(SPILL + "\tld.u32 %r2, [%rd4];\n", decls="\t" + FRAME))
builds("a value read from a table is data (the -O0 lookup)",
       kernel(SPILL + LD + "\tst.local.u32 [%rd11+16], %r2;\n\tld.local.u32 %r5, [%rd11+16];\n"
              "\tcvt.u64.u32 %rd6, %r5;\n\tadd.u64 %rd7, %rd8, %rd6;\n\tld.global.u32 %r2, [%rd7];\n",
              decls="\t" + FRAME), reads_constant=False)

# --- tables that are refused ----------------------------------------------------
refused("a table and a global pointer selected, read with ld.global",
        kernel("\tmov.u64 %rd2, ta;\n\tselp.u64 %rd4, %rd2, %rd8, %p1;\n" + LD), MIXED)
# (a read through the generic address is split behind the predicate of the selp since the selp of a pointer and a constant-buffer address was
# allowed for a read: the table is read as a table in one copy, the pointer as global in the other)
builds("a table and a global pointer selected, read through the generic address: two accesses",
       kernel("\tmov.u64 %rd2, ta;\n\tselp.u64 %rd4, %rd2, %rd8, %p1;\n\tld.u32 %r2, [%rd4];\n"),
       reads_constant=False, global_load=True)
builds("a table's address read as a shared address (cvta.shared)",
        kernel(SEL + "\tcvta.shared.u64 %rd5, %rd4;\n\tld.shared.u32 %r2, [%rd5];\n"), reads_constant=False)
refused("min of a table address and a global pointer", kernel("\tmov.u64 %rd2, ta;\n\tmin.u64 %rd4, %rd2, %rd8;\n" + LD), MIXED)
refused("max of a table address and a global pointer", kernel("\tmov.u64 %rd2, ta;\n\tmax.u64 %rd4, %rd2, %rd8;\n" + LD), MIXED)
refused("a table read with a shared modifier", kernel(SEL + "\tld.shared.u32 %r2, [%rd4];\n"), SPACE)
refused("a table read with a local modifier", kernel(SEL + "\tld.local.u32 %r2, [%rd4];\n"), SPACE)
refused("the halves put together",
        kernel(SEL + "\tmov.b64 {%r4, %r5}, %rd4;\n\tmov.b64 %rd6, {%r4, %r5};\n" + LD.replace("rd4", "rd6")), MIXED)
refused("the address cut to 32 bits and widened",
        kernel(SEL + "\tcvt.u32.u64 %r4, %rd4;\n\tcvt.u64.u32 %rd6, %r4;\n" + LD.replace("rd4", "rd6")), MIXED)
refused("the address masked", kernel(SEL + "\tand.b64 %rd6, %rd4, 0xffffffff;\n" + LD.replace("rd4", "rd6")), MIXED)
refused("the address shifted", kernel(SEL + "\tshr.u64 %rd6, %rd4, 1;\n" + LD.replace("rd4", "rd6")), MIXED)
refused("a bit field of the address", kernel(SEL + "\tcvt.u32.u64 %r6, %rd4;\n\tbfe.u32 %r4, %r6, 0, 8;\n"
                                             "\tcvt.u64.u32 %rd6, %r4;\n\tadd.u64 %rd7, %rd8, %rd6;\n"
                                             + LD.replace("rd4", "rd7")), MIXED)
refused("a shuffle of the halves", kernel(SEL + "\tmov.b64 {%r4, %r5}, %rd4;\n\tshfl.sync.idx.b32 %r6, %r4, 0, 0x1f, 0xffffffff;\n"
                                          "\tmov.b64 %rd6, {%r6, %r5};\n" + LD.replace("rd4", "rd6")), MIXED)
refused("the address stored to global memory",
        kernel(SEL + "\tst.global.u64 [%rd8+16], %rd4;\n"), STORED)
refused("the address stored to shared memory",
        kernel(SEL + "\tst.shared.u64 [sh], %rd4;\n", decls="\t.shared .align 8 .b8 sh[8];\n"), STORED)
refused("a table's name stored", kernel("\tmov.u64 %rd2, ta;\n\tst.shared.u64 [sh], %rd2;\n", decls="\t.shared .align 8 .b8 sh[8];\n"), STORED)
refused("the address stored by a vector store",
        kernel(SEL + "\tst.global.v2.u64 [%rd8+16], {%rd2, %rd3};\n"), STORED)
refused("the address stored by an atomic exchange",
        kernel(SEL + "\tatom.global.exch.b64 %rd6, [%rd8+16], %rd4;\n"), STORED)
refused("the address as the value of a red", kernel(SEL + "\tred.global.add.u64 [%rd8+16], %rd4;\n"), STORED)
refused("the address stored through a pointer",
        kernel(SEL + "\tst.u64 [%rd9], %rd4;\n"), STORED)
ID_FUNC = (".func (.param .b64 func_retval0) idf(.param .b64 a)\n{\n\t.reg .b64 %rd<3>;\n"
           "\tld.param.b64 %rd1, [a];\n\tst.param.b64 [func_retval0+0], %rd1;\n\tret;\n}\n")
CALL = ("\tmov.u64 %rd2, ta;\n\t{\n\t.param .b64 param0;\n\t.param .b64 retval0;\n"
        "\tst.param.b64 [param0+0], %rd2;\n\tcall.uni (retval0), idf, (param0);\n"
        "\tld.param.b64 %rd4, [retval0+0];\n\t}\n" + LD)
builds("the address passed to a function", kernel(CALL, funcs=ID_FUNC))
TAB_FUNC = (".func (.param .b64 func_retval0) gettab()\n{\n\t.reg .b64 %rd<3>;\n\tmov.u64 %rd1, ta;\n"
            "\tst.param.b64 [func_retval0+0], %rd1;\n\tret;\n}\n")
builds("the address returned by a function",
        kernel("\t{\n\t.param .b64 retval0;\n\tcall.uni (retval0), gettab, ();\n\tld.param.b64 %rd4, [retval0+0];\n\t}\n" + LD,
               funcs=TAB_FUNC))
PICK = (".func pick(.param .b64 pp)\n{\n\t.reg .b64 %rd<4>;\n\tld.param.b64 %rd1, [pp];\n"
        "\tmov.u64 %rd2, tb;\n\tst.u64 [%rd1], %rd2;\n\tret;\n}\n")
refused("a function stores the address through the pointer of the caller's slot (pick(&t, c))",
        kernel("\tmov.u64 %rd10, dep;\n\tcvta.local.u64 %rd11, %rd10;\n\t{\n\t.param .b64 param0;\n"
               "\tst.param.b64 [param0+0], %rd11;\n\tcall.uni pick, (param0);\n\t}\n"
               "\tld.local.u64 %rd4, [%rd11];\n" + LD, decls="\t" + FRAME, funcs=PICK), LEAK)
refused("a load through a pointer when the frame's address is stored (it escapes) and a slot holds a table address",
        kernel(SPILL + "\tst.u64 [%rd9], %rd11;\n\tld.u64 %rd5, [%rd9];\n\tld.u64 %rd6, [%rd5+8];\n"
               + LD.replace("rd4", "rd6"), decls="\t" + FRAME), LEAK)
builds("a load through a pointer when an address inside the frame is made (it escapes)",
        kernel(SPILL + "\tadd.u64 %rd12, %rd11, 8;\n\tld.u64 %rd5, [%rd9];\n\tld.u64 %rd6, [%rd5];\n"
               + LD.replace("rd4", "rd6"), decls="\t" + FRAME), reads_constant=False)
builds("a load through a pointer when the frame's address never escapes (the -O0 `in[i]`)",
       kernel(SPILL + "\tld.u32 %r5, [%rd9];\n\tcvt.u64.u32 %rd6, %r5;\n\tand.b64 %rd7, %rd6, 7;\n"
              "\tshl.b64 %rd13, %rd7, 2;\n\tadd.u64 %rd14, %rd4, %rd13;\n\tld.global.u32 %r2, [%rd14];\n",
              decls="\t" + FRAME), reads_constant=False)
builds("a store through a pointer may have overwritten a slot that holds a table address (the frame escapes)",
        kernel(SPILL + "\tadd.u64 %rd12, %rd11, 8;\n\tst.u64 [%rd9+16], %rd8;\n\tld.local.u64 %rd6, [%rd11+8];\n"
               + LD.replace("rd4", "rd6"), decls="\t" + FRAME), reads_constant=False)
builds("a store through a pointer when the frame never escapes leaves the slot as it was",
       kernel(SPILL + "\tst.u64 [%rd9+16], %rd8;\n\tld.local.u64 %rd6, [%rd11+8];\n"
              + LD.replace("rd4", "rd6"), decls="\t" + FRAME))
LOC = "\tmov.u64 %rd10, dep;\n\tcvta.local.u64 %rd11, %rd10;\n"
READ_FUNC = (".func rd(.param .b64 pp)\n{\n\t.reg .b64 %rd<4>;\n\t.reg .b32 %r<2>;\n"
             "\tld.param.b64 %rd1, [pp];\n\tld.u64 %rd2, [%rd1];\n\tld.global.u32 %r1, [%rd2];\n\tret;\n}\n")
refused("a pointer into the slot that holds a table address passed to a function that reads it back",
        kernel(SPILL + "\tadd.u64 %rd12, %rd11, 8;\n\t{\n\t.param .b64 param0;\n\tst.param.b64 [param0+0], %rd12;\n"
               "\tcall.uni rd, (param0);\n\t}\n\tmov.u32 %r2, 0;\n", decls="\t" + FRAME, funcs=READ_FUNC), LEAK)
refused("the frame's address passed to a function when a slot holds a table address",
        kernel(SPILL + "\t{\n\t.param .b64 param0;\n\tst.param.b64 [param0+0], %rd11;\n"
               "\tcall.uni rd, (param0);\n\t}\n\tmov.u32 %r2, 0;\n", decls="\t" + FRAME, funcs=READ_FUNC), LEAK)
builds("the frame's address passed to a function when no slot holds a table address",
       kernel(LOC + "\t{\n\t.param .b64 param0;\n\tst.param.b64 [param0+0], %rd11;\n"
              "\tcall.uni rd, (param0);\n\t}\n\tmov.u32 %r2, 0;\n", decls="\t" + FRAME, funcs=READ_FUNC),
       reads_constant=False)
builds("a vector load of two slots, one of which holds a table address",
        kernel(LOC + "\tmov.u64 %rd2, ta;\n\tst.local.u64 [%rd11], %rd8;\n\tst.local.u64 [%rd11+8], %rd2;\n"
               "\tld.local.v2.u64 {%rd4, %rd5}, [%rd11];\n" + LD.replace("rd4", "rd5"), decls="\t" + FRAME))
builds("a vector load of two slots that hold data",
       kernel(LOC + "\tst.local.u64 [%rd11], %rd8;\n\tst.local.u64 [%rd11+8], %rd9;\n"
              "\tld.local.v2.u64 {%rd4, %rd5}, [%rd11];\n" + LD.replace("rd4", "rd5"), decls="\t" + FRAME),
       reads_constant=False)
builds("a ballot (a predicate source) is data: an index added to a table address",
       kernel("\tvote.sync.ballot.b32 %r6, %p1, 0xffffffff;\n\tand.b32 %r6, %r6, 3;\n\tcvt.u64.u32 %rd6, %r6;\n"
              "\tshl.b64 %rd6, %rd6, 2;\n\tmov.u64 %rd2, ta;\n\tadd.u64 %rd4, %rd2, %rd6;\n" + LD))
builds("the difference of an address inside the frame and its start is data",
       kernel(LOC + "\tadd.u64 %rd12, %rd11, 8;\n\tsub.u64 %rd13, %rd12, %rd11;\n\tadd.u64 %rd14, %rd8, %rd13;\n"
              "\tld.global.u32 %r2, [%rd14];\n", decls="\t" + FRAME), reads_constant=False)
refused("a select of a table and a register no instruction defines",
        kernel("\tmov.u64 %rd2, ta;\n\tselp.u64 %rd4, %rd2, %rd5, %p1;\n" + LD), MIXED)
refused("a guarded copy of a table address, copied again",
        kernel("\tmov.u64 %rd2, ta;\n\t@%p1 mov.u64 %rd4, %rd2;\n\tmov.u64 %rd5, %rd4;\n" + LD.replace("rd4", "rd5")), MIXED)
refused("a pointer to the frame split into halves and put together, stored, when a slot holds a table address",
        kernel(SPILL + "\tmov.b64 {%r4, %r5}, %rd11;\n\tmov.b64 %rd12, {%r4, %r5};\n\t{\n\t.param .b64 param0;\n"
               "\tst.param.b64 [param0+0], %rd12;\n\tcall.uni rd, (param0);\n\t}\n\tmov.u32 %r2, 0;\n",
               decls="\t" + FRAME, funcs=READ_FUNC), LEAK)
refused("a pointer to the frame stored in a slot, read back and passed, when a slot holds a table address",
        kernel(SPILL + "\tst.local.u64 [%rd11+16], %rd11;\n\tld.local.u64 %rd12, [%rd11+16];\n\t{\n\t.param .b64 param0;\n"
               "\tst.param.b64 [param0+0], %rd12;\n\tcall.uni rd, (param0);\n\t}\n\tmov.u32 %r2, 0;\n",
               decls="\t" + FRAME, funcs=READ_FUNC), LEAK)
refused("a pointer to the frame masked, passed, when a slot holds a table address",
        kernel(SPILL + "\tand.b64 %rd12, %rd11, -1;\n\t{\n\t.param .b64 param0;\n"
               "\tst.param.b64 [param0+0], %rd12;\n\tcall.uni rd, (param0);\n\t}\n\tmov.u32 %r2, 0;\n",
               decls="\t" + FRAME, funcs=READ_FUNC), LEAK)
refused("a table address read back through a copy of the frame's address and written through",
        kernel(SPILL + "\tmov.u64 %rd12, %rd11;\n\tld.local.u64 %rd5, [%rd12+8];\n\tst.global.u32 [%rd5], %r1;\n",
               decls="\t" + FRAME), WRITES)
refused("a table address half overwritten by a store of another width, read back whole",
        kernel(SPILL + "\tst.local.u32 [%rd11+8], %r1;\n\tld.local.u64 %rd5, [%rd11+8];\n" + LD.replace("rd4", "rd5"),
               decls="\t" + FRAME), MIXED)
builds("a register that held the frame's address is overwritten, then a slot is read (no escape)",
       kernel(SPILL + "\tmov.u64 %rd12, %rd11;\n\tmov.u64 %rd12, 0;\n\tld.local.u64 %rd6, [%rd11+8];\n"
              + LD.replace("rd4", "rd6"), decls="\t" + FRAME))
builds("an address inside the frame minus the frame's start is an offset into a table",
       kernel(LOC + "\tadd.u64 %rd12, %rd11, 8;\n\tsub.u64 %rd13, %rd12, %rd11;\n\tmov.u64 %rd2, ta;\n"
              "\tadd.u64 %rd4, %rd2, %rd13;\n" + LD, decls="\t" + FRAME))
refused("a table address stored with st.global through the frame's address",
        kernel(SPILL + "\tst.global.u64 [%rd11+16], %rd2;\n\tmov.u32 %r2, 0;\n", decls="\t" + FRAME), SPACE)
FRAME2 = FRAME + "\t.local .align 8 .b8 dep2[32];\n"
TWO = ("\tmov.u64 %rd10, dep;\n\tcvta.local.u64 %rd11, %rd10;\n\tmov.u64 %rd14, dep2;\n\tcvta.local.u64 %rd13, %rd14;\n"
       "\t@%p1 bra LA;\n\tmov.u64 %rd4, %rd11;\n\tbra LB;\nLA:\n\tmov.u64 %rd4, %rd13;\nLB:\n"
       "\tld.u64 %rd5, [%rd4];\n" + LD.replace("rd4", "rd5"))
refused("the address of one of two frames, by the ways of a branch, when a slot holds a table address",
        kernel("\tmov.u64 %rd10, dep;\n\tcvta.local.u64 %rd11, %rd10;\n\tmov.u64 %rd2, ta;\n\tst.local.u64 [%rd11], %rd2;\n"
               "\tmov.u64 %rd14, dep2;\n\tcvta.local.u64 %rd13, %rd14;\n\t@%p1 bra LA;\n\tmov.u64 %rd4, %rd11;\n"
               "\tbra LB;\nLA:\n\tmov.u64 %rd4, %rd13;\nLB:\n\tld.u64 %rd5, [%rd4];\n" + LD.replace("rd4", "rd5"),
               decls="\t" + FRAME2), MIXED)
builds("the address of one of two frames, by the ways of a branch, when no slot holds a table address",
       kernel(TWO, decls="\t" + FRAME2), reads_constant=False)
builds("the frame's address stored by a vector store, when a slot holds a table address",
        kernel(SPILL + "\tmov.u64 %rd12, %rd11;\n\tst.local.v2.u64 [%rd11+16], {%rd11, %rd12};\n\tmov.u32 %r2, 0;\n",
               decls="\t" + FRAME), reads_constant=False)
# every position of an operand: the address of a frame used there, when a slot holds a table address
def frame_use(use):
    return kernel(SPILL + use + "\tmov.u32 %r2, 0;\n", decls="\t" + FRAME)
refused("the frame's address as the address of a red (operand 0)", frame_use("\tred.add.u32 [%rd11+24], 1;\n"), LEAK)
refused("the frame's address as the address of an atom (operand 1)", frame_use("\tatom.add.u32 %r5, [%rd11+24], 1;\n"), LEAK)
builds("the frame's address as a select operand (operand 1)", frame_use("\tselp.u64 %rd12, %rd11, %rd8, %p1;\n"), reads_constant=False)
builds("the frame's address as the second operand of an add (operand 2)", frame_use("\tadd.u64 %rd12, %rd8, %rd11;\n"), reads_constant=False)
builds("the frame's address compared (operand 2 of a setp)", frame_use("\tsetp.eq.u64 %p2, %rd8, %rd11;\n"), reads_constant=False)
refused("the frame's address as the third operand of a mad (operand 3)", frame_use("\tmad.lo.u64 %rd12, %rd8, 2, %rd11;\n"), LEAK)
builds("the frame's address as the base of a ld and of a st, and copied by mov and cvta",
       frame_use("\tmov.u64 %rd12, %rd11;\n\tst.local.u32 [%rd12+24], %r1;\n\tld.local.u32 %r3, [%rd11+24];\n"),
       reads_constant=False)
# the counting of addresses and where an address may be stored
refused("a table address plus another table address", kernel("\tmov.u64 %rd2, ta;\n\tmov.u64 %rd3, tb;\n\tadd.u64 %rd5, %rd2, %rd3;\n" + LD.replace("rd4", "rd5")), MIXED)
SHARED_OBJ = ".shared .align 8 .b8 shobj[64];\n"
UNKNOWN = "a pointer read from memory in a program"
refused("a shared address stored to global memory makes every pointer loaded after it unknown",
        kernel("\tmov.u64 %rd2, shobj;\n\tcvta.shared.u64 %rd3, %rd2;\n\tst.global.u64 [%rd8+16], %rd3;\n"
               "\tld.global.u64 %rd4, [%rd8+24];\n\tld.u32 %r2, [%rd4];\n", funcs=SHARED_OBJ), UNKNOWN)
builds("a pointer loaded from memory is plain when no address was stored there",
       kernel("\tmov.u64 %rd2, shobj;\n\tcvta.shared.u64 %rd3, %rd2;\n\tld.u32 %r5, [%rd3];\n"
              "\tld.global.u64 %rd4, [%rd8+24];\n\tld.u32 %r2, [%rd4];\n", funcs=SHARED_OBJ), reads_constant=False)
refused("a load through an address inside the frame reads what the slots of the frame hold (a table address)",
       kernel(SPILL + "\tadd.u64 %rd12, %rd11, 8;\n\tld.u64 %rd4, [%rd12];\n" + LD, decls="\t" + FRAME), MIXED)
rc, err, lines = compile_text(kernel("\tcvta.shared.u64 %rd4, %rd8;\n\tld.u32 %r2, [%rd4];\n"))
check(rc == 0 and any("ld.shared" in l for l in lines),
      "a kernel argument made shared by cvta.shared is read as shared memory", "rc=%d" % rc)
refused("a shared object read with an explicit global access", kernel("\tld.global.u32 %r2, [shobj];\n", funcs=SHARED_OBJ), "does not point into")
refused("a shared address exchanged into global memory makes every pointer loaded after it unknown",
        kernel("\tmov.u64 %rd2, shobj;\n\tcvta.shared.u64 %rd3, %rd2;\n\tatom.global.exch.b64 %rd5, [%rd8+16], %rd3;\n"
               "\tld.global.u64 %rd4, [%rd8+24];\n\tld.u32 %r2, [%rd4];\n", funcs=SHARED_OBJ), UNKNOWN)
builds("a slot nobody wrote holds data: it can be stored",
       kernel(SPILL + "\tld.local.u64 %rd6, [%rd11+16];\n\tst.global.u64 [%rd8+8], %rd6;\n", decls="\t" + FRAME),
       reads_constant=False)
refused("a local object read with an explicit global access", kernel("\tld.global.u32 %r2, [dep];\n", decls="\t" + FRAME), "does not point into")
builds("a register that holds the old value of an atomic is not a stored address",
       kernel("\tmov.u64 %rd2, shobj;\n\tcvta.shared.u64 %rd3, %rd2;\n\tatom.global.exch.b64 %rd3, [%rd8+16], 1;\n"
              "\tld.global.u64 %rd4, [%rd8+24];\n\tld.u32 %r2, [%rd4];\n", funcs=SHARED_OBJ), reads_constant=False)
refused("a load of the halves of a stored address",
        kernel(SPILL + "\tld.local.u32 %r4, [%rd11+8];\n\tld.local.u32 %r5, [%rd11+12];\n"
               "\tmov.b64 %rd6, {%r4, %r5};\n" + LD.replace("rd4", "rd6"), decls="\t" + FRAME), MIXED)
refused("a register that no instruction defines", kernel(LD.replace("rd4", "rd5") + "\tmov.u64 %rd2, ta;\n"), MIXED)
refused("a register defined by a guarded move only", kernel("\t@%p1 mov.u64 %rd4, ta;\n" + LD), MIXED)
refused("a table and zero selected", kernel("\tmov.u64 %rd2, ta;\n\tselp.u64 %rd4, %rd2, 0, %p1;\n" + LD), MIXED)
refused("the address in a loop that also takes a global pointer",
        kernel("\tmov.u64 %rd4, ta;\n\tmov.u32 %r3, 0;\nLOOP:\n" + LD +
               "\tmov.u64 %rd4, %rd8;\n\tadd.u32 %r3, %r3, 1;\n\tsetp.lt.u32 %p2, %r3, 3;\n\t@%p2 bra LOOP;\n"), MIXED)
# an address of a local object and a pointer of another kind (the guess of the space of a pointer, #2965)
LOCAL_SEL = ("\tmov.u64 %rd10, dep;\n\tcvta.local.u64 %rd11, %rd10;\n")
# the access that follows the selp is built twice, one copy for each address (middle/splitaddr.c)
builds("an address of a local object and a global pointer selected, read with a generic load",
       kernel(LOCAL_SEL + "\tselp.u64 %rd4, %rd11, %rd8, %p1;\n\tld.u32 %r2, [%rd4];\n", decls="\t" + FRAME),
       reads_constant=False, global_load=True)
refused("an address of a local object and a global pointer, selected, then offset by a 64-bit parameter",
        kernel(LOCAL_SEL + "\tselp.u64 %rd4, %rd11, %rd8, %p1;\n\tadd.s64 %rd5, %rd4, %rd9;\n\tld.u32 %r2, [%rd5];\n",
               decls="\t" + FRAME), MIXED)
refused("an address of a local object and a global pointer in the two ways of a branch",
        kernel(LOCAL_SEL + "\t@%p1 bra LA;\n\tmov.u64 %rd4, %rd8;\n\tbra LB;\nLA:\n\tmov.u64 %rd4, %rd11;\nLB:\n"
               "\tld.u32 %r2, [%rd4];\n", decls="\t" + FRAME), MIXED)
refused("a pointer chase through the same register (a local address, then what it holds)",
        kernel(LOCAL_SEL + "\tst.u64 [%rd11], %rd8;\n\tld.u64 %rd11, [%rd11];\n\tst.u32 [%rd11], %r1;\n"
               "\tmov.u32 %r2, 0;\n", decls="\t" + FRAME), MIXED)
builds("the addresses of two local objects selected, written with .local",
       kernel(LOCAL_SEL + "\tselp.u64 %rd4, %rd11, %rd11, %p1;\n\tst.local.u32 [%rd4], %r1;\n\tld.local.u32 %r2, [%rd4];\n",
              decls="\t" + FRAME), reads_constant=False)
# atomics and stores on a .global object are built (it is writable memory of the
# module data region): the features test moddata.c shows the address and the values of
# each.  A .const object stays read only, and an atomic on it is refused:
refused("atom.add on a .const object", kernel("\tatom.global.add.u32 %r2, [ta], 1;\n"), WRITES)
refused("red.add on a .const object", kernel("\tred.global.add.u32 [ta], 1;\n\tmov.u32 %r2, 0;\n"), WRITES)
refused("a store to a .const object", kernel("\tmov.u64 %rd6, ta;\n\tst.global.u32 [%rd6], 1;\n\tmov.u32 %r2, 0;\n"), WRITES)
# a table holding the address of another table
refused("a table of pointers to tables",
        HEADER + TABLES + ".const .align 8 .u64 ptrs[2] = {ta, tb};\n.visible .entry k()\n{\n\tret;\n}\n",
        "the address of")

# --- an access through a lost address (the review of 9726964) -------------------
# The access is believed where the instruction names .local: what it reads may
# then be the address of anything, and what it writes may be in any slot of the
# kernel.  The five cases are the ones of the review.
LOST = """.version 8.0
.target sm_80
.address_size 64
.const .align 4 .b32 ta[4] = {1,2,3,4};
.shared .align 8 .b8 sh[64];
.visible .entry k(.param .u64 p, .param .u32 c, .param .align 8 .b8 s[16])
{
.reg .pred %p<4>; .reg .b32 %r<9>; .reg .b64 %rd<20>; .local .align 8 .b8 sp[32];
ld.param.u64 %rd1,[p]; cvta.to.global.u64 %rd1,%rd1; ld.param.u32 %r1,[c]; setp.eq.u32 %p1,%r1,0;
mov.u64 %rd2,ta; mov.u64 %rd8,sh; cvta.shared.u64 %rd8,%rd8; mov.u64 %rd7,sp;
@BODY@
st.global.u32 [%rd1],%r2; ret;
}
"""


def lost(body):
    return LOST.replace("@BODY@", body)


refused("a load through a lost address, when a slot holds a shared address",
        lost("st.local.b64 [%rd7],%rd8; selp.b64 %rd5,%rd7,0,%p1; @%p1 ld.local.b64 %rd9,[%rd5];"
             " mov.b64 %rd10,%rd9; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("the same, unguarded",
        lost("st.local.b64 [%rd7],%rd8; selp.b64 %rd5,%rd7,0,%p1; ld.local.b64 %rd10,[%rd5];"
             " ld.u32 %r2,[%rd10+512];"), UNKNOWN)
refused("a frame that holds an unknown value and whose address escapes",
        lost("st.global.u64 [%rd1+16], %rd8; ld.global.u64 %rd4, [%rd1+24];"
             " st.local.u64 [%rd7], %rd4; add.u64 %rd5, %rd7, 0; st.local.u32 [%rd5], %r1;"
             " and.b64 %rd12, %rd7, %rd1;"), LEAK)
refused("a store through a lost address, when a slot holds a shared address",
        lost("st.local.b64 [%rd7],%rd8; selp.b64 %rd5,%rd7,0,%p1; st.local.b64 [%rd5],%rd1;"
             " ld.local.b64 %rd10,[%rd7]; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("a store through a lost address, when a slot holds a table address",
        lost("st.local.b64 [%rd7],%rd2; selp.b64 %rd5,%rd7,0,%p1; st.local.b64 [%rd5],%rd1;"
             " ld.local.b64 %rd10,[%rd7]; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("a load through a lost address made by a branch",
        lost("st.local.b64 [%rd7],%rd8; mov.b64 %rd5,0; @!%p1 bra X; mov.b64 %rd5,%rd7;"
             " X: ld.local.b64 %rd10,[%rd5]; ld.u32 %r2,[%rd10+512];"), UNKNOWN)
refused("a store of another width through an address inside the frame, over a slot that holds an address",
        lost("st.local.b64 [%rd7],%rd8; add.u64 %rd5,%rd7,0; st.local.b32 [%rd5],%r3;"
             " ld.local.b64 %rd10,[%rd7]; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("a load of the slot a store of another width may have written over",
        lost("st.local.b64 [%rd7+16],%rd8; add.u64 %rd5,%rd7,0; st.local.b32 [%rd5],%r1;"
             " ld.local.b64 %rd10,[%rd7+16]; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("a load of another width of a slot a store of an address may have written",
        lost("st.local.b64 [%rd7],%rd8; add.u64 %rd5,%rd7,0; st.u64 [%rd5],%rd8;"
             " ld.local.u32 %r3,[%rd7+8]; cvt.u64.u32 %rd10,%r3; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("a load of a slot that a store of an address through an address inside the frame may have written",
        lost("st.local.b64 [%rd7],%rd1; add.u64 %rd5,%rd7,0; st.u64 [%rd5],%rd8;"
             " ld.local.b64 %rd10,[%rd7]; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("a load of a slot that a store of data through an address inside the frame may have written",
        lost("st.local.b64 [%rd7+16],%rd8; add.u64 %rd5,%rd7,0; st.u64 [%rd5],%rd1;"
             " ld.local.b64 %rd10,[%rd7+16]; ld.u32 %r2,[%rd10+512];"), MIXED)
refused("a load through an address inside the frame reads the slots of its width only",
       lost("st.local.u32 [%rd7],%rd2; add.u64 %rd5,%rd7,0; ld.u64 %rd10,[%rd5];"
            " ld.u32 %r2,[%rd10+512];"), MIXED)

# --- parameters -----------------------------------------------------------------
PARAM_K = (HEADER + ".visible .entry k(.param .u64 g, .param .align 8 .b8 s[16], .param .u32 c, "
           ".param .u64 out, .param .u64 idx)\n{\n\t.reg .pred %p<4>;\n\t.reg .b32 %r<9>;\n\t.reg .b64 %rd<20>;\n"
           "\tld.param.u64 %rd1, [g];\n\tmov.b64 %rd2, s;\n\tadd.s64 %rd3, %rd2, 8;\n\tcvta.param.u64 %rd4, %rd3;\n"
           "\tld.param.u32 %r1, [c];\n\tsetp.eq.u32 %p1, %r1, 0;\n\tld.param.u64 %rd10, [idx];\n")
PARAM_END = "\tld.param.u64 %rd7, [out];\n\tst.global.b64 [%rd7], %rd6;\n\tret;\n}\n"


def param_kernel(body):
    return PARAM_K + body + PARAM_END


builds("a parameter read with ld.param", param_kernel("\tld.param.b64 %rd6, [s+8];\n"), reads_constant=False)
builds("ld.param through the address of a parameter (mov of its name)", param_kernel("\tld.param.b64 %rd6, [%rd2+8];\n"), reads_constant=False)
builds("ld.param through the address of a parameter, selected with itself",
       param_kernel("\tselp.b64 %rd5, %rd2, %rd2, %p1;\n\tld.param.b64 %rd6, [%rd5+8];\n"), reads_constant=False)
builds("the address of a parameter read through the generic address (cvta.param)", param_kernel("\tld.b64 %rd6, [%rd4];\n"),
       reads_constant=False)
builds("the address of a parameter plus a parameter, read with ld.param",
       param_kernel("\tadd.s64 %rd5, %rd4, %rd10;\n\tld.param.b64 %rd6, [%rd5];\n"), reads_constant=False)
refused("the address of a parameter selected with a global pointer, read with ld.global (cublas geam)",
        param_kernel("\tselp.b64 %rd5, %rd1, %rd4, %p1;\n\tld.global.b64 %rd6, [%rd5];\n"), MIXED)
refused("the address of a parameter read with ld.global", param_kernel("\tld.global.b64 %rd6, [%rd4];\n"), SPACE)
refused("the address of a parameter moved and read with ld.global",
        param_kernel("\tmov.b64 %rd5, %rd4;\n\tld.global.b64 %rd6, [%rd5];\n"), SPACE)
refused("the address of a parameter plus a 64-bit parameter, read with ld.global",
        param_kernel("\tadd.s64 %rd5, %rd4, %rd10;\n\tld.global.b64 %rd6, [%rd5];\n"), SPACE)
refused("a parameter's own name as an address with ld.global", param_kernel("\tld.global.b64 %rd6, [s];\n"), SPACE)
refused("the address of a parameter turned into a global address by cvta",
        param_kernel("\tcvta.to.global.u64 %rd5, %rd4;\n\tld.global.b64 %rd6, [%rd5];\n"), MIXED)
refused("the address of a parameter read as a shared address", param_kernel("\tld.shared.b64 %rd6, [%rd4];\n"), SPACE)
refused("the address of a parameter read as a local address", param_kernel("\tld.local.b64 %rd6, [%rd4];\n"), SPACE)
builds("the address of a parameter stored to global memory", param_kernel("\tst.global.b64 [%rd1+16], %rd4;\n\tmov.b64 %rd6, 0;\n"), reads_constant=False)
refused("the address of a parameter halved", param_kernel("\tmov.b64 {%r4, %r5}, %rd4;\n\tmov.b64 %rd5, {%r4, %r5};\n"
                                                         "\tld.global.b64 %rd6, [%rd5];\n"), MIXED)
refused("the address of a parameter written through", param_kernel("\tst.param.b64 [%rd4], %rd10;\n\tmov.b64 %rd6, 0;\n"), WRITES)

# --- real modules: clang 19 and 23, -O0 and -O2, one module for each kernel of
# data/kinds/kinds.c (made with: clang --target=nvptx64-nvidia-cuda -march=sm_80
# -O2 -S): the kernels of the reviews of 1e698d5 and 0ee483a97ed.  The outcome
# of each is in data/kinds/expected.txt: builds-const (it reads the table with a
# constant load and no global load), builds, or refused with one reason.  The
# refusals "spaces" and "b16" are of other parts of the builder (the guess of
# the space of a pointer, #2965; a 16-bit register of the cvt), listed so that
# a change of them is seen.  The modules local_* are kernels with local objects
# (arrays and structs on the stack, pointers to them passed and selected): the
# ones that select an address of a local object and a pointer of another kind
# are MIXED and refused, the rest build as before.
REASONS = {"leak": LEAK, "stored": STORED, "mixed": MIXED, "spaces": "state space",
           "b16": "is a b16"}
with open(os.path.join(data, "kinds", "expected.txt")) as f:
    for line in f:
        name, outcome = line.strip().split(" ", 1)
        with open(os.path.join(data, "kinds", name)) as m:
            rc, err, lines = compile_text(m.read())
        final = "\n".join(lines)
        if outcome == "builds-region":
            check(rc == 0 and "ld.global" in final and "c[0x0][+0x18]" in final and "c[0x1]" not in final,
                  "real module %s reads the table from the module data region" % name,
                  "rc=%d %s" % (rc, err.splitlines()[:1]))
        elif outcome == "builds-const":
            check(rc == 0 and "ld.global" not in final and "c[0x1]" in final, "real module %s reads the table with a constant load" % name,
                  "rc=%d %s" % (rc, err.splitlines()[:1]))
        elif outcome == "builds":
            check(rc == 0, "real module %s builds" % name, "rc=%d %s" % (rc, err.splitlines()[:1]))
        else:
            reason = REASONS[outcome.split(": ")[1]]
            check(rc == 1 and reason in err, "real module %s is refused (%s)" % (name, outcome.split(": ")[1]),
                  "rc=%d %s" % (rc, err.splitlines()[:1]))

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(0 if bad == 0 else 1)
