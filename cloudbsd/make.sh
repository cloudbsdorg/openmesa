#!/bin/sh
#-
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make.sh: the logic behind the fork's Makefile (FORK-NOTES.md).
# Usage: see USAGE below.
# Settings come from MK_* in the environment (the Makefile passes them).
set -eu

top=$(cd "$(dirname "$0")/.." && pwd)
cmd=${1:-}
[ $# -gt 0 ] && shift

nvrm_src=${MK_NVRM_SRC:-$HOME/work/gb10/nvidia-gb10-freebsd}
work=${MK_WORK:-$top/cloudbsd-build}
jobs=${MK_JOBS:-}
yes=0
if [ "${MK_YES:-0}" = 1 ] || [ "${MK_ASSUME_YES:-0}" = 1 ]; then
	yes=1
fi

# install-deps installs LLVM 19 and its SPIR-V translator.  Where LLVM 23 is
# installed as well, meson would pick that one and fail to find a translator
# for it, so the LLVM 19 of the packages is named unless the caller named one.
if [ -z "${LLVM_CONFIG:-}" ] && [ -x /usr/local/bin/llvm-config19 ]; then
	LLVM_CONFIG=/usr/local/bin/llvm-config19
	PKG_CONFIG_PATH=/usr/local/llvm19/libdata/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
	export LLVM_CONFIG PKG_CONFIG_PATH
fi

# The packages a FreeBSD build needs (pkg names; FreeBSD 16-CURRENT ports).
PKGS="meson ninja pkgconf python312 py312-mako py312-pyyaml py312-packaging \
rust rust-bindgen-cli llvm19 libclc-llvm19 spirv-llvm-translator-llvm19 \
spirv-tools glslang libdrm expat bison vulkan-headers vulkan-loader \
vulkan-tools"
TOOLS="git cc meson ninja rustc bindgen python3 pkg-config vulkaninfo"
USAGE="usage: make.sh <preflight|install-deps|configure|build|test|no-nouveau|no-gallium-nouveau|no-host-visible-vram FILE|compute-faults-at-engine STATUS JSONL ERRLOG|clean>"

die() {
	printf 'make.sh: %s\n' "$*" >&2
	exit 1
}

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
	printf '%s\n' "nothing to configure"
	mesa_opts_run printf '%s\n' "build options:"
	printf '%s\n' "libnvrm from: $nvrm_src/lib/libnvrm" \
	    "build directory: $work"
}

build_libnvrm() {
	src=$nvrm_src/lib/libnvrm
	[ -f "$src/include/nvrm/nvrm.h" ] || die "no libnvrm at $src (set NVRM_SRC)"
	mkdir -p "$(libnvrm_dir)"
	set -- MAKEOBJDIR="$(libnvrm_dir)" MK_PROFILE=no MK_TESTS=no WITHOUT_MAN=yes
	if [ -n "${MK_OGKM:-}" ]; then
		set -- "$@" OGKM="$MK_OGKM"
	fi
	# libnvrm is a FreeBSD bsd.lib.mk library: build it with the base make.
	/usr/bin/make -C "$src" "$@"
	[ -f "$(libnvrm_dir)/libnvrm.so" ] || die "libnvrm did not build"
}

build_mesa() {
	if [ ! -f "$(mesa_dir)/build.ninja" ]; then
		mesa_opts_run meson setup "$(mesa_dir)" "$top"
	fi
	mesa_opts_run meson configure "$(mesa_dir)"
	ninja -C "$(mesa_dir)" -j"$(ncpu)"
	meson install -C "$(mesa_dir)" --quiet
}

build_probe() {
	mkdir -p "$work/probe"
	${CC:-cc} -std=c11 -Wall -Wextra -Werror -I/usr/local/include \
	    -I"$top/src/nouveau/vulkan" -o "$(probe_bin)" \
	    "$top/cloudbsd/tests/nvk-nvrm-probe.c" -L/usr/local/lib -lvulkan
	${CC:-cc} -std=c11 -Wall -Wextra -Werror -I/usr/local/include \
	    -o "$(compute_bin)" "$top/cloudbsd/tests/nvk-nvrm-compute.c" \
	    -L/usr/local/lib -lvulkan
}

