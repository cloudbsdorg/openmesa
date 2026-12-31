#!/usr/bin/env python3
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: MIT
"""nvptx_large_test.py NVPTX_COMPILE: the limits of the parser and nvptx-compile --large.

A function of 70000 statements is over the normal limit (65536): it is refused by name without the option; with it the module compiles and
one line on standard error says that the module is over the normal limits.  A small module with the option prints nothing; a dry run is
not refused for the memory of a compile; the memory is checked for a module under the normal limits too.  A function over
the large limit (524288) is refused by name with the option too (--dry: the parse is the part that counts).  A module that needs more memory
than the process may have (the data size limit of the process) is refused by name before the compile.  The exit status is the number of checks
that failed."""
import resource
import subprocess
import sys

HEAD = '.version 8.7\n.target sm_120\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n.reg .b64 %d1; .reg .b32 %r<4>;\nld.param.u64 %d1,[p];\nld.global.b32 %r0,[%d1];\n'
TAIL = 'st.global.b32 [%d1],%r1;\nret;\n}\n'


def module(statements):
    return HEAD + 'add.u32 %r1,%r0,%r0;\n' * statements + TAIL


def run(nc, args, text, data_limit=None):
    def limit():
        resource.setrlimit(resource.RLIMIT_DATA, (data_limit, data_limit))
    r = subprocess.run([nc, '--sm', '120'] + args, input=text.encode(), capture_output=True, preexec_fn=limit if data_limit else None)
    return r.returncode, r.stderr.decode(errors='replace')


def main():
    nc, bad = sys.argv[1], 0

    def check(what, ok, detail=''):
        nonlocal bad
        if not ok:
            bad += 1
            print(f'FAIL {what} {detail}')

    over = module(70000)
    rc, err = run(nc, [], over)
    check('without --large a function of 70000 statements is refused by name', rc == 1 and 'more than 65536 statements' in err, (rc, err[:120]))
    rc, err = run(nc, ['--large'], over)
    check('with --large it compiles', rc == 0, (rc, err[:120]))
    check('and one line says the module is over the normal limits', err.count('over the normal limits') == 1 and err.count('\n') == 1, err[:200])
    rc, err = run(nc, ['--large'], module(10))
    check('a small module with --large prints nothing', rc == 0 and err == '', (rc, err[:120]))
    rc, err = run(nc, ['--large', '--dry'], module(524289))
    check('over the large limit it is refused by name', rc == 1 and 'more than 524288 statements' in err, (rc, err[:120]))
    rc, err = run(nc, ['--large'], over, data_limit=100 * 1024 * 1024)
    check('a module that needs more memory than the process may have is refused by name',
          rc == 1 and 'to compile and this process can have' in err and 'not started' in err, (rc, err[:200]))
    rc, err = run(nc, ['--large', '--dry'], over, data_limit=100 * 1024 * 1024)
    check('a dry run builds nothing and is not refused for the memory of a compile',
          rc == 0 and 'over the normal limits' in err and 'not started' not in err, (rc, err[:200]))
    rc, err = run(nc, ['--large'], module(60000), data_limit=100 * 1024 * 1024)
    check('the memory is checked for a module that is under the normal limits too',
          rc == 1 and 'not started' in err and 'over the normal limits' not in err, (rc, err[:200]))
    print(f'8 checks, {bad} failed')
    return min(bad, 255)


if __name__ == '__main__':
    sys.exit(main())
