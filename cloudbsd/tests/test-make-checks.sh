#!/bin/sh
#-
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/tests/test-make-checks.sh: exercise make.sh check command exit codes.
set -eu

if [ "$#" -ne 1 ] || [ -z "$1" ]; then
	printf '%s\n' 'usage: test-make-checks.sh DIRECTORY' >&2
	exit 2
fi

fixtures=$1
top=$(CDPATH= cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$fixtures"

printf '%s\n' 'src/foo.o: include/foo.h' >"$fixtures/clean-deps.txt"
printf '%s\n' 'src/libfoo.a: STATIC_LINKER' >"$fixtures/clean-targets.txt"
printf '%s\n' 'src/foo.o: ../src/gallium/drivers/nouveau/nv50/nv50_screen.c' \
    >"$fixtures/gallium-deps.txt"
printf '%s\n' 'src/gallium/winsys/nouveau/drm/libnouveauwinsys.a: STATIC_LINKER' \
    >"$fixtures/gallium-targets.txt"
: >"$fixtures/empty-targets.txt"
printf '%s\n' 'library_path: libvulkan_nvk_nvrm.so' >"$fixtures/clean.txt"
printf '%s\n' 'library_path: libvulkan_NOUVEAU.so' >"$fixtures/uppercase.txt"
types() {
	printf '{"memoryTypes":[%s],"createDevice":"VK_SUCCESS"}\n' "$2" >"$fixtures/$1"
}
types vram-ok.jsonl '{"heap":0,"flags":1},{"heap":1,"flags":6},{"heap":1,"flags":14}'
types vram-flags7.jsonl '{"heap":0,"flags":1},{"heap":0,"flags":7}'
types vram-flags3.jsonl '{"heap":0,"flags":1},{"heap":0,"flags":3}'
types vram-flags15.jsonl '{"heap":0,"flags":1},{"heap":0,"flags":15}'
types sysmem-only.jsonl '{"heap":1,"flags":6}'
types no-types.jsonl ''
printf '%s\n' '{ "memoryTypes": [ {"heap": 0, "flags": 3}, {"heap": 0, "flags": 1} ] }' >"$fixtures/spaced-flags3.jsonl"
printf '%s\n' '{ "memoryTypes": [ {"heap": 0, "flags": 1}, {"heap": 1, "flags": 6} ] }' >"$fixtures/spaced-ok.jsonl"
printf '{\n  "memoryTypes": [\n    {"heap": 0, "flags": 1},\n    {"heap": 0, "flags": 3}\n  ]\n}\n' >"$fixtures/multiline-flags3.jsonl"
printf '%s\n' '{"memoryTypes":[{"heap":0,"flags":1},{"heap":1,"flags":"6"}]}' >"$fixtures/string-flags.jsonl"
printf '%s\n' '{"memoryTypes":[{"heap":0,"flags":1}' >"$fixtures/truncated.jsonl"
printf '%s\n%s\n' '{"memoryTypes":[{"heap":0,"flags":1}]}' '{"memoryTypes":[{"heap":0,"flags":7}]}' >"$fixtures/two-devices-second-bad.jsonl"
printf '%s\n' '{"memory":"other shape"}' >"$fixtures/other-shape.jsonl"
rm -f "$fixtures/missing-deps.txt" "$fixtures/missing.txt"

fail=0
run_case() {
	name=$1
	want=$2
	shift 2
	got=0
	"$@" >/dev/null 2>&1 || got=$?
	if [ "$got" -eq "$want" ]; then
		printf 'ok   %s\n' "$name"
	else
		printf 'FAIL %s (want %s, got %s)\n' "$name" "$want" "$got"
		fail=1
	fi
}

run_case 'no-gallium-nouveau accepts clean deps and targets' 0 \
    sh "$top/cloudbsd/make.sh" no-gallium-nouveau \
    "$fixtures/clean-deps.txt" "$fixtures/clean-targets.txt"
run_case 'no-gallium-nouveau rejects a deps source' 1 \
    sh "$top/cloudbsd/make.sh" no-gallium-nouveau \
    "$fixtures/gallium-deps.txt" "$fixtures/clean-targets.txt"
run_case 'no-gallium-nouveau rejects a target' 1 \
    sh "$top/cloudbsd/make.sh" no-gallium-nouveau \
    "$fixtures/clean-deps.txt" "$fixtures/gallium-targets.txt"
run_case 'no-gallium-nouveau rejects missing deps' 2 \
    sh "$top/cloudbsd/make.sh" no-gallium-nouveau \
    "$fixtures/missing-deps.txt" "$fixtures/clean-targets.txt"
run_case 'no-gallium-nouveau rejects empty targets' 2 \
    sh "$top/cloudbsd/make.sh" no-gallium-nouveau \
    "$fixtures/clean-deps.txt" "$fixtures/empty-targets.txt"
run_case 'no-nouveau accepts a clean file' 0 \
    sh "$top/cloudbsd/make.sh" no-nouveau "$fixtures/clean.txt"
run_case 'no-nouveau rejects NOUVEAU case-insensitively' 1 \
    sh "$top/cloudbsd/make.sh" no-nouveau "$fixtures/uppercase.txt"
run_case 'no-nouveau rejects a missing file' 2 \
    sh "$top/cloudbsd/make.sh" no-nouveau "$fixtures/missing.txt"
run_case 'no-nouveau rejects no argument' 2 \
    sh "$top/cloudbsd/make.sh" no-nouveau
run_case 'no-host-visible-vram accepts VRAM and system types' 0 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/vram-ok.jsonl"
run_case 'no-host-visible-vram rejects a flags 7 type' 1 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/vram-flags7.jsonl"
run_case 'no-host-visible-vram rejects a flags 3 type' 1 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/vram-flags3.jsonl"
run_case 'no-host-visible-vram rejects a flags 15 type' 1 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/vram-flags15.jsonl"
run_case 'no-host-visible-vram rejects a flags 3 type in spaced JSON' 1 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/spaced-flags3.jsonl"
run_case 'no-host-visible-vram accepts spaced JSON without one' 0 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/spaced-ok.jsonl"
run_case 'no-host-visible-vram rejects a flags 3 type in a multiline object' 1 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/multiline-flags3.jsonl"
run_case 'no-host-visible-vram rejects a bad type on the second device line' 1 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/two-devices-second-bad.jsonl"
run_case 'no-host-visible-vram rejects non-integer flags' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/string-flags.jsonl"
run_case 'no-host-visible-vram rejects truncated JSON' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/truncated.jsonl"
run_case 'no-host-visible-vram rejects no argument' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram
run_case 'no-host-visible-vram rejects two arguments' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/vram-ok.jsonl" "$fixtures/vram-ok.jsonl"
if sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/vram-flags3.jsonl" 2>&1 | grep -q 'flags 3) is both DEVICE_LOCAL and HOST_VISIBLE'; then
	printf 'ok   %s\n' 'no-host-visible-vram names the offending type'
else
	printf 'FAIL %s\n' 'no-host-visible-vram names the offending type'
	fail=1
fi
printf '\377\n' >"$fixtures/badutf8.jsonl"
printf '%s\n%s\n' '{"memoryTypes":[{"heap":0,"flags":3}]}' '{"memoryTypes":[{"heap":0,"flags":"1"}]}' >"$fixtures/bad-and-malformed.jsonl"
printf '%s\n%s\n' '{"memoryTypes":[{"flags":1}]}' '{"memoryTypes":[{"flags":6}]}' >"$fixtures/second-device-no-vram.jsonl"
mkdir -p "$fixtures/a-directory"
run_case 'no-host-visible-vram rejects a non-UTF-8 file' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/badutf8.jsonl"
run_case 'no-host-visible-vram rejects a directory' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/a-directory"
run_case 'no-host-visible-vram reports a violation over a malformed entry' 1 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/bad-and-malformed.jsonl"
run_case 'no-host-visible-vram needs a VRAM type on every device' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/second-device-no-vram.jsonl"
run_case 'no-host-visible-vram rejects a list with no VRAM type' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/sysmem-only.jsonl"
run_case 'no-host-visible-vram rejects an empty list' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/no-types.jsonl"
run_case 'no-host-visible-vram rejects another JSON shape' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/other-shape.jsonl"
run_case 'no-host-visible-vram rejects a missing file' 2 \
    sh "$top/cloudbsd/make.sh" no-host-visible-vram "$fixtures/missing.jsonl"

# compute_faults_at_engine, driven through make.sh: fixtures of the probe output
good='{"step":"vkCreateDevice","result":"VK_SUCCESS"}
{"step":"vkCreateShaderModule","result":"VK_SUCCESS"}
{"step":"vkCreateComputePipelines","result":"VK_SUCCESS"}
{"step":"vkAllocateCommandBuffers","result":"VK_SUCCESS"}
{"step":"vkEndCommandBuffer","result":"VK_SUCCESS"}
{"step":"vkCreateFence","result":"VK_SUCCESS"}'
fault='{"step":"vkQueueSubmit","result":"VK_ERROR_DEVICE_LOST"}'
verdict='{"verdict":"a step failed: vkQueueSubmit","ok":false}'
printf '%s\n%s\n%s\n' "$good" "$fault" "$verdict" >"$fixtures/cf-ok.jsonl"
printf '%s\n%s\n%s\n%s\n' "$good" '{"step":"vkQueueSubmit","result":"VK_SUCCESS"}' "$fault" "$verdict" >"$fixtures/cf-two-submits.jsonl"
printf '%s\n%s\n%s\n' "$good" '{"step":"vkQueueSubmit","result":"VK_SUCCESS"}' '{"verdict":"dispatch completed","ok":true}' >"$fixtures/cf-success.jsonl"
printf '%s\n%s\n%s\n' '{"step":"vkCreateFence","result":"VK_SUCCESS"}
{"step":"vkCreateDevice","result":"VK_SUCCESS"}' "$fault" "$verdict" >"$fixtures/cf-short.jsonl"
printf '%s\n' 'MESA: error: nvk-nvrm: GPFIFO submit: the channel is dead (channel_lost): the channel is dead (error notifier 13): destroy it' >"$fixtures/cf-ok.err"
printf '%s\n' 'nothing' >"$fixtures/cf-none.err"
cf() { sh "$top/cloudbsd/make.sh" compute-faults-at-engine "$@"; }
run_case 'compute-faults-at-engine accepts the fake engine fault' 0 \
    cf 1 "$fixtures/cf-ok.jsonl" "$fixtures/cf-ok.err"
run_case 'compute-faults-at-engine rejects exit status 0' 1 \
    cf 0 "$fixtures/cf-ok.jsonl" "$fixtures/cf-ok.err"
run_case 'compute-faults-at-engine rejects a success then a fault' 1 \
    cf 1 "$fixtures/cf-two-submits.jsonl" "$fixtures/cf-ok.err"
run_case 'compute-faults-at-engine rejects a completed dispatch' 1 \
    cf 1 "$fixtures/cf-success.jsonl" "$fixtures/cf-ok.err"
run_case 'compute-faults-at-engine rejects missing steps' 1 \
    cf 1 "$fixtures/cf-short.jsonl" "$fixtures/cf-ok.err"
run_case 'compute-faults-at-engine rejects a log without the dead channel' 1 \
    cf 1 "$fixtures/cf-ok.jsonl" "$fixtures/cf-none.err"

if [ "$fail" -eq 0 ]; then
	printf '%s\n' 'test-make-checks: ok'
else
	printf '%s\n' 'test-make-checks: FAILED'
	exit 1
fi