do_build() {
	refuse_root
	build_libnvrm
	build_mesa
	build_probe
	printf '%s\n' "build: ok" "  ICD: $(icd_json)" "  probe: $(probe_bin)" \
	    "  compute probe: $(compute_bin)"
}

# run_fake <profile> [VAR=value...] <command...>: run with only this ICD and
# the fake backend; extra assignments go to the environment too.
run_fake() {
	profile=$1
	shift
	env -i HOME="$HOME" PATH=/usr/bin:/bin:/usr/local/bin \
	    TMPDIR="$work/tmp" NVRM_BACKEND=fake NVRM_FAKE_PROFILE="$profile" \
	    LD_LIBRARY_PATH="$(libnvrm_dir)" VK_ICD_FILENAMES="$(icd_json)" \
	    NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1 "$@"
}

fail=0
check() {
	name=$1
	shift
	if "$@"; then
		printf 'ok   %s\n' "$name"
	else
		printf 'FAIL %s\n' "$name"
		fail=1
	fi
}

has() { grep -qF -- "$2" "$1"; }
lacks() { ! grep -qF -- "$2" "$1"; }
# no-host-visible-vram FILE: FILE is the probe's JSON Lines (one object per
# device, any JSON layout of a line).  Each device object must carry a
# memoryTypes list whose entries all have an integer "flags" and at least one
# device-local type without host visibility (the VRAM), and no type may be both
# device-local (bit 1) and host-visible (bit 2), whatever its other bits.
# Exit 0: all of that holds.  1: a host-visible device-local type was found
# (named on stderr; this wins over a malformed entry elsewhere).  2: nothing to
# judge (wrong arguments, unreadable or non-UTF-8 file, a directory, not JSON,
# no memoryTypes, a non-integer flags, a device with no VRAM type), so a
# changed JSON shape fails here and never passes by absence.
no_host_visible_vram() {
	if [ "$#" -ne 1 ]; then
		printf 'no-host-visible-vram: expected exactly one FILE (usage: make.sh no-host-visible-vram FILE)\n' >&2
		return 2
	fi
	python3 -I - "$1" <<'PYEOF'
import json, sys

path = sys.argv[1]
try:
    with open(path, encoding="utf-8") as f:
        text = f.read()
except (OSError, UnicodeError) as e:
    print("no-host-visible-vram: cannot read %s: %s" % (path, e), file=sys.stderr)
    sys.exit(2)
dec = json.JSONDecoder()
pos = 0
objs = []
try:
    while True:
        while pos < len(text) and text[pos].isspace():
            pos += 1
        if pos >= len(text):
            break
        obj, pos = dec.raw_decode(text, pos)
        objs.append(obj)
except ValueError as e:
    print("no-host-visible-vram: %s is not JSON: %s" % (path, e), file=sys.stderr)
    sys.exit(2)
if not objs:
    print("no-host-visible-vram: %s has no JSON object" % path, file=sys.stderr)
    sys.exit(2)
bad = 0
problem = None
for n, obj in enumerate(objs):
    mt = obj.get("memoryTypes") if isinstance(obj, dict) else None
    if not isinstance(mt, list):
        problem = problem or "object %d has no memoryTypes list" % n
        continue
    vram = 0
    for i, t in enumerate(mt):
        fl = t.get("flags") if isinstance(t, dict) else None
        if not isinstance(fl, int) or isinstance(fl, bool):
            problem = problem or "object %d memory type %d has no integer flags" % (n, i)
        elif fl & 1 and fl & 2:
            bad += 1
            print("%s: object %d memory type %d (flags %d) is both DEVICE_LOCAL and HOST_VISIBLE"
                  % (path, n, i, fl), file=sys.stderr)
        elif fl & 1:
            vram += 1
    if vram == 0:
        problem = problem or "object %d has no device-local type to judge" % n
if bad:
    sys.exit(1)
if problem:
    print("no-host-visible-vram: %s: %s" % (path, problem), file=sys.stderr)
    sys.exit(2)
PYEOF
}

