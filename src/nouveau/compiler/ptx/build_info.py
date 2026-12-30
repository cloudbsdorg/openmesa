#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 REVYTECH, Inc.
"""The source that nvptx-compile is built from: the openmesa commit, and whether the tree had changes that were not recorded in it.

usage: build_info.py ROOT [--commit COMMIT] [--exclude DIR] --header H

ROOT is the root of the source tree (the project root of meson).  The answer is written to H as three defines (PTX_BUILD_COMMIT,
PTX_BUILD_MODIFIED and PTX_BUILD_SOURCE), and only when it changes, so that a second build relinks nothing; the build makes it at every
build (build_always_stale), so a tree that is changed after the configuration is seen.  That costs one `git status` of the tree for each
run of ninja.

  - in a git tree (the top level of git is ROOT itself) the commit is the full HEAD and the tree is modified when `git status --porcelain`
    lists anything (a changed, a staged or an untracked file, whatever the configuration of git says about untracked files), except
    the files that are untracked under --exclude (the build directory of the tree); the source is "git".  If HEAD is not the same before
    and after the status (a checkout in the middle) the changes are "unknown";
  - in a tree without git (an archive) the commit is the one of --commit (the build option nvptx-commit), whether the tree is modified
    is not known, and the source is "option";
  - with neither, the commit and the change are "unknown" and the source is "unknown".  Nothing is ever guessed.

The option is checked whenever it is given, with git or without it, so that a wrong one is found at once and not when the tree moves.  It is
40 hexadecimal digits, in either case, and the header has them in lower case.
"""
import argparse
import os
import re
import subprocess
import sys

UNKNOWN = "unknown"
COMMIT_PATTERN = re.compile(r"[0-9a-f]{40}")
OPTION_PATTERN = re.compile(r"[0-9a-fA-F]{40}")


def git(src, *args):
    """The standard output of a git command in src (the bytes of the paths, as the system names them), or None when git cannot answer
    there.  The variables that tell git which repository to use are not passed on: the repository is the one of the tree."""
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_") or k in ("GIT_EXEC_PATH", "GIT_CONFIG_NOSYSTEM")}
    try:
        p = subprocess.run(["git", "-C", src] + list(args), capture_output=True, env=env)
    except OSError:
        return None
    return os.fsdecode(p.stdout) if p.returncode == 0 else None


def under(path, directory):
    """Is path inside directory (both absolute and normalized, not resolved: a link in the tree is an entry of the tree)?"""
    return path == directory or path.startswith(directory.rstrip(os.sep) + os.sep)


def changed_paths(status):
    """The (code, path) of each entry of `git status --porcelain -z`: the paths are not quoted, and the original path that follows a
    rename or a copy is skipped."""
    parts = status.split("\0")
    entries = []
    i = 0
    while i < len(parts):
        entry = parts[i]
        i += 1
        if len(entry) < 4:
            continue
        entries.append((entry[:2], entry[3:]))
        if entry[0] in "RC" or entry[1] in "RC":
            i += 1
    return entries


def modified_word(src, status, exclude):
    """What `git status` says of the tree: "yes" when it lists anything, "no" when it lists nothing, and "unknown" when git could not say.
    A file that is untracked under the excluded directory (the build directory) is not a change of the source."""
    if status is None:
        return UNKNOWN
    root = os.path.abspath(src)
    skip = os.path.abspath(exclude) if exclude else None
    for code, path in changed_paths(status):
        if code == "??" and skip and under(os.path.normpath(os.path.join(root, path)), skip):
            continue
        return "yes"
    return "no"


def check_option(option_commit):
    """The option in lower case, or exit when it is given and is not 40 hexadecimal digits."""
    if option_commit and not OPTION_PATTERN.fullmatch(option_commit):
        raise SystemExit("build_info: the commit of the option nvptx-commit is not 40 hexadecimal digits: %r" % option_commit)
    return option_commit.lower()


def git_state(src, exclude):
    """(commit, modified) of a git tree whose top level is src, or None when it is not one."""
    top = git(src, "rev-parse", "--show-toplevel")
    if top is None and os.path.exists(os.path.join(src, ".git")):
        print("build_info: %s has a .git and git does not answer there (a repository of another owner?): the commit is not known" % src,
              file=sys.stderr)
    # git ends the line with one line feed: nothing else of the path is taken away
    if top is None or os.path.realpath(top[:-1] if top.endswith("\n") else top) != os.path.realpath(src):
        return None
    head = git(src, "rev-parse", "--verify", "HEAD")
    if head is None or not COMMIT_PATTERN.fullmatch(head.strip()):
        return None
    status = git(src, "status", "--porcelain", "-z", "--untracked-files=normal")
    # a checkout in the middle gives a commit and a status of two states of the tree: the changes are not known
    if git(src, "rev-parse", "--verify", "HEAD") != head:
        status = None
    return head.strip(), modified_word(src, status, exclude)


def build_info(src, option_commit="", exclude=""):
    """(commit, modified, source): modified is "yes", "no" or "unknown"."""
    option_commit = check_option(option_commit)
    state = git_state(src, exclude)
    if state:
        return state[0], state[1], "git"
    if option_commit:
        return option_commit, UNKNOWN, "option"
    return UNKNOWN, UNKNOWN, UNKNOWN


def header_text(info):
    commit, modified, source = info
    return '#define PTX_BUILD_COMMIT "%s"\n#define PTX_BUILD_MODIFIED "%s"\n#define PTX_BUILD_SOURCE "%s"\n' % (commit, modified, source)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("--commit", default="")
    ap.add_argument("--exclude", default="")
    ap.add_argument("--header", required=True)
    args = ap.parse_args()
    text = header_text(build_info(args.src, args.commit, args.exclude))
    # the header is a regular file that is replaced whole: a link at its place is not followed, and the answer is not rewritten when it is the same
    if os.path.isfile(args.header) and not os.path.islink(args.header):
        with open(args.header) as f:
            if f.read() == text:
                return
    temp = args.header + ".new"
    with open(temp, "w") as f:
        f.write(text)
    os.replace(temp, args.header)


if __name__ == "__main__":
    main()
