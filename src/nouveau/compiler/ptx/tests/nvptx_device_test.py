# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
#
# Test of the instructions nvptx-compile refuses for the device and not the
# module: the PTX of a module can name trap on any target, and the device has
# to have the encoding.
#
#   nvptx_device_test.py <nvptx-compile>
#
# A refusal is a diagnostic and a status of 1, never a panic of the compiler.

import os
import subprocess
import sys
import tempfile

helper = sys.argv[1]
ok = bad = 0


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


MODULE = ".version 8.0\n.target sm_50\n.address_size 64\n" \
         ".visible .entry k()\n{\n\t%s;\n\tret;\n}\n"

# The SMs the compiler knows are in the message of an unknown one: every one
# below 7.0 refuses the trap and every one from 7.0 on builds it.
rc, out, err = run(["--sm", "1"], MODULE % "trap")
KNOWN = [int(w) for w in err.split("knows are:")[1].split("(")[0].split()]
check(len(KNOWN) > 8 and KNOWN[0] == 50,
      "the SMs the compiler knows are read from its message", err[:200])
OLD = [sm for sm in KNOWN if sm < 70]
NEW = [sm for sm in KNOWN if sm >= 70]
check(OLD == [50, 52, 53, 60, 61, 62],
      "the SMs below 7.0 are the ones the check is for", str(OLD))

for sm in OLD:
    for op in ("trap", "brkpt"):
        rc, out, err = run(["--sm", str(sm)], MODULE % op)
        check(rc == 1 and "%s needs a device of SM 7.0 or newer" % op in err
              and "panick" not in err and "Unhandled" not in err,
              "%s on sm_%d is refused with a diagnostic" % (op, sm), err[:200])

for sm in NEW:
    for op in ("trap", "brkpt"):
        rc, out, err = run(["--sm", str(sm)], MODULE % op)
        check(rc == 0, "%s on sm_%d builds" % (op, sm), err[:200])

# The dry run reports forms and builds nothing: it takes the module as it is.
rc, out, err = run(["--sm", "61", "--dry"], MODULE % "trap")
check(rc == 0, "the dry run of a trap on sm_61 reports it", err[:200])

# A module with no trap builds on the old devices as before.
rc, out, err = run(["--sm", "61"], MODULE % "membar.cta")
check(rc == 0, "a module with no trap builds on sm_61", err[:200])

# A trap in a function of the libdevice that the module calls is the module's:
# the check is made after the link, so a function that is never called does not
# count.
LIB = (".version 8.0\n.target sm_50\n.address_size 64\n"
       ".visible .func (.param .b32 func_retval0) __nv_assert("
       ".param .b32 __nv_assert_param_0)\n{\n\t.reg .b32 %r<2>;\n"
       "\ttrap;\n\tst.param.b32 [func_retval0], %r1;\n\tret;\n}\n"
       ".visible .func (.param .b32 func_retval0) __nv_plain("
       ".param .b32 __nv_plain_param_0)\n{\n\t.reg .b32 %r<2>;\n"
       "\tld.param.b32 %r1, [__nv_plain_param_0];\n"
       "\tst.param.b32 [func_retval0], %r1;\n\tret;\n}\n")


def caller(name):
    return (".version 8.0\n.target sm_50\n.address_size 64\n"
            ".extern .func (.param .b32 func_retval0) %s (.param .b32 %s_param_0);\n"
            ".visible .entry k()\n{\n\t.reg .b32 %%r<2>;\n"
            "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
            "\tst.param.b32 [param0], %%r1;\n"
            "\tcall.uni (retval0), %s, (param0);\n"
            "\tld.param.b32 %%r1, [retval0];\n\t}\n\tret;\n}\n"
            % (name, name, name))


with tempfile.NamedTemporaryFile("w", suffix=".ptx", delete=False) as f:
    f.write(LIB)
rc, out, err = run(["--sm", "61", "--libdevice", f.name], caller("__nv_assert"))
check(rc == 1 and "trap needs a device of SM 7.0 or newer" in err and
      "libdevice" in err and "panick" not in err,
      "a trap of a libdevice function the module calls is refused on sm_61",
      err[:200])
rc, out, err = run(["--sm", "61", "--libdevice", f.name], caller("__nv_plain"))
check(rc == 0, "a libdevice function with no trap builds on sm_61 although "
      "another one of the libdevice has one", err[:200])
rc, out, err = run(["--sm", "80", "--libdevice", f.name], caller("__nv_assert"))
check(rc == 0, "a trap of a libdevice function builds on sm_80", err[:200])
os.unlink(f.name)

print("%d checks passed, %d failed" % (ok, bad))
sys.exit(1 if bad else 0)