# compute_faults_at_engine STATUS JSONL ERRLOG: the compute probe's outcome on
# the fake backend (the fake engine runs one program of its own and faults any
# other, error notifier 13).  Required, in this order: exit status 1; steps
# vkCreateDevice, vkCreateShaderModule, vkCreateComputePipelines,
# vkAllocateCommandBuffers, vkEndCommandBuffer, vkCreateFence, vkQueueSubmit
# all present; every step before the submit VK_SUCCESS; exactly one
# vkQueueSubmit, the last step, VK_ERROR_DEVICE_LOST; a verdict naming that
# step with ok false; and the driver log names the dead channel and the error
# notifier 13.  What fails is said on stderr.
compute_faults_at_engine() {
	if [ "$#" -ne 3 ]; then
		printf 'compute-faults-at-engine: usage: make.sh compute-faults-at-engine STATUS JSONL ERRLOG\n' >&2
		return 2
	fi
	python3 -I - "$@" <<'PYEOF'
import json, sys

try:
    status = int(sys.argv[1])
except ValueError:
    print("compute-faults-at-engine: STATUS must be an integer", file=sys.stderr)
    sys.exit(2)
jsonl, errlog = sys.argv[2], sys.argv[3]

def no(msg):
    print("compute probe: " + msg, file=sys.stderr)
    sys.exit(1)

if status != 1:
    no("exit status %d, want 1" % status)
try:
    objs = [json.loads(l) for l in open(jsonl, encoding="utf-8") if l.strip()]
    log = open(errlog, encoding="utf-8", errors="replace").read()
except (OSError, ValueError) as e:
    no("cannot read the output: %s" % e)
steps = [o for o in objs if "step" in o]
names = [o["step"] for o in steps]
need = ["vkCreateDevice", "vkCreateShaderModule", "vkCreateComputePipelines",
        "vkAllocateCommandBuffers", "vkEndCommandBuffer", "vkCreateFence",
        "vkQueueSubmit"]
at = -1
for n in need:
    if n not in names[at + 1:]:
        no("step %s missing or out of order" % n)
    at = names.index(n, at + 1)
if names.count("vkQueueSubmit") != 1 or names[-1] != "vkQueueSubmit":
    no("want exactly one vkQueueSubmit, as the last step: %s" % names)
for o in steps[:-1]:
    if o.get("result") != "VK_SUCCESS":
        no("step %s did not succeed: %s" % (o["step"], o.get("result")))
if steps[-1].get("result") != "VK_ERROR_DEVICE_LOST":
    no("vkQueueSubmit result is %s, want VK_ERROR_DEVICE_LOST" % steps[-1].get("result"))
v = [o for o in objs if "verdict" in o]
if len(v) != 1 or v[0].get("verdict") != "a step failed: vkQueueSubmit" or v[0].get("ok") is not False:
    no("verdict is not a failed vkQueueSubmit: %s" % v)
if "the channel is dead (error notifier 13)" not in log:
    no("the driver log does not name the dead channel and error notifier 13")
PYEOF
}

no_nouveau() {
	if [ "$#" -eq 0 ]; then
		printf '%s\n' 'no_nouveau: no file given (usage: make.sh no-nouveau FILE...)' >&2
		return 2
	fi
	matches=$(grep -il nouveau "$@") && status=0 || status=$?
	case $status in
	0)
		printf 'nouveau found in:\n%s\n' "$matches" >&2
		return 1
		;;
	1) return 0 ;;
	*) return 2 ;;
	esac
}
no_nouveau_returns() {
	want=$1
	shift
	got=0
	no_nouveau "$@" 2>/dev/null || got=$?
	[ "$got" -eq "$want" ]
}

