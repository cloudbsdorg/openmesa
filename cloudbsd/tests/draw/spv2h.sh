#!/bin/sh
#-
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/tests/draw/spv2h.sh: a SPIR-V file as a C array of its 32-bit words,
# so that nvk-nvrm-draw carries its shaders and needs no shader compiler to run.
# usage: spv2h.sh NAME FILE.spv   (prints "static const uint32_t NAME[] = {...};")
set -eu

if [ "$#" -ne 2 ]; then
	printf '%s\n' 'usage: spv2h.sh NAME FILE.spv' >&2
	exit 2
fi
name=$1
file=$2
case $name in
''|*[!A-Za-z0-9_]*)
	printf '%s\n' "spv2h.sh: NAME must be a C identifier: $name" >&2
	exit 2
	;;
esac
[ -f "$file" ] && [ -s "$file" ] || {
	printf '%s\n' "spv2h.sh: no SPIR-V file: $file" >&2
	exit 2
}
words_per_line=5
printf 'static const uint32_t %s[] = {\n' "$name"
od -An -tx4 -v "$file" | awk -v per="$words_per_line" '
	{ for (i = 1; i <= NF; i++) w[n++] = $i }
	END {
		for (i = 0; i < n; i++) {
			printf "%s0x%s%s", (i % per == 0 ? "\t" : " "), w[i], (i < n - 1 ? "," : "")
			if (i % per == per - 1 || i == n - 1)
				printf "\n"
		}
	}'
printf '};\n'
