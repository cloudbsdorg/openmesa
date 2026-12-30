#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The revision that nvptx-compile reports with --version (build_info.py and the option nvptx-commit).

usage: nvptx_build_info_test.py BUILD_INFO_PY NVPTX_COMPILE SOURCE_DIR

build_info.py asks git three things in the tree: is the top level of git the root of the tree (an archive unpacked inside another
repository is not), what is HEAD, and does `status --porcelain` list anything (asked for the untracked files too, whatever the
configuration of git says).  The test answers them with a stand-in for git (a small shell script first in the PATH, which reads its answers from files of
the tree), so that every case can be made without making a repository: a git tree gives its full commit and says whether it is modified
(a changed, a staged and an untracked file are all changes, and a status that fails is not known); a tree without git takes the commit
of the option and does not know whether it is modified; with neither, everything is "unknown"; a tree unpacked inside another
repository does not take the commit of that repository; no git program at all is the same as no git tree; a bad option is refused;
and the header is not rewritten when the answer is the same.  Then the program itself: --version in plain text and with --json, and
the commit that it reports is the commit of the tree it was built from, or one before it (asked of the real git).
"""
import json
import os
import re
import stat
import subprocess
import sys
import tempfile

ok = bad = 0

FAKE_GIT = """#!/bin/sh
# answers of git from files of the tree: .toplevel (the top level of git there), .head (HEAD), .status (what status lists) and
# .status_fails; a git that is set not to show untracked files lists none unless it is asked for them on the command line
[ -n "$GIT_DIR" ] || [ -n "$GIT_WORK_TREE" ] && exit 131   # variables that choose another repository must not reach git
[ "$1" = "-C" ] && { dir="$2"; shift 2; }
case "$1 $2" in
"rev-parse --show-toplevel") [ -f "$dir/.toplevel" ] && cat "$dir/.toplevel" ;;
"rev-parse --verify")
   [ -f "$dir/.head" ] || exit 128
   # a checkout in the middle: the second answer is another commit
   if [ -f "$dir/.head2" ] && [ -f "$dir/.asked" ]; then cat "$dir/.head2"; else touch "$dir/.asked"; cat "$dir/.head"; fi ;;
"status --porcelain")
   [ -f "$dir/.status_fails" ] && exit 128
   # -z: the entries end with a NUL and the paths are not quoted
   case "$*" in *-z*) ;; *) exit 130 ;; esac
   case "$*" in *--untracked-files=normal*) cat "$dir/.status" 2>/dev/null ;; *) grep -v '^??' "$dir/.status" 2>/dev/null ;; esac | tr '\\n' '\\0'
   exit 0 ;;