no_nouveau_uapi_deps() {
	[ "$#" -eq 1 ] && [ -s "$1" ] || {
		printf 'missing or empty ninja deps file: %s\n' "${1:-}" >&2
		return 2
	}
	uapi_matches=$(grep -E 'nouveau_drm\.h|drm_is_nouveau\.h|/nvif/|libdrm/nouveau|nouveau_(bo|device|context|private)\.h' "$1") && uapi_status=0 || uapi_status=$?
	case $uapi_status in
	0)
		printf 'nouveau uAPI dependency found:\n%s\n' "$uapi_matches" >&2
		return 1
		;;
	1) return 0 ;;
	*) return 2 ;;
	esac
}

no_nouveau_uapi_deps_returns() {
	want=$1
	file=$2
	got=0
	no_nouveau_uapi_deps "$file" 2>/dev/null || got=$?
	[ "$got" -eq "$want" ]
}

no_nouveau_ws_targets() {
	ws_targets=$1
	ws_ninja_status=$2
	[ "$ws_ninja_status" -eq 0 ] || {
		printf 'ninja -t targets all failed with status %s\n' "$ws_ninja_status" >&2
		return 2
	}
	[ -s "$ws_targets" ] || {
		printf 'missing or empty ninja targets file: %s\n' "$ws_targets" >&2
		return 2
	}
	ws_matches=$(grep -F 'nouveau_ws' "$ws_targets") && ws_grep_status=0 || ws_grep_status=$?
	case $ws_grep_status in
	0)
		printf 'nouveau winsys target found:\n%s\n' "$ws_matches" >&2
		return 1
		;;
	1) return 0 ;;
	*) return 2 ;;
	esac
}

no_nouveau_ws_targets_returns() {
	want=$1
	file=$2
	got=0
	no_nouveau_ws_targets "$file" 0 2>/dev/null || got=$?
	[ "$got" -eq "$want" ]
}

no_gallium_nouveau() {
	gallium_deps=$1
	gallium_targets=$2
	[ -s "$gallium_deps" ] || {
		printf 'missing or empty ninja deps file: %s\n' "$gallium_deps" >&2
		return 2
	}
	[ -s "$gallium_targets" ] || {
		printf 'missing or empty ninja targets file: %s\n' "$gallium_targets" >&2
		return 2
	}
	gallium_deps_matches=$(grep -E 'src/gallium/drivers/nouveau/|src/gallium/winsys/nouveau/' "$gallium_deps") && gallium_deps_status=0 || gallium_deps_status=$?
	gallium_targets_matches=$(grep -E 'gallium/drivers/nouveau|gallium/winsys/nouveau' "$gallium_targets") && gallium_targets_status=0 || gallium_targets_status=$?
	[ "$gallium_deps_status" -le 1 ] && [ "$gallium_targets_status" -le 1 ] || return 2
	if [ "$gallium_deps_status" -eq 0 ] || [ "$gallium_targets_status" -eq 0 ]; then
		printf 'gallium nouveau in the build:\n' >&2
		[ "$gallium_deps_status" -ne 0 ] || printf '%s\n' "$gallium_deps_matches" >&2
		[ "$gallium_targets_status" -ne 0 ] || printf '%s\n' "$gallium_targets_matches" >&2
		return 1
	fi
	return 0
}

no_gallium_nouveau_returns() {
	want=$1
	shift
	got=0
	no_gallium_nouveau "$@" 2>/dev/null || got=$?
	[ "$got" -eq "$want" ]
}

