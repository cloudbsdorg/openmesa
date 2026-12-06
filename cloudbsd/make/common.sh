#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/common.sh: the failure and the display of a value.
# Sourced by cloudbsd/make.sh; not run by itself.

die() {
	printf 'make.sh: %s\n' "$*" >&2
	exit 1
}

# The value of a setting, with the characters that are not printable shown
# as a question mark: a value is data and never shell source.
show_value() {
	printf '%s' "$1" | tr -c '[:print:]' '?'
}
