#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/build.sh: the steps preflight, install-deps, configure and build.
# Sourced by cloudbsd/make.sh; not run by itself.

do_preflight() {
	PREFLIGHT_COMMANDS=$TOOLS sh "$top/cloudbsd/preflight.sh" "$@"
}

do_install_deps() {
	[ "$(uname -s)" = FreeBSD ] || die "install-deps knows FreeBSD pkg only; install: $PKGS"
	printf '%s\n' "install-deps: pkg install $PKGS"
	if [ "$yes" != 1 ]; then
		if [ ! -t 0 ]; then
			die "install-deps: no terminal to ask; run again with YES=1 if you are fully aware"
		fi
		printf '%s' "install these packages? type YES: "
		read -r ans
		[ "$ans" = YES ] || die "install-deps: not confirmed"
	fi
	if [ "$(id -u)" = 0 ]; then
		pkg install -y $PKGS
	else
		sudo pkg install -y $PKGS
	fi
}

mesa_opts_run() {
	set -- "$@" \
	    "--prefix=$work/prefix" \
	    "-Dbuildtype=debugoptimized" \
	    "-Dvulkan-drivers=nvk" \
	    "-Dgallium-drivers=" \
	    "-Dplatforms=" \
	    "-Dglx=disabled" \
	    "-Degl=disabled" \
	    "-Dgbm=disabled" \
	    "-Dopengl=false" \
	    "-Dgles1=disabled" \
	    "-Dgles2=disabled" \
	    "-Dvideo-codecs=" \
	    "-Dvulkan-layers=" \
	    "-Dtools=" \
	    "-Dllvm=enabled" \
	    "-Dnvk-kmd=nvrm" \
	    "-Dnvrm-include-dir=$nvrm_src/lib/libnvrm/include" \
	    "-Dnvrm-lib-dir=$(libnvrm_dir)"
	"$@"
}

do_configure() {
	check_llvm_config
	printf '%s\n' "nothing to configure"
	mesa_opts_run printf '%s\n' "build options:"
	printf '%s\n' "libnvrm from: $nvrm_src/lib/libnvrm" \
	    "build directory: $work"
}