no_nouveau_uapi() {
	uapi_deps=$1
	uapi_ninja_status=$2
	[ "$uapi_ninja_status" -eq 0 ] || {
		printf 'ninja -t deps failed with status %s\n' "$uapi_ninja_status" >&2
		return 2
	}
	[ ! -e "$top/include/drm-uapi/nouveau_drm.h" ] || {
		printf '%s\n' 'include/drm-uapi/nouveau_drm.h still exists' >&2
		return 1
	}
	no_nouveau_uapi_deps "$uapi_deps" || return $?
	if ! grep -qE 'libvulkan_nvk_nvrm|libnvk\.a\.p' "$uapi_deps"; then
		printf 'ninja deps file names no NVK library object (libvulkan_nvk_nvrm or libnvk.a.p): %s\n' "$uapi_deps" >&2
		return 2
	fi
	return 0
}

no_nouveau_uapi_returns() {
	want=$1
	file=$2
	got=0
	no_nouveau_uapi "$file" 0 2>/dev/null || got=$?
	[ "$got" -eq "$want" ]
}

upstream_copies_match() {
	if [ -L "$top/UPSTREAM-AGENTS.md" ] || [ ! -f "$top/UPSTREAM-AGENTS.md" ]; then
		printf '%s\n' 'UPSTREAM-AGENTS.md is missing or not a regular file' >&2
		return 1
	fi
	status=0
	for file in UPSTREAM-CLAUDE.md UPSTREAM-GEMINI.md; do
		if [ -L "$top/$file" ]; then
			printf '%s\n' "$file is a symbolic link; it must be a regular copy" >&2
			status=1
		elif [ ! -f "$top/$file" ]; then
			printf '%s\n' "$file is missing; copy UPSTREAM-AGENTS.md to it" >&2
			status=1
		elif ! cmp -s "$top/$file" "$top/UPSTREAM-AGENTS.md"; then
			printf '%s\n' "$file differs; copy UPSTREAM-AGENTS.md over it" >&2
			status=1
		fi
	done
	return "$status"
}

