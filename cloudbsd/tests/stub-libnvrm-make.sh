#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/tests/stub-libnvrm-make.sh: stands in for make(1) when
# test-make-checks.sh runs make.sh build-libnvrm (MK_LIBNVRM_MAKE).  It writes
# its arguments, one per line, to $STUB_MAKE_ARGS and makes the libnvrm.so the
# real build would leave in MAKEOBJDIR.
set -eu

: "${STUB_MAKE_ARGS:?STUB_MAKE_ARGS names the file for the arguments}"
printf '%s\n' "$@" >"$STUB_MAKE_ARGS"
for arg in "$@"; do
	case $arg in
	MAKEOBJDIR=*) : >"${arg#MAKEOBJDIR=}/libnvrm.so" ;;
	esac
done
