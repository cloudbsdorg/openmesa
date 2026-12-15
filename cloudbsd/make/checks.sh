#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/checks.sh: the checks the test step runs and their helpers.
# Sourced by cloudbsd/make.sh; not run by itself.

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

# draw_faults_at_engine STATUS JSONL ERRLOG: the draw test's outcome on the
# fake backend (the fake engine runs one program of its own and faults any
# other, error notifier 13).  Required: exit status 1; the device, the two
# shader modules, the pipeline layout and the fence made; for each of the six
# runs (renderpass and dynamic, each of triangle, quad and depth) a
# vkCreateGraphicsPipelines and a vkEndCommandBuffer that are VK_SUCCESS, all
# before the first submit; every step before the submit VK_SUCCESS; exactly one
# vkQueueSubmit, the last step, of the first run, VK_ERROR_DEVICE_LOST; a
# verdict naming that submit with ok false; and the driver log names the dead
# channel and the error notifier 13.  What fails is said on stderr.
draw_faults_at_engine() {
	if [ "$#" -ne 3 ]; then
		printf 'draw-faults-at-engine: usage: make.sh draw-faults-at-engine STATUS JSONL ERRLOG\n' >&2
		return 2
	fi
	python3 -I - "$@" <<'PYEOF'
import json, sys

try:
    status = int(sys.argv[1])
except ValueError:
    print("draw-faults-at-engine: STATUS must be an integer", file=sys.stderr)
    sys.exit(2)
jsonl, errlog = sys.argv[2], sys.argv[3]

def no(msg):
    print("draw test: " + msg, file=sys.stderr)
    sys.exit(1)

if status != 1:
    no("exit status %d, want 1" % status)
try:
    objs = [json.loads(l) for l in open(jsonl, encoding="utf-8") if l.strip()]
    log = open(errlog, encoding="utf-8", errors="replace").read()
except (OSError, ValueError) as e:
    no("cannot read the output: %s" % e)
steps = [o for o in objs if "step" in o]
if not steps:
    no("no step in the output")
for need in ["vkCreateDevice", "vkCreateShaderModule vertex",
             "vkCreateShaderModule fragment", "vkCreatePipelineLayout",
             "vkCreateFence"]:
    if not any(o["step"] == need and o.get("run") == "" for o in steps):
        no("step %s missing" % need)
runs = ["%s/%s" % (p, c) for p in ("renderpass", "dynamic")
        for c in ("triangle", "quad", "depth")]
if steps[-1]["step"] != "vkQueueSubmit" or \
        [o["step"] for o in steps].count("vkQueueSubmit") != 1:
    no("want exactly one vkQueueSubmit, as the last step")
for r in runs:
    for need in ["vkCreateGraphicsPipelines", "vkEndCommandBuffer"]:
        if not any(o["step"] == need and o.get("run") == r for o in steps):
            no("run %s: step %s missing" % (r, need))
for o in steps[:-1]:
    if o.get("result") != "VK_SUCCESS":
        no("step %s (run %s) did not succeed: %s" % (o["step"], o.get("run"), o.get("result")))
last = steps[-1]
if last.get("result") != "VK_ERROR_DEVICE_LOST":
    no("vkQueueSubmit result is %s, want VK_ERROR_DEVICE_LOST" % last.get("result"))
if last.get("run") != runs[0]:
    no("the first submit is of run %s, want %s" % (last.get("run"), runs[0]))
v = [o for o in objs if "verdict" in o]
if len(v) != 1 or v[0].get("verdict") != "a step failed: %s vkQueueSubmit" % runs[0] or v[0].get("ok") is not False:
    no("verdict is not a failed vkQueueSubmit of %s: %s" % (runs[0], v))
if "the channel is dead (error notifier 13)" not in log:
    no("the driver log does not name the dead channel and error notifier 13")
PYEOF
}

# draw_usage_refused OUTDIR ARG...: the draw test, run with these arguments,
# is refused: exit status 4, the usage on stderr, nothing on stdout.
draw_usage_refused() {
	du_out=$1
	shift
	run_fake discrete "$(draw_bin)" "$@" >"$du_out/usage.draw.out" \
	    2>"$du_out/usage.draw.err" && du_status=0 || du_status=$?
	[ "$du_status" -eq 4 ] && [ ! -s "$du_out/usage.draw.out" ] &&
	    grep -q '^usage: nvk-nvrm-draw ' "$du_out/usage.draw.err"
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
