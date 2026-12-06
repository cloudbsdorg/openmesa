#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/clean.sh: the step clean.
# Sourced by cloudbsd/make.sh; not run by itself.

do_clean() {
	refuse_root
	[ -n "$work" ] || die "empty build directory"
	case $work in
	/|"$HOME"|"$top") die "refusing to remove $work" ;;
	esac
	rm -rf "${work:?}"
	printf '%s\n' "clean: removed $work"
}
