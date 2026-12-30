#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The checksum of the sources of the PTX compiler and its tests.

usage: source_stamp.py --selftest
       source_stamp.py DIR            print the checksum of the sources under DIR
       source_stamp.py DIR --header H  write it to H as #define PTX_SOURCE_STAMP "..."

The features test of the compiler (ptx_features_test --stamp) prints the
checksum of the sources it was built from (the header is made at every build,
and rewritten only when it changes), and the runner of the suite computes it
again from the tree: a program built from other sources than the tree holds (a
build that stopped at one file leaves the old program) is found by the
difference, and the suite does not run it.  Only that program carries the
stamp; the status of the build, checked first, covers the others.  Every file
of the directory is hashed, whatever its suffix, so that a data file a program
reads changes the stamp too.
"""
import hashlib
import os
import sys

SKIPPED = ("__pycache__", "golden")


def stamp(root):
    """The checksum of every file under root, skipping the SKIPPED directories.

    A directory symlink is refused (an unhashed tree must not be certified), and
    every name and content is framed by its length, so that no two trees give the
    same input to the digest."""
    digest = hashlib.sha256()
    for base, dirs, files in os.walk(root):
        dirs[:] = sorted(d for d in dirs if d not in SKIPPED)
        for d in dirs:
            if os.path.islink(os.path.join(base, d)):
                raise SystemExit("source_stamp: %s is a symbolic link to a directory"
                                 % os.path.join(base, d))
        for name in sorted(files):
            path = os.path.join(base, name)
            rel = os.path.relpath(path, root).encode()
            with open(path, "rb") as f:
                content = f.read()
            digest.update(len(rel).to_bytes(8, "big") + rel)
            digest.update(len(content).to_bytes(8, "big") + content)
    return digest.hexdigest()


def selftest():
    """The stamp changes with a source, ignores the skipped directories, refuses a
    directory symlink and tells apart two trees whose bytes only differ in framing."""
    import tempfile
    failed = []
    with tempfile.TemporaryDirectory() as tmp:
        def write(rel, data):
            path = os.path.join(tmp, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(data)
        write("a.c", b"one")
        write("__pycache__/x.pyc", b"1")
        write("golden/g", b"1")
        first = stamp(tmp)
        write("__pycache__/x.pyc", b"2")
        write("golden/g", b"2")
        if stamp(tmp) != first:
            failed.append("a skipped directory changed the stamp")
        write("a.c", b"two")
        if stamp(tmp) == first:
            failed.append("a source changed and the stamp did not")
        write("a.c", b"x\0aa\0y")
        write("b.c", b"z")
        one = stamp(tmp)
        write("a.c", b"x")
        write("b.c", b"aa\0y\0z")
        write("a", b"")
        os.remove(os.path.join(tmp, "a"))
        if stamp(tmp) == one:
            failed.append("two trees with the same bytes in other files give one stamp")
        os.symlink(os.path.join(tmp, "golden"), os.path.join(tmp, "link"))
        try:
            stamp(tmp)
            failed.append("a directory symlink was not refused")
        except SystemExit:
            pass
    for what in failed:
        print("not ok - " + what)
    if not failed:
        print("ok - source_stamp selftest")
    return 1 if failed else 0


def main(argv):
    if argv[1:] == ["--selftest"]:
        return selftest()
    if len(argv) not in (2, 4) or (len(argv) == 4 and argv[2] != "--header"):
        print(__doc__, file=sys.stderr)
        return 2
    value = stamp(argv[1])
    if len(argv) == 2:
        print(value)
        return 0
    text = '#define PTX_SOURCE_STAMP "%s"\n' % value
    try:
        with open(argv[3]) as old:
            if old.read() == text:
                return 0  # unchanged: the objects that include it stay as they are
    except OSError:
        pass
    with open(argv[3], "w") as out:
        out.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