do_test() {
	refuse_root
	[ -x "$(probe_bin)" ] && [ -x "$(compute_bin)" ] && [ -f "$(icd_json)" ] || die "no build in $work: run make build first (with the same WORK)"
	mkdir -p "$work/tmp" "$work/test"
	out=$work/test

	installed_names=$(find "$work/prefix" -iname '*nouveau*' -print) && find_status=0 || find_status=$?
	if [ "$find_status" -eq 0 ] && [ -n "$installed_names" ]; then
		printf 'nouveau in installed file names:\n%s\n' "$installed_names" >&2
	fi
	check "no installed file name contains nouveau" \
	    test "$find_status" -eq 0 -a -z "$installed_names"
	check "installed JSON files contain no nouveau names" \
	    find "$work/prefix" -type f -name '*.json' \
	    -exec sh "$top/cloudbsd/make.sh" no-nouveau {} +

	ninja -C "$(mesa_dir)" -t deps >"$out/ninja-deps.txt" && deps_status=0 || deps_status=$?
	check "no nouveau uAPI in the build" \
	    no_nouveau_uapi "$out/ninja-deps.txt" "$deps_status"
	ninja -C "$(mesa_dir)" -t targets all >"$out/ninja-targets.txt" && targets_status=0 || targets_status=$?
	check "no nouveau winsys target in the build graph" \
	    no_nouveau_ws_targets "$out/ninja-targets.txt" "$targets_status"
	printf '%s\n' 'src/foo.o: include/drm-uapi/nouveau_drm.h' >"$out/fixture-nouveau-uapi-deps.txt"
	check "nouveau uAPI deps check rejects a planted header" \
	    no_nouveau_uapi_deps_returns 1 "$out/fixture-nouveau-uapi-deps.txt"
	printf '%s\n' 'src/foo.o: /usr/local/include/libdrm/nouveau/nvif/ioctl.h' >"$out/fixture-nouveau-uapi-nvif-deps.txt"
	check "nouveau uAPI deps check rejects a planted nvif header" \
	    no_nouveau_uapi_deps_returns 1 "$out/fixture-nouveau-uapi-nvif-deps.txt"
	printf '%s\n' 'src/foo.o: include/foo.h' >"$out/fixture-no-nvk-library-deps.txt"
	check "nouveau uAPI check rejects deps with no NVK library object" \
	    no_nouveau_uapi_returns 2 "$out/fixture-no-nvk-library-deps.txt"
	printf '%s\n' 'src/nouveau/winsys/libnouveau_ws.a: STATIC_LINKER' >"$out/fixture-nouveau-winsys-target.txt"
	check "nouveau winsys build-graph check rejects a planted target" \
	    no_nouveau_ws_targets_returns 1 "$out/fixture-nouveau-winsys-target.txt"
	printf '%s\n' 'src/foo.o: ../src/gallium/drivers/nouveau/nv50/nv50_screen.c' >"$out/fixture-gallium-nouveau-deps.txt"
	printf '%s\n' 'src/gallium/winsys/nouveau/drm/libnouveauwinsys.a: STATIC_LINKER' >"$out/fixture-gallium-nouveau-targets.txt"
	check "no gallium nouveau source in the build" \
	    no_gallium_nouveau "$out/ninja-deps.txt" "$out/ninja-targets.txt"
	check "gallium nouveau check rejects a planted deps source" \
	    no_gallium_nouveau_returns 1 "$out/fixture-gallium-nouveau-deps.txt" "$out/ninja-targets.txt"
	check "gallium nouveau check rejects a planted target" \
	    no_gallium_nouveau_returns 1 "$out/ninja-deps.txt" "$out/fixture-gallium-nouveau-targets.txt"
	check "make.sh check functions (tests/test-make-checks.sh)" \
	    sh "$top/cloudbsd/tests/test-make-checks.sh" "$out/make-checks"

	# The unit tests of the nvrm backend (cloudbsd/tests/nvkmd-nvrm-test.c):
	# every operation and every error path, against the fake backend.
	check "the unit test was built: libnvrm.a must be in $(libnvrm_dir); run make build first" \
	    test -x "$(mesa_dir)/src/nouveau/vulkan/nvkmd_nvrm_test"
	TMPDIR="$work/tmp" meson test -v -C "$(mesa_dir)" --no-rebuild nvkmd_nvrm \
	    >"$out/nvkmd-nvrm-test.log" 2>&1 && unit_status=0 || unit_status=$?
	check "nvkmd nvrm backend unit tests pass" test "$unit_status" -eq 0
	# a test that was not built, or ran nothing, must not pass for lack of output
	check "nvkmd nvrm backend unit tests ran their checks" \
	    grep -Eq 'nvkmd_nvrm_test: [1-9][0-9]* checks, 0 failed' "$out/nvkmd-nvrm-test.log"

	# profile:chipset name:PCI device id, from libnvrm's fake backend
	# (lib/libnvrm/nvrm_fake.c): discrete is GB206-shaped, unified GB20B.
	for row in discrete:GB206:11524 unified:GB20B:11794; do
		p=${row%%:*}
		rest=${row#*:}
		chip=${rest%%:*}
		devid=${rest#*:}

		run_fake "$p" "$(probe_bin)" >"$out/$p.jsonl" 2>"$out/$p.err" || :
		check "$p: probe lists one NVK device" \
		    test "$(grep -c '"driverIsMesaNvk":true' "$out/$p.jsonl")" = 1
		check "$p: device name carries the chipset libnvrm reports" \
		    has "$out/$p.jsonl" "(NVK $chip)\""
		check "$p: PCI device id from libnvrm" \
		    has "$out/$p.jsonl" "\"deviceID\":$devid,"
		check "$p: vkCreateDevice succeeds" \
		    has "$out/$p.jsonl" '"createDevice":"VK_SUCCESS"'
		expected_driver=$(sed -n 's/.*"expectedDriverName":"\([^"]*\)".*/\1/p' "$out/$p.jsonl" | head -1)
		actual_driver=$(sed -n 's/.*"driverName":"\([^"]*\)".*/\1/p' "$out/$p.jsonl" | head -1)
		check "$p: driver name identifies NVK on libnvrm" \
		    test -n "$expected_driver" -a "$actual_driver" = "$expected_driver"

		# vulkaninfo creates a device before it prints, so this also
		# proves the device, memory, VA and the first submits.
		run_fake "$p" vulkaninfo --summary >"$out/$p.vulkaninfo" 2>&1 && vi_status=0 || vi_status=$?
		check "$p: vulkaninfo --summary succeeds" test "$vi_status" -eq 0
		check "$p: vulkaninfo lists the device" \
		    has "$out/$p.vulkaninfo" "(NVK $chip)"
		check "$p: vulkaninfo did not crash" \
		    lacks "$out/$p.vulkaninfo" "Segmentation fault"

		# The compute dispatch.  libnvrm's fake engine runs exactly one
		# program of its own and faults a launch of any other (the channel
		# error notifier 13, "unsupported"), and NVK's compiled shader is
		# another, so the dispatch cannot complete here; it completes on the
		# card (test-boot row nvk-nvrm-vulkan).  What the fake can prove, and
		# what is asserted, is the path up to the engine: NVK compiles the
		# shader and builds the pipeline, records the command buffer, and the
		# submit reaches the channel, which answers with that one fault.  Any
		# other outcome (a step before the submit failing, the submit
		# succeeding, or a different error) fails these rows.
		run_fake "$p" "$(compute_bin)" --submit-only \
		    >"$out/$p.compute.jsonl" 2>"$out/$p.compute.err" && cp_status=0 || cp_status=$?
		check "$p: compute: the submit reaches the channel, which faults (the fake runs no NVK shader)" \
		    compute_faults_at_engine "$cp_status" "$out/$p.compute.jsonl" "$out/$p.compute.err"
		check "$p: program output contains no nouveau names" \
		    no_nouveau "$out/$p.jsonl" "$out/$p.err" "$out/$p.vulkaninfo" \
		    "$out/$p.compute.jsonl" "$out/$p.compute.err"
	done

	# Where the RM cannot bind the copy engine on a graphics channel (what the
	# RM backend answers today), the device is made without it, the pipeline
	# is built and the submit reaches the channel (the fault at the engine is
	# the fake's, as above), and the log says why.
	run_fake discrete NVRM_FAKE_FAIL=nocopygraphics "$(compute_bin)" --submit-only \
	    >"$out/nocopy.compute.jsonl" 2>"$out/nocopy.compute.err" \
	    && nc_status=0 || nc_status=$?
	check "no copy engine on the graphics channel: the channel faults at the engine as on discrete" \
	    compute_faults_at_engine "$nc_status" "$out/nocopy.compute.jsonl" "$out/nocopy.compute.err"
	check "no copy engine on the graphics channel: the log says why" \
	    has "$out/nocopy.compute.err" "the copy engine cannot be bound on a graphics channel"

	# A failed step names its reason: the fake refuses the channel, and the
	# compute probe says which step and why.
	run_fake discrete NVRM_FAKE_FAIL=chancreate "$(compute_bin)" --submit-only \
	    >"$out/chancreate.compute.jsonl" 2>"$out/chancreate.compute.err" \
	    && cc_status=0 || cc_status=$?
	check "channel creation refused: the compute probe fails" \
	    test "$cc_status" -eq 1
	check "channel creation refused: the failing step is named" \
	    has "$out/chancreate.compute.jsonl" '"step":"vkCreateDevice","result":"VK_ERROR_INITIALIZATION_FAILED"'
	check "channel creation refused: the driver log has the reason" \
	    has "$out/chancreate.compute.err" "channel creation"

	printf '%s\n' 'library_path: libvulkan_nouveau.so' >"$out/fixture-leak.txt"
	check "leak check catches a planted nouveau name" \
	    no_nouveau_returns 1 "$out/fixture-leak.txt"
	check "leak check rejects a missing path" \
	    no_nouveau_returns 2 "$out/missing-leak-check"

	# No GPU, and no nvidia driver at all: NVK lists no device and reports no
	# error of its own.  (With no device in any ICD the loader itself answers
	# VK_ERROR_INITIALIZATION_FAILED; that is the loader, not NVK.)
	for f in nogpu open; do
		run_fake discrete NVRM_FAKE_FAIL=$f "$(probe_bin)" \
		    >"$out/$f.jsonl" 2>"$out/$f.err" || :
		check "fake failure $f: no NVK device" \
		    has "$out/$f.jsonl" '"error":"no physical device"'
		check "fake failure $f: no error from NVK" \
		    lacks "$out/$f.err" "MESA: error"
		check "fake failure $f: the loader did not reject the ICD" \
		    lacks "$out/$f.err" "Failed in ICD"
	done

	# Fail-closed VRAM rule (DESIGN.md note 6.2): the discrete profile has no
	# write-combined BAR signal, so no memory type may be device-local and
	# host-visible (flags 1|2 = 3) on the VRAM heap.
	check "discrete: memory types listed, none device-local and host-visible" \
	    no_host_visible_vram "$out/discrete.jsonl"

	# A discrete GPU on a host whose OS layer maps device memory write-combined
	# as Device-nGnRE (the Ampere Altra: libnvrm reports a 256 MiB BAR and
	# os_device_wc_active 1).  The BAR is not host-visible, and what NVK maps
	# is system memory.  Before the fix vkCreateDevice failed here with "the
	# CPU mapping of this memory is a device mapping" (VK_ERROR_MEMORY_MAP_FAILED).
	run_fake altra NVRM_FAKE_HOST=arm64 "$(probe_bin)" \
	    >"$out/altra.jsonl" 2>"$out/altra.err" || :
	check "altra: probe lists one NVK device" \
	    test "$(grep -c '"driverIsMesaNvk":true' "$out/altra.jsonl")" = 1
	check "altra: vkCreateDevice succeeds" \
	    has "$out/altra.jsonl" '"createDevice":"VK_SUCCESS"'
	check "altra: no device-mapping refusal" \
	    lacks "$out/altra.err" "is a device mapping"
	check "altra: memory types listed, none device-local and host-visible" \
	    no_host_visible_vram "$out/altra.jsonl"
	run_fake altra NVRM_FAKE_HOST=arm64 vulkaninfo --summary \
	    >"$out/altra.vulkaninfo" 2>&1 && al_status=0 || al_status=$?
	check "altra: vulkaninfo --summary succeeds" test "$al_status" -eq 0
	# The compute dispatch on this profile ends as it does on discrete (the
	# fake engine faults a launch of any program but its own), so it is
	# not repeated here.

	# UPSTREAM-AGENTS.md is Mesa's AGENTS.md; UPSTREAM-CLAUDE.md and
	# UPSTREAM-GEMINI.md must stay byte-identical copies of it (FORK-NOTES.md).
	# The gate does not scan links, so these must stay regular files.
	check "UPSTREAM-CLAUDE.md and UPSTREAM-GEMINI.md equal UPSTREAM-AGENTS.md" \
	    upstream_copies_match

	if [ "$fail" = 0 ]; then
		printf '%s\n' "test: ok"
	else
		printf '%s\n' "test: FAILED (logs in $out)"
		exit 1
	fi
}

do_clean() {
	refuse_root
	[ -n "$work" ] || die "empty build directory"
	case $work in
	/|"$HOME"|"$top") die "refusing to remove $work" ;;
	esac
	rm -rf "${work:?}"
	printf '%s\n' "clean: removed $work"
}

case $cmd in
preflight) do_preflight "$@" ;;
install-deps) do_install_deps ;;
configure) do_configure ;;
build) do_build ;;
test) do_test ;;
no-nouveau) no_nouveau "$@" ;;
no-host-visible-vram) no_host_visible_vram "$@" ;;
compute-faults-at-engine) compute_faults_at_engine "$@" ;;
no-gallium-nouveau) no_gallium_nouveau "$@" ;;
clean) do_clean ;;
*) die "$USAGE" ;;
esac
