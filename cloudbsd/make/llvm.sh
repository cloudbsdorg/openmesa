#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/llvm.sh: the version check, the choice and the check of the llvm-config.
# Sourced by cloudbsd/make.sh; not run by itself.

# Is the version the version of LLVM 19?
#
# Only "19.x" and "19.x.y" are accepted, with the x and the y digits: a
# version that is empty, that is not a version at all ("19junk", "190")
# or that could not be read is refused.
is_llvm19_version() {
	case $1 in
	19.*) ;;
	*) return 1 ;;
	esac
	rest=${1#19.}
	minor=${rest%%.*}
	case $minor in
	''|*[!0-9]*) return 1 ;;
	esac
	case $rest in
	*.*)
		patch=${rest#*.}
		case $patch in
		''|*[!0-9]*) return 1 ;;
		esac
		case $patch in
		*.*) return 1 ;;
		esac
		;;
	esac
	return 0
}

# CloudBSD fork: the llvm-config that was chosen is named once, so that a
# build says which one it uses and where the value came from.
announced=0
announce_llvm_config() {
	[ "$announced" = 0 ] || return 0
	announced=1
	printf '%s\n' "llvm-config: $llvm_config (from $llvm_config_var)"
}

# CloudBSD fork: the llvm-config must be the path of an executable file.
# A value that is not one is refused before anything is built.  Only the
# commands that build Mesa need it: the command that installs LLVM 19,
# the preflight, the usage and the clean must work without it.
#
# Every message says what to do next: the name of the variable that holds
# the value and the value that is expected there.
check_llvm_config() {
	if [ -z "$llvm_config" ]; then
		die "$llvm_config_var is set but empty; unset it or give a path"
	fi
	case $llvm_config in
	/*) ;;
	*) die "$llvm_config_var is not an absolute path: '$(show_value "$llvm_config")'; set $llvm_config_var=/absolute/path/to/llvm-config19" ;;
	esac
	[ -f "$llvm_config" ] ||
		die "$llvm_config_var is not a file: '$(show_value "$llvm_config")'; choose an executable llvm-config and set $llvm_config_var=/absolute/path/to/executable/llvm-config19"
	[ -x "$llvm_config" ] ||
		die "$llvm_config_var is not executable: '$(show_value "$llvm_config")'; choose an executable llvm-config and set $llvm_config_var=/absolute/path/to/executable/llvm-config19"
	if printf '%s' "$llvm_config" | grep -q "['\"]"; then
		die "$llvm_config_var holds a quote: '$(show_value "$llvm_config")'; set $llvm_config_var to a single-line absolute path without quote characters"
	fi
	[ "$(printf '%s' "$llvm_config" | wc -l)" -eq 0 ] ||
		die "$llvm_config_var holds a newline: '$(show_value "$llvm_config")'; set $llvm_config_var to a single-line absolute path without quote characters"
	# CloudBSD fork: the build needs LLVM 19, because LLVMSPIRVLib comes
	# from that installation.  A llvm-config of another version is
	# refused with a message that says what is needed.
	version=$("$llvm_config" --version 2>/dev/null) || version=''
	if ! is_llvm19_version "$version"; then
		die "$llvm_config_var is not LLVM 19: '$(show_value "$version")'; this build needs LLVM 19, so set $llvm_config_var to the llvm-config of an LLVM 19 installation"
	fi
	announce_llvm_config
}
