# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
#
# Test of the link of nvptx-compile against our libdevice (--libdevice): what
# the module and the libdevice must agree on before a function is copied.
#
#   nvptx_link_test.py <nvptx-compile> <data directory>
#
# The signature of a prototype, the initializer of a shared declaration, the
# target of the libdevice and the depth of the calls it makes are refused with
# the reason, and the same link of agreeing modules is accepted.

import os
import subprocess
import sys
import tempfile

helper, data = sys.argv[1], sys.argv[2]
ok = bad = 0

HEADER = ".version 9.0\n.target sm_120\n.address_size 64\n"


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


def run(args, text):
    p = subprocess.run([helper] + args, input=text.encode(),
                       capture_output=True)
    return p.returncode, p.stdout, p.stderr.decode(errors="replace")


def lib_file(text):
    """The libdevice text in a file of its own; the name of the file."""
    f = tempfile.NamedTemporaryFile("w", suffix=".ptx", delete=False)
    f.write(text)
    f.close()
    return f.name


def kernel(calls):
    """A kernel that calls the functions of the list, each of one 32-bit
    parameter and one 32-bit result, and stores the last result."""
    body = ""
    for i, c in enumerate(calls):
        body += ("\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
                 "\tst.param.b32 [param0], %%r1;\n"
                 "\tcall.uni (retval0), %s, (param0);\n"
                 "\tld.param.b32 %%r1, [retval0];\n\t}\n" % c)
    return ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n" \
           "\t.reg .b32 %r<6>;\n\tld.param.u64 %rd1, [p];\n" \
           "\tmov.b32 %r1, 5;\n" + body + \
           "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n"


def proto(name, nparams=1):
    ps = ", ".join(".param .b32 %s_param_%d" % (name, i)
                   for i in range(nparams))
    return ".extern .func (.param .b32 func_retval0) %s (%s);\n" % (name, ps)


def func(name, calls=()):
    body = ""
    for c in calls:
        body += ("\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
                 "\tst.param.b32 [param0], %%r1;\n"
                 "\tcall.uni (retval0), %s, (param0);\n"
                 "\tld.param.b32 %%r1, [retval0];\n\t}\n" % c)
    return (".visible .func (.param .b32 func_retval0) %s("
            ".param .b32 %s_param_0)\n{\n\t.reg .b32 %%r<4>;\n"
            "\tld.param.b32 %%r1, [%s_param_0];\n%s"
            "\tst.param.b32 [func_retval0], %%r1;\n\tret;\n}\n"
            % (name, name, name, body))


# A prototype with the signature of the function links.
LIB = lib_file(HEADER + func("__nv_one"))
rc, out, err = run(["--sm", "120", "--libdevice", LIB],
                   HEADER + proto("__nv_one") + kernel(["__nv_one"]))
check(rc == 0, "a prototype with the signature of the libdevice function "
      "links", err[:200])

# A prototype of another signature is refused, not replaced.
rc, out, err = run(["--sm", "120", "--libdevice", LIB],
                   HEADER + proto("__nv_one", 2) + kernel(["__nv_one"]))
check(rc == 1 and "is not the signature of the function in the libdevice"
      in err and "__nv_one" in err and "the parameter 2 differs" in err,
      "a prototype of another signature is refused", err[:300])

# The tables the module and the libdevice both declare have one initializer.
TAB = (".const .align 4 .b32 tab[2] = { %s };\n"
       ".visible .func (.param .b32 func_retval0) __nv_tab("
       ".param .b32 __nv_tab_param_0)\n{\n\t.reg .b32 %%r<4>;\n"
       "\tld.param.b32 %%r1, [__nv_tab_param_0];\n"
       "\tld.const.b32 %%r2, [tab+4];\n\tadd.s32 %%r3, %%r1, %%r2;\n"
       "\tst.param.b32 [func_retval0], %%r3;\n\tret;\n}\n")
LIBTAB = lib_file(HEADER + TAB % "1, 2")
same = HEADER + ".const .align 4 .b32 tab[2] = { 1, 2 };\n" + \
    proto("__nv_tab") + kernel(["__nv_tab"])
rc, out, err = run(["--sm", "120", "--libdevice", LIBTAB], same)
check(rc == 0, "a shared table with the same initializer links", err[:200])
other = same.replace("{ 1, 2 }", "{ 1, 3 }")
rc, out, err = run(["--sm", "120", "--libdevice", LIBTAB], other)
check(rc == 1 and "declared differently in the module and in the libdevice"
      in err, "a shared table with another initializer is refused", err[:300])
short = same.replace("{ 1, 2 }", "{ 1 }")
rc, out, err = run(["--sm", "120", "--libdevice", LIBTAB], short)
check(rc == 1 and "declared differently" in err,
      "a shared table with fewer values is refused", err[:300])

# The libdevice has the target of the device, as the module has.
rc, out, err = run(["--sm", "80", "--libdevice", LIB],
                   ".version 9.0\n.target sm_80\n.address_size 64\n" +
                   proto("__nv_one") + kernel(["__nv_one"]))
check(rc == 1 and "the libdevice: the PTX targets sm_120 and the device is "
      "sm_80" in err, "a libdevice of a newer target than the device is "
      "refused", err[:300])

# The chain of calls is bounded.
for n, want in ((10, True), (70, False)):
    names = ["__nv_f%d" % i for i in range(n)]
    text = HEADER + "".join(
        func(names[i], [names[i + 1]] if i + 1 < n else [])
        for i in range(n))
    deep = lib_file(text)
    rc, out, err = run(["--sm", "120", "--libdevice", deep],
                       HEADER + proto(names[0]) + kernel([names[0]]))
    if want:
        check(rc == 0, "a chain of %d libdevice calls links" % n, err[:200])
    else:
        check(rc == 1 and "nested deeper than 64" in err,
              "a chain of %d libdevice calls is refused" % n, err[:300])
    rc, out, err = run(["--sm", "120", "--dry", "--libdevice", deep],
                       HEADER + proto(names[0]) + kernel([names[0]]))
    check(rc == 0, "the dry run of a chain of %d calls ends" % n, err[:200])
    check(("the calls of the libdevice are nested deeper than 64" in err) ==
          (not want), "the dry run of a chain of %d calls %s the cut" %
          (n, "does not report" if want else "reports"), err[:300])
    os.unlink(deep)

for f in (LIB, LIBTAB):
    os.unlink(f)

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(1 if bad else 0)
