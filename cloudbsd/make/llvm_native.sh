#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/llvm_native.sh: the meson native file and the pkg-config directory of the llvm.
# Sourced by cloudbsd/make.sh; not run by itself.

# CloudBSD fork: write the meson native file that names the llvm-config the
# build must use.  Meson would otherwise take llvm-config23 and fail to find
# LLVMSPIRVLib.  The file is written at every build, so that the build tree
# always knows which llvm-config it was set up with.
#
# The file is written under a name of its own, made by mktemp inside the
# build directory, and renamed into place: the name of a file that is being
# written must not be predictable, and a reader of the build directory must
# never see half a file.
write_native_file() {
	mkdir -p "$work"
	tmp=$(mktemp "$work/native-llvm.ini.XXXXXX")
	{
		printf '%s\n' '[binaries]'
		printf "llvm-config = '%s'\n" "$llvm_config"
	} >"$tmp"
	mv "$tmp" "$(native_file)"
}

# The native file the build tree was set up with.
native_stamp() { printf '%s\n' "$work/mesa/.native-llvm.stamp"; }

# CloudBSD fork: remember the native file the build tree was set up with.
record_native_file() {
	mkdir -p "$(mesa_dir)"
	cp "$(native_file)" "$(native_stamp)"
}

# Did the native file change since the build tree was set up?
native_file_changed() {
	[ -f "$(native_stamp)" ] || return 0
	! cmp -s "$(native_stamp)" "$(native_file)"
}

# CloudBSD fork: the pkg-config directory of the selected llvm-config comes
# from that llvm-config, so that the package of the build and the llvm-config
# of the build always belong to the same installation.
#
# The llvm-config is asked once, for its prefix and for its libdir, and the
# values it gives are kept.  The candidates that are built from them are
# the ones that are checked and the ones that the message of a failure
# names, so that the check and the message cannot disagree.
#
# The candidates are:
#   - <prefix>/libdata/pkgconfig, the directory of the packages of the
#     LLVM prefix (LLVMSPIRVLib.pc and libclc.pc of the FreeBSD ports);
#   - <libdir>/pkgconfig, the directory that an installation that keeps
#     them next to the libraries uses.
llvm_pkgconfig_query() {
	pkg_prefix=$("$llvm_config" --prefix 2>/dev/null) || pkg_prefix=''
	pkg_libdir=$("$llvm_config" --libdir 2>/dev/null) || pkg_libdir=''
	pkg_candidates=
	pkg_tried=
	if [ -n "$pkg_prefix" ]; then
		pkg_candidates="$pkg_candidates$pkg_prefix/libdata/pkgconfig
"
		pkg_tried="$pkg_tried --prefix => $pkg_prefix/libdata/pkgconfig
"
	else
		pkg_tried="$pkg_tried --prefix => nothing came back
"
	fi
	if [ -n "$pkg_libdir" ]; then
		pkg_candidates="$pkg_candidates$pkg_libdir/pkgconfig
"
		pkg_tried="$pkg_tried --libdir => $pkg_libdir/pkgconfig
"
	else
		pkg_tried="$pkg_tried --libdir => nothing came back
"
	fi
}

# The first candidate that is a directory.  Nothing is printed when no
# candidate is a directory.
llvm_pkgconfig_dir() {
	printf '%s' "$pkg_candidates" | while IFS= read -r dir; do
		[ -n "$dir" ] || continue
		[ -d "$dir" ] || continue
		printf '%s\n' "$dir"
		break
	done
}

# The .pc files the build needs from the selected installation.
#
# They come from the packages of the fork that install into the prefix of
# the LLVM: spirv-llvm-translator-llvm19 and libclc-llvm19.
REQUIRED_PKG_CONFIG="LLVMSPIRVLib libclc"

# CloudBSD fork: the packages the build needs must come from the directory
# of the selected installation.
#
# PKG_CONFIG_PATH is cleared and PKG_CONFIG_LIBDIR names the selected
# directory alone, so that the package of another installation is never
# found.  The file that is found must also be in that directory.
check_required_pkgconfig() {
	dir=$1
	command -v pkg-config >/dev/null 2>&1 ||
		die "pkg-config is not installed; install it (make install-deps) before the build"
	for pkg in $REQUIRED_PKG_CONFIG; do
		if ! PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$dir" \
		    pkg-config --exists "$pkg" 2>/dev/null; then
			die "the pkg-config file $pkg.pc is not in the directory of the $llvm_config_var '$llvm_config' ($dir); install the packages of the fork that provide it (spirv-llvm-translator-llvm19, libclc-llvm19) or select another llvm-config"
		fi
		found=$(PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$dir" \
		    pkg-config --variable=pcfiledir "$pkg" 2>/dev/null) || found=''
		case $found in
		"$dir"|"$dir"/*) ;;
		*) die "the pkg-config file $pkg.pc was found in '$found' and not in the directory of the $llvm_config_var '$llvm_config' ($dir); select another llvm-config" ;;
		esac
	done
}

# The whole PKG_CONFIG_PATH: the directory of the selected llvm-config
# first, then the one of the caller.
#
# When the selected installation has no pkg-config directory, the build
# fails: the directory of the caller may belong to another LLVM, and the
# build would then use two LLVMs at once.
llvm_pkgconfig_path() {
	llvm_pkgconfig_query
	dir=$(llvm_pkgconfig_dir)
	if [ -z "$dir" ]; then
		die "the pkg-config directory of the $llvm_config_var '$llvm_config' was not found; asked $llvm_config for --prefix and --libdir and got: $pkg_tried"
	fi
	check_required_pkgconfig "$dir"
	printf '%s\n' "$dir${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
}
