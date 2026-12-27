#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The layout of the sources of libnvptx: a source of frontend/, middle/ or tests/ has at
most MAX_LINES lines (a .c) or MAX_HEADER_LINES lines (a .h), and every middle/*.c is built into
libnvptx_nir by meson.build and has a row in the README.

usage: nvptx_files_test.py PTX_SOURCE_DIR
"""
import os
import re
import sys
import tempfile

# The limit of the fork's rule for the size of a source file.
MAX_LINES = 500
MAX_HEADER_LINES = 400
SOURCE_DIRS = ("frontend", "middle", "tests")
BUILT_DIR = "middle"
LIBRARY = "libnvptx_nir = static_library("


def sources(root, errors):
    found = []
    for d in SOURCE_DIRS:
        base = os.path.join(root, d)
        if not os.path.isdir(base):
            errors.append("the directory %s does not exist: the rule of the layout "
                          "names it, so check SOURCE_DIRS of this test" % d)
            continue
        for name in sorted(os.listdir(base)):
            if name.endswith((".c", ".h")):
                found.append(d + "/" + name)
    return found


def library_body(text):
    """The text of the call that makes libnvptx_nir, up to its closing paren."""
    start = text.find(LIBRARY)
    if start < 0:
        return ""
    depth, i = 1, start + len(LIBRARY)
    while i < len(text) and depth:
        depth += {"(": 1, ")": -1}.get(text[i], 0)
        i += 1
    return text[start:i]


def meson_entries(text):
    """The files libnvptx_nir lists.  Comments go first, so that a paren in one
    does not end the call early."""
    code = "\n".join(line.split("#", 1)[0] for line in text.splitlines())
    return set(re.findall(r"'([^']+\.c)'", library_body(code)))


def check_tree(root):
    errors = []
    with open(os.path.join(root, "meson.build")) as f:
        built = meson_entries(f.read())
    with open(os.path.join(root, "README.md")) as f:
        readme = f.read()

    found = sources(root, errors)
    if not any(r.startswith(BUILT_DIR + "/") and r.endswith(".c") for r in found):
        errors.append("no source of %s/ was found" % BUILT_DIR)

    for rel in found:
        with open(os.path.join(root, rel)) as f:
            lines = sum(1 for _ in f)
        limit = MAX_HEADER_LINES if rel.endswith(".h") else MAX_LINES
        if lines > limit:
            errors.append("%s has %d lines, over the limit of %d: move part of it "
                          "to a new file of %s/" % (rel, lines, limit,
                                                    os.path.dirname(rel)))
        if rel.endswith(".c") and rel.startswith(BUILT_DIR + "/"):
            if rel not in built:
                errors.append("%s is not in meson.build: add it to the files of %s"
                              % (rel, LIBRARY.split(" ")[0]))
            if not re.search(r"^\| `%s` \|" % re.escape(rel), readme, re.M):
                errors.append("%s has no row in README.md: add a row of the file "
                              "table, | `%s` | what it holds |" % (rel, rel))
    return errors


def make_tree(root, meson, readme, files):
    """A tree of the layout; frontend/ has a source, as the real one does, unless
    the case sets "frontend/y.c" to None."""
    files = {rel: text for rel, text in dict({"frontend/y.c": "\n", "tests/z.c": "\n"}, **files).items()
             if text is not None}
    for rel in files:
        os.makedirs(os.path.dirname(os.path.join(root, rel)), exist_ok=True)
    for rel, text in files.items():
        with open(os.path.join(root, rel), "w") as f:
            f.write(text)
    with open(os.path.join(root, "meson.build"), "w") as f:
        f.write(meson)
    with open(os.path.join(root, "README.md"), "w") as f:
        f.write(readme)


def selftest():
    """The checks fail where they must: each case is a tree with one fault."""
    failed = []
    row = "| `middle/x.c` | x |\n"
    good = LIBRARY + "\n  'nvptx_nir',\n  files(\n    'middle/x.c',\n  ),\n)\n"
    big = "\n" * (MAX_LINES + 1)
    big_h = "\n" * (MAX_HEADER_LINES + 1)
    cases = (
        ("an entry only in a comment", LIBRARY + " # 'middle/x.c',\n)\n", row,
         {"middle/x.c": "\n"}, "is not in meson.build"),
        ("an entry only in a test", LIBRARY + "\n)\ntest('t', args : ['middle/x.c'])\n",
         row, {"middle/x.c": "\n"}, "is not in meson.build"),
        ("no README row", good, "", {"middle/x.c": "\n"}, "has no row in README.md"),
        ("a .c over the limit", good, row, {"middle/x.c": big}, "over the limit"),
        ("a .h over the limit of headers", good, row,
         {"middle/x.c": "\n", "middle/x.h": big_h}, "over the limit"),
        ("a .h at the limit of headers is right", good, row,
         {"middle/x.c": "\n", "middle/x.h": "\n" * MAX_HEADER_LINES}, None),
        ("no source found", "", "", {"frontend/y.c": "\n"}, "no source of middle/"),
        ("a paren in a comment of the call",
         LIBRARY + "\n  files(\n    'middle/a.c', # note )\n    'middle/x.c',\n  ),\n)\n",
         row + "| `middle/a.c` | a |\n", {"middle/a.c": "\n", "middle/x.c": "\n"}, None),
        ("an open paren in a comment of the call",
         LIBRARY + "\n # (see\n)\ntest('t', args : ['middle/x.c'])\n", row,
         {"middle/x.c": "\n"}, "is not in meson.build"),
        ("a test source over the limit", good, row,
         {"middle/x.c": "\n", "tests/z.c": big}, "tests/z.c has"),
        ("a directory of the rule is missing", good, row,
         {"middle/x.c": "\n", "frontend/y.c": None}, "does not exist"),
    )
    for name, meson, readme, files, want in cases:
        with tempfile.TemporaryDirectory() as t:
            make_tree(t, meson, readme, files)
            errors = check_tree(t)
        if want is None:
            if errors:
                failed.append("self-test '%s': wanted no error, got %s" % (name, errors))
        elif not any(want in e for e in errors):
            failed.append("self-test '%s': wanted '%s', got %s" % (name, want, errors))
    with tempfile.TemporaryDirectory() as t:
        make_tree(t, good, row, {"middle/x.c": "\n"})
        errors = check_tree(t)
    if errors:
        failed.append("self-test of a good tree: %s" % errors)
    return failed


def main():
    errors = selftest() + check_tree(sys.argv[1])
    for e in errors:
        print("FAIL: " + e)
    print("%d error%s" % (len(errors), "" if len(errors) == 1 else "s"))
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