# The fake backend's profiles are made-up test data, not part of libnvrm
# (nvidia-gb10-freebsd commit 81f134a): the library links them only when its
# build is given the file that holds them.  Without it the fake backend has
# no GPU and every test row that needs one fails.
# The path is made absolute: libnvrm's make runs in another directory.
fake_fixtures_file() {
	case $nvrm_src in
	/*) fx_root=$nvrm_src ;;
	*) fx_root=$PWD/$nvrm_src ;;
	esac
	printf '%s\n' "$fx_root/tests/libnvrm/fixtures/nvrm_fake_profiles.c"
}

do_fake_fixtures() {
	f=$(fake_fixtures_file)
	[ -f "$f" ] || die "no fake profile fixtures at $f (set NVRM_SRC)"
	printf '%s\n' "$f"
}

# The profile names of the fixtures file.  discrete, unified and altra are
# the ones the test rows use; untabled and sparse are made-up names only the
# fixtures carry, so a library whose own text says "discrete" or "unified"
# is not taken for one built with them.
fake_profile_names="discrete unified altra untabled sparse"

# libnvrm_has_fake_profiles LIB: 0 when LIB carries every fixture profile
# name, 1 when it lacks one (the missing names are said), 2 when LIB is
# usage-wrong, missing or unreadable.
libnvrm_has_fake_profiles() {
	if [ "$#" -ne 1 ] || [ -z "$1" ]; then
		printf 'usage: make.sh libnvrm-fake-profiles LIB\n' >&2
		return 2
	fi
	if [ ! -f "$1" ] || [ ! -r "$1" ]; then
		printf 'make.sh: libnvrm at %s is missing or unreadable; run make build\n' "$1" >&2
		return 2
	fi
	missing=
	for name in $fake_profile_names; do
		LC_ALL=C grep -aq -- "$name" "$1" && grep_status=0 || grep_status=$?
		case $grep_status in
		0) ;;
		1) missing="$missing $name" ;;
		*) return 2 ;;
		esac
	done
	[ -z "$missing" ] && return 0
	printf 'make.sh: %s has no fake GPU (missing fake profile:%s); build libnvrm with NVRM_FAKE_FIXTURES, which make build does\n' \
	    "$1" "$missing" >&2
	return 1
}

build_libnvrm() {
	src=$nvrm_src/lib/libnvrm
	[ -f "$src/include/nvrm/nvrm.h" ] || die "no libnvrm at $src (set NVRM_SRC)"
	fixtures=$(do_fake_fixtures) || exit 1
	mkdir -p "$(libnvrm_dir)"
	set -- MAKEOBJDIR="$(libnvrm_dir)" MK_PROFILE=no MK_TESTS=no WITHOUT_MAN=yes \
	    NVRM_FAKE_FIXTURES="$fixtures"
	if [ -n "${MK_OGKM:-}" ]; then
		set -- "$@" OGKM="$MK_OGKM"
	fi
	# libnvrm is a FreeBSD bsd.lib.mk library: build it with the base make.
	# MK_LIBNVRM_MAKE is a test seam: the one executable that stands in for
	# make(1), never words.
	"${MK_LIBNVRM_MAKE:-/usr/bin/make}" -C "$src" "$@"
	[ -f "$(libnvrm_dir)/libnvrm.so" ] || die "libnvrm did not build"
}

# CloudBSD fork: set the build tree up with the native file.  A tree that
# was set up with another llvm-config is reconfigured with the native file,
# so that the setting is never ignored.
configure_mesa() {
	check_llvm_config
	write_native_file
	# CloudBSD fork: LLVMSPIRVLib comes from the pkgconfig directory of
	# the selected llvm-config, and meson resolves the dependencies when it
	# sets the build tree up: the path is in the environment before meson
	# runs.
	pkg_path=$(llvm_pkgconfig_path) || exit 1
	PKG_CONFIG_PATH=$pkg_path
	export PKG_CONFIG_PATH
	if [ ! -f "$(mesa_dir)/build.ninja" ]; then
		mesa_opts_run meson setup "$(mesa_dir)" "$top" \
		    --native-file "$(native_file)"
		record_native_file
		return 0
	fi
	if native_file_changed; then
		mesa_opts_run meson setup --reconfigure "$(mesa_dir)" "$top" \
		    --native-file "$(native_file)"
		record_native_file
	fi
}

build_mesa() {
	configure_mesa
	mesa_opts_run meson configure "$(mesa_dir)"
	ninja -C "$(mesa_dir)" -j"$(ncpu)"
	meson install -C "$(mesa_dir)" --quiet
}

# The SPIR-V of the draw test's two shaders as words in a header made here
# (spv2h.sh), so the test carries them and nothing else needs the compiler.
build_draw_shaders() {
	d=$top/cloudbsd/tests/draw
	g=$(draw_gen_dir)
	mkdir -p "$g"
	glslangValidator -V --target-env vulkan1.1 -o "$g/draw.vert.spv" "$d/draw.vert"
	glslangValidator -V --target-env vulkan1.1 -o "$g/draw.frag.spv" "$d/draw.frag"
	{
		printf '%s\n' '/* made by cloudbsd/make.sh build from draw.vert and draw.frag */' \
		    '#ifndef NVK_NVRM_DRAW_SHADERS_H' \
		    '#define NVK_NVRM_DRAW_SHADERS_H' '#include <stdint.h>'
		sh "$d/spv2h.sh" draw_vert_spv "$g/draw.vert.spv"
		sh "$d/spv2h.sh" draw_frag_spv "$g/draw.frag.spv"
		printf '%s\n' '#endif'
	} >"$g/shaders.h"
}

build_probe() {
	mkdir -p "$work/probe"
	${CC:-cc} -std=c11 -Wall -Wextra -Werror -I/usr/local/include \
	    -I"$top/src/nouveau/vulkan" -o "$(probe_bin)" \
	    "$top/cloudbsd/tests/nvk-nvrm-probe.c" -L/usr/local/lib -lvulkan
	${CC:-cc} -std=c11 -Wall -Wextra -Werror -I/usr/local/include \
	    -o "$(compute_bin)" "$top/cloudbsd/tests/nvk-nvrm-compute.c" \
	    -L/usr/local/lib -lvulkan
	# the draw test (tests/draw/) and the test of its pixel check
	build_draw_shaders
	d=$top/cloudbsd/tests/draw
	${CC:-cc} -std=c11 -Wall -Wextra -Werror -I/usr/local/include \
	    -I"$(draw_gen_dir)" -o "$(draw_bin)" "$d/main.c" "$d/device.c" "$d/run.c" \
	    "$d/record.c" "$d/report.c" "$d/pixels.c" \
	    -L/usr/local/lib -lvulkan
	${CC:-cc} -std=c11 -Wall -Wextra -Werror \
	    -o "$(pixels_test_bin)" "$d/pixels-test.c" "$d/pixels.c"
}

do_build() {
	refuse_root
	check_llvm_config
	build_libnvrm
	build_mesa
	build_probe
	printf '%s\n' "build: ok" "  ICD: $(icd_json)" "  probe: $(probe_bin)" \
	    "  compute probe: $(compute_bin)" "  draw test: $(draw_bin)"
}