*) exit 129 ;;
esac
"""


def check(cond, name, why=""):
    global ok, bad
    if cond:
        ok += 1
        print("ok - " + name)
    else:
        bad += 1
        print("not ok - %s: %s" % (name, why))


def put(directory, name, text=""):
    with open(os.path.join(directory, name), "w") as f:
        f.write(text)


def info(script, src, bindir, commit=None, path=None):
    """(exit status, {name: value}) of the header the script writes for src, with the stand-in for git first in the PATH.  The build
    directory of the tree is src/build, which the script is told not to count."""
    with tempfile.TemporaryDirectory() as tmp:
        header = os.path.join(tmp, "info.h")
        args = [sys.executable, script, src, "--exclude", os.path.join(src, "build"), "--header", header]
        args += ["--commit", commit] if commit is not None else []
        env = dict(os.environ, PATH=path if path is not None else bindir + os.pathsep + os.environ["PATH"])
        p = subprocess.run(args, capture_output=True, text=True, env=env)
        if p.returncode:
            return p.returncode, {}
        return 0, dict(re.findall(r'#define PTX_BUILD_(\w+) "([^"]*)"', open(header).read()))


def git_cases(script, tmp, bindir):
    first = "1" * 40
    second = "2" * 40
    tree = os.path.join(tmp, "tree")
    os.makedirs(tree)
    put(tree, ".toplevel", tree + "\n")
    put(tree, ".head", first + "\n")
    rc, got = info(script, tree, bindir)
    check(rc == 0 and got == {"COMMIT": first, "MODIFIED": "no", "SOURCE": "git"}, "a git tree gives its full commit and is not modified", str(got))
    rc, got = info(script, tree, bindir, "f" * 40)
    check(got.get("COMMIT") == first and got.get("SOURCE") == "git", "with git the option is not used", str(got))
    with tempfile.TemporaryDirectory() as tmp2:
        header = os.path.join(tmp2, "h")
        env = dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"], GIT_DIR="/elsewhere/.git", GIT_WORK_TREE="/elsewhere")
        subprocess.run([sys.executable, script, tree, "--header", header], env=env, check=True)
        check('PTX_BUILD_COMMIT "%s"' % first in open(header).read(), "the variables of git that choose another repository do not reach git", open(header).read())
        # a link at the place of the header is not followed
        victim = os.path.join(tmp2, "victim.c")
        put(tmp2, "victim.c", "int victim;\n")
        link = os.path.join(tmp2, "linked.h")
        os.symlink(victim, link)
        subprocess.run([sys.executable, script, tree, "--header", link], env=dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"]), check=True)
        check(open(victim).read() == "int victim;\n" and not os.path.islink(link) and "PTX_BUILD_COMMIT" in open(link).read(),
              "a link at the place of the header is replaced, and what it pointed to is not written")
    for what, status in (("a changed file", " M a.c\n"), ("a staged file", "A  new.c\n"), ("an untracked file", "?? new.c\n")):
        put(tree, ".status", status)
        rc, got = info(script, tree, bindir)
        check(got.get("COMMIT") == first and got.get("MODIFIED") == "yes", "%s makes the tree modified" % what, str(got))
    put(tree, ".status", "?? build/\n")
    rc, got = info(script, tree, bindir)
    check(got.get("MODIFIED") == "no", "an untracked build directory is not a change of the source", str(got))
    put(tree, ".status", "?? build/\n M a.c\n")
    rc, got = info(script, tree, bindir)
    check(got.get("MODIFIED") == "yes", "but a changed file beside it is", str(got))
    put(tree, ".status", "?? builder.c\n")
    rc, got = info(script, tree, bindir)
    check(got.get("MODIFIED") == "yes", "and an untracked file whose name begins as the build directory is a change", str(got))
    rc, got = info(script, tree, bindir, "abc")
    check(rc != 0, "a wrong option is refused also in a git tree", "exit %d" % rc)
    # a link in the tree to the build directory is an entry of the tree, and the name of the build directory is not quoted
    os.makedirs(os.path.join(tree, "build"), exist_ok=True)
    os.symlink("build", os.path.join(tree, "alias"))
    put(tree, ".status", "?? alias\n")
    rc, got = info(script, tree, bindir)
    check(got.get("MODIFIED") == "yes", "an untracked link to the build directory is a change of the tree", str(got))
    os.makedirs(os.path.join(tree, "build-é"))
    with tempfile.TemporaryDirectory() as tmp2:
        header = os.path.join(tmp2, "h")
        env = dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"])
        put(tree, ".status", "?? build-é/\n")
        subprocess.run([sys.executable, script, tree, "--exclude", os.path.join(tree, "build-é"), "--header", header], env=env, check=True)
        check('PTX_BUILD_MODIFIED "no"' in open(header).read(), "a build directory with a name that is not ASCII is found", open(header).read())
    # a rename lists two paths: the second is the old name and is not an entry
    put(tree, ".status", "R  new.c\nold.c\n")
    rc, got = info(script, tree, bindir)
    check(got.get("MODIFIED") == "yes", "a renamed file is a change", str(got))
    # a checkout in the middle: the commit and the status are of two trees
    put(tree, ".status", "")
    for stale in (".asked",):
        if os.path.exists(os.path.join(tree, stale)):
            os.remove(os.path.join(tree, stale))
    put(tree, ".head2", "4" * 40 + "\n")
    rc, got = info(script, tree, bindir)
    check(got == {"COMMIT": first, "MODIFIED": "unknown", "SOURCE": "git"}, "a commit that changes while the tree is read leaves the changes unknown", str(got))
    os.remove(os.path.join(tree, ".head2"))
    os.remove(os.path.join(tree, ".asked"))
    put(tree, ".status", "")
    put(tree, ".head", second + "\n")
    rc, got = info(script, tree, bindir)
    check(got.get("COMMIT") == second and got.get("MODIFIED") == "no", "after another commit the commit is the new one and the tree is clean", str(got))
    put(tree, ".status_fails")
    rc, got = info(script, tree, bindir)
    check(got == {"COMMIT": second, "MODIFIED": "unknown", "SOURCE": "git"}, "a status that fails gives the commit and no guess about the changes", str(got))
    return tree


def other_cases(script, tmp, bindir, tree):
    fake = "0123456789abcdef0123456789abcdef01234567"
    archive = os.path.join(tmp, "archive")
    os.makedirs(archive)
    rc, got = info(script, archive, bindir, fake)
    check(rc == 0 and got == {"COMMIT": fake, "MODIFIED": "unknown", "SOURCE": "option"},
          "a tree without git takes the commit of the option and does not know if it is modified", str(got))
    rc, got = info(script, archive, bindir)
    check(rc == 0 and got == {"COMMIT": "unknown", "MODIFIED": "unknown", "SOURCE": "unknown"}, "with neither git nor the option everything is unknown", str(got))
    rc, got = info(script, archive, bindir, "")
    check(got.get("COMMIT") == "unknown", "an empty option is no option", str(got))
    rc, got = info(script, archive, bindir, "ABCDEF0123456789ABCDEF0123456789ABCDEF01")
    check(got.get("COMMIT") == "abcdef0123456789abcdef0123456789abcdef01", "an option in capitals is accepted and written in lower case", str(got))
    rc, got = info(script, archive, bindir, fake + "\n")
    check(rc != 0, "an option with a line feed after the digits is refused (it would break the header)", "exit %d" % rc)
    for wrong in ("abc", fake + "0", "not a commit", fake[:-1] + "g"):
        rc, got = info(script, archive, bindir, wrong)
        check(rc != 0, "the option %r is refused" % wrong, "exit %d" % rc)
    rc, got = info(script, tree, bindir, path=os.path.join(tmp, "empty"))
    check(got == {"COMMIT": "unknown", "MODIFIED": "unknown", "SOURCE": "unknown"}, "no git program at all is the same as no git tree", str(got))
    rc, got = info(script, tree, bindir, fake, path=os.path.join(tmp, "empty"))
    check(got.get("SOURCE") == "option", "and the option is used then", str(got))
    # an archive unpacked inside a tree of git: git answers for the outer tree, which does not know the script of the inner one
    inner = os.path.join(tree, "unpacked")
    os.makedirs(inner)
    put(inner, ".toplevel", tree + "\n")
    put(inner, ".head", "3" * 40 + "\n")
    rc, got = info(script, inner, bindir)
    check(got == {"COMMIT": "unknown", "MODIFIED": "unknown", "SOURCE": "unknown"},
          "a tree unpacked inside another repository does not take the commit of that repository", str(got))
    rc, got = info(script, inner, bindir, fake)
    check(got == {"COMMIT": fake, "MODIFIED": "unknown", "SOURCE": "option"}, "and takes the option", str(got))
    header = os.path.join(tmp, "stable.h")
    subprocess.run([sys.executable, script, archive, "--commit", fake, "--header", header], check=True)
    first = os.stat(header).st_mtime_ns
    subprocess.run([sys.executable, script, archive, "--commit", fake, "--header", header], check=True)
    check(os.stat(header).st_mtime_ns == first, "the header is not rewritten when the answer is the same")


def program_cases(compiler, source):
    p = subprocess.run([compiler, "--version"], capture_output=True, text=True)
    lines = dict(l.split(": ", 1) for l in p.stdout.splitlines()[1:] if ": " in l)
    check(p.returncode == 0 and p.stdout.splitlines()[:1] == ["nvptx-compile"] and set(lines) == {"commit", "modified", "source"},
          "--version prints the commit, whether the tree was modified and where the commit comes from", p.stdout)
    j = subprocess.run([compiler, "--version", "--json"], capture_output=True, text=True)
    doc = json.loads(j.stdout) if j.returncode == 0 else {}
    commit_text = lines.get("commit")
    check(set(doc) == {"schema_version", "commit", "modified", "source"} and doc["schema_version"] == 1,
          "--version --json is one object of the schema", j.stdout)
    check(doc.get("commit") == (None if commit_text == "unknown" else commit_text) and doc.get("source") == lines.get("source")
          and doc.get("modified") == {"yes": True, "no": False, "unknown": None}.get(lines.get("modified"), "?"),
          "the plain text and the JSON say the same", "%s / %s" % (p.stdout, j.stdout))
    check(commit_text == "unknown" or re.fullmatch(r"[0-9a-f]{40}", commit_text or ""), "the commit is 40 hexadecimal digits or unknown",
          str(commit_text))
    if lines.get("source") == "git":
        # the compiler is built from the tree at the time of the build, and the build is made again at every ninja: its commit is the
        # HEAD of the tree.  A compiler left over from before a commit (a test run with --no-rebuild) is not from this tree, and fails.
        head = subprocess.run(["git", "-C", source, "rev-parse", "HEAD"], capture_output=True, text=True)
        check(head.returncode == 0 and head.stdout.strip() == commit_text,
              "the commit that the compiler reports is the HEAD of its tree", "%s against %s" % (commit_text, head.stdout.strip()))


def main():
    script, compiler, source = (os.path.abspath(a) for a in sys.argv[1:4])
    with tempfile.TemporaryDirectory() as tmp:
        bindir = os.path.join(tmp, "bin")
        os.makedirs(bindir)
        os.makedirs(os.path.join(tmp, "empty"))
        put(bindir, "git", FAKE_GIT)
        os.chmod(os.path.join(bindir, "git"), os.stat(os.path.join(bindir, "git")).st_mode | stat.S_IXUSR)
        tree = git_cases(script, tmp, bindir)
        other_cases(script, tmp, bindir, tree)
    program_cases(compiler, source)
    print("%d checks passed, %d failed" % (ok, bad))
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
