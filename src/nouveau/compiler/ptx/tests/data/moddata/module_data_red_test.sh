#!/bin/sh
# Copyright (c) 2026 REVYTECH, Inc.
# SPDX-License-Identifier: BSD-2-Clause
#
# module_data_red_test.sh - red test for nvptx-compile (openmesa fork), Track
# #2433 item A3: module-scope .global and .const variables, with and without
# initializers.  Written for the fork's owner; the fork is not on
# this host.
#
# Each input is a whole PTX module that the PTX ISA allows (Variables:
# state spaces .global and .const at module scope, Initializers).  The test
# expects nvptx-compile --sm 121 to exit 0 and to write an answer that starts
# with "NVPTXIMG 1" or "NVPTXIMG 2" (A3 writes 2 for a module with data) and holds an entry line for the module's kernel.  It does
# not check the encoding of the data: NVPTXIMG 1 has no record for module
# data yet, so the format change comes first (see the report).
#
# Run: sh module_data_red_test.sh [NVPTX_COMPILE]
# Exit status: the number of failures.
NC=${1:-${CUDA_NATIVE_PTX_COMPILER:-/usr/local/libexec/cuda-native/nvptx-compile}}
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/module-data-red.XXXXXXXX") || exit 99
trap 'rm -rf "$W"' EXIT
fail=0
# case INPUT KERNEL WHAT
check() {
	timeout 60 "$NC" --sm 121 <"$HERE/$1" >"$W/$1.out" 2>"$W/$1.err"
	rc=$?
	if [ $rc -eq 0 ] && head -n 1 "$W/$1.out" | grep -qx 'NVPTXIMG [12]' &&
	    grep -aq "^entry $2 " "$W/$1.out"; then
		echo "ok   $3"
	else
		fail=$((fail + 1))
		echo "FAIL $3 (rc=$rc: $(head -c 200 "$W/$1.err"))"
	fi
}
check direct_global_noinit.ptx k ".global .b64 tab[4], no initializer, ld.global [tab+8]"
check direct_const_noinit.ptx k ".const .b64 tab[4], no initializer, ld.const [tab+8]"
check global_noinit.ptx k ".global .b64 tab[4], no initializer, address by mov.u64 tab, indexed ld.global"
check direct_global_init.ptx k ".global .b64 tab[4] = {1, 2, 3, 4}, ld.global [tab+8]"
check direct_const_init.ptx k ".const .b64 tab[4] = {1, 2, 3, 4}, ld.const [tab+8]"
check global_init.ptx k ".global .b64 tab[4] = {...}, address by mov.u64 tab, indexed ld.global"
check const_init.ptx k ".const .b64 tab[4] = {...}, address by mov.u64 tab, indexed ld.const"
check global_init_f64.ptx kd ".global .b8 tabd[16] = {raw bytes} read as f64 (clang's form of a double table)"
check libdevice_tables.ptx _Z4kexpPdPKd "clang 21 -O3 PTX of exp/log/sin/atan on double: our libdevice's five .const tables"
echo "$fail failed"
exit $fail
