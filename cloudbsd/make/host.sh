#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/host.sh: the host: root, jobs, the architecture and the paths of the build.
# Sourced by cloudbsd/make.sh; not run by itself.

# Builds and tests run as a normal user: the Python and meson scripts of the
# tree never run as root, and no root-owned files land in the build tree.
refuse_root() {
	if [ "$(id -u)" = 0 ]; then
		die "refusing to run '$cmd' as root; run it as a normal user (only install-deps needs root)"
	fi
}

ncpu() {
	if [ -n "$jobs" ]; then
		printf '%s\n' "$jobs"
		return
	fi
	n=$(/sbin/sysctl -n hw.ncpu 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
	n=$((n / 2))
	[ "$n" -ge 1 ] || n=1
	printf '%s\n' "$n"
}

arch_name() {
	case $(uname -m) in
	arm64|aarch64) printf '%s\n' aarch64 ;;
	amd64|x86_64) printf '%s\n' x86_64 ;;
	*) uname -m ;;
	esac
}

libnvrm_dir() { printf '%s\n' "$work/libnvrm"; }
mesa_dir() { printf '%s\n' "$work/mesa"; }
icd_json() { printf '%s\n' "$work/prefix/share/vulkan/icd.d/nvk_nvrm_icd.$(arch_name).json"; }
probe_bin() { printf '%s\n' "$work/probe/nvk-nvrm-probe"; }
compute_bin() { printf '%s\n' "$work/probe/nvk-nvrm-compute"; }
draw_gen_dir() { printf '%s\n' "$work/probe/gen"; }
draw_bin() { printf '%s\n' "$work/probe/nvk-nvrm-draw"; }
pixels_test_bin() { printf '%s\n' "$work/probe/nvk-nvrm-pixels-test"; }
native_file() { printf '%s\n' "$work/native-llvm.ini"; }
