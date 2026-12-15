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

assert_has() {
	name=$1
	file=$2
	text=$3
	if grep -qF -- "$text" "$file"; then
		printf 'ok   %s\n' "$name"
	else
		printf 'FAIL %s: %s does not hold %s\n' "$name" "$file" "$text"
		fail=1
	fi
}

assert_lacks() {
	name=$1
	file=$2
	text=$3
	if grep -qF -- "$text" "$file"; then
		printf 'FAIL %s: %s holds %s\n' "$name" "$file" "$text"
		fail=1
	else
		printf 'ok   %s\n' "$name"
	fi
}

assert_count() {
	name=$1
	file=$2
	want=$3
	got=$(grep -c '^meson' "$file" || true)
	if [ "$got" -eq "$want" ]; then
		printf 'ok   %s\n' "$name"
	else
		printf 'FAIL %s (want %s calls, got %s)\n' "$name" "$want" "$got"
		fail=1
	fi
}

assert_exists() {
	name=$1
	path=$2
	if [ -e "$path" ]; then
		printf 'ok   %s\n' "$name"
	else
		printf 'FAIL %s: %s is missing\n' "$name" "$path"
		fail=1
	fi
}

assert_absent() {
	name=$1
	path=$2
	if [ -e "$path" ]; then
		printf 'FAIL %s: %s exists\n' "$name" "$path"
		fail=1
	else
		printf 'ok   %s\n' "$name"
	fi
}

assert_no_long_line() {
	name=$1
	file=$2
	width=$3
	long=$(awk -v w="$width" 'length > w { print; exit }' "$file")
	if [ -z "$long" ]; then
		printf 'ok   %s\n' "$name"
	else
		printf 'FAIL %s: %s holds a line of more than %s columns: %s\n' \
		    "$name" "$file" "$width" "$long"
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

# draw_faults_at_engine, driven through make.sh: fixtures of the draw test's
# output (six runs; the first submit faults)
ds() { printf '{"schema":"nvk-nvrm-draw/1","run":"%s","step":"%s","result":"%s","code":0,"reason":""}\n' "$1" "$2" "$3"; }
draw_head() {
	for st in vkCreateDevice "vkCreateShaderModule vertex" "vkCreateShaderModule fragment" \
	    vkCreatePipelineLayout vkCreateFence; do
		ds '' "$st" VK_SUCCESS
	done
	for r in renderpass/triangle renderpass/quad renderpass/depth dynamic/triangle dynamic/quad dynamic/depth; do
		ds "$r" vkCreateGraphicsPipelines VK_SUCCESS
	done
	for r in renderpass/triangle renderpass/quad renderpass/depth dynamic/triangle dynamic/quad dynamic/depth; do
		ds "$r" vkEndCommandBuffer VK_SUCCESS
	done
}
dfault='{"schema":"nvk-nvrm-draw/1","run":"renderpass/triangle","step":"vkQueueSubmit","result":"VK_ERROR_DEVICE_LOST","code":-4,"reason":"x"}'
dverdict='{"schema":"nvk-nvrm-draw/1","verdict":"a step failed: renderpass/triangle vkQueueSubmit","ok":false}'
{ draw_head; printf '%s\n%s\n' "$dfault" "$dverdict"; } >"$fixtures/df-ok.jsonl"
{ draw_head | grep -v '"run":"dynamic/depth","step":"vkCreateGraphicsPipelines"'; printf '%s\n%s\n' "$dfault" "$dverdict"; } >"$fixtures/df-no-pipeline.jsonl"
{ draw_head | grep -v '"run":"dynamic/quad","step":"vkEndCommandBuffer"'; printf '%s\n%s\n' "$dfault" "$dverdict"; } >"$fixtures/df-no-end.jsonl"
{ draw_head; ds renderpass/triangle vkQueueSubmit VK_SUCCESS; printf '%s\n%s\n' "$dfault" "$dverdict"; } >"$fixtures/df-two-submits.jsonl"
{ draw_head; ds renderpass/triangle vkQueueSubmit VK_SUCCESS; printf '%s\n' '{"schema":"nvk-nvrm-draw/1","verdict":"draws completed","ok":true}'; } >"$fixtures/df-success.jsonl"
{ draw_head | sed 's/"run":"renderpass\/quad","step":"vkCreateGraphicsPipelines","result":"VK_SUCCESS"/"run":"renderpass\/quad","step":"vkCreateGraphicsPipelines","result":"VK_ERROR_UNKNOWN"/'; printf '%s\n%s\n' "$dfault" "$dverdict"; } >"$fixtures/df-failed-pipeline.jsonl"
{ draw_head; printf '%s\n%s\n' "$(printf '%s' "$dfault" | sed 's/renderpass\/triangle/dynamic\/quad/')" "$dverdict"; } >"$fixtures/df-other-run.jsonl"
{ draw_head; printf '%s\n' "$dfault"; } >"$fixtures/df-no-verdict.jsonl"
df() { sh "$top/cloudbsd/make.sh" draw-faults-at-engine "$@"; }
run_case 'draw-faults-at-engine accepts the fake engine fault' 0 \
    df 1 "$fixtures/df-ok.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects exit status 0' 1 \
    df 0 "$fixtures/df-ok.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a missing pipeline' 1 \
    df 1 "$fixtures/df-no-pipeline.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a missing command buffer' 1 \
    df 1 "$fixtures/df-no-end.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects two submits' 1 \
    df 1 "$fixtures/df-two-submits.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a completed draw' 1 \
    df 1 "$fixtures/df-success.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a pipeline that failed' 1 \
    df 1 "$fixtures/df-failed-pipeline.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a submit of another run' 1 \
    df 1 "$fixtures/df-other-run.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a missing verdict' 1 \
    df 1 "$fixtures/df-no-verdict.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a log without the dead channel' 1 \
    df 1 "$fixtures/df-ok.jsonl" "$fixtures/cf-none.err"
run_case 'draw-faults-at-engine rejects a missing file' 1 \
    df 1 "$fixtures/df-missing.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects a status that is no number' 2 \
    df x "$fixtures/df-ok.jsonl" "$fixtures/cf-ok.err"
run_case 'draw-faults-at-engine rejects wrong arguments' 2 \
    df 1 "$fixtures/df-ok.jsonl"

# spv2h.sh, the draw test's SPIR-V to C words
spv=$top/cloudbsd/tests/draw/spv2h.sh
printf '\003\002\043\007\000\003\001\000' >"$fixtures/words.spv"
: >"$fixtures/empty.spv"
run_case 'spv2h makes the words of a SPIR-V file' 0 \
    sh "$spv" some_words "$fixtures/words.spv"
sh "$spv" some_words "$fixtures/words.spv" >"$fixtures/words.out" 2>&1 || :
assert_has 'spv2h prints the words in file order' "$fixtures/words.out" '0x07230203, 0x00010300'
assert_has 'spv2h names the array' "$fixtures/words.out" 'static const uint32_t some_words[] = {'
run_case 'spv2h rejects a name that is no C identifier' 2 \
    sh "$spv" 'a b' "$fixtures/words.spv"
run_case 'spv2h rejects an empty name' 2 sh "$spv" '' "$fixtures/words.spv"
run_case 'spv2h rejects an empty file' 2 sh "$spv" some_words "$fixtures/empty.spv"
run_case 'spv2h rejects a missing file' 2 sh "$spv" some_words "$fixtures/none.spv"
run_case 'spv2h rejects no arguments' 2 sh "$spv"

# CloudBSD fork: the build picks the LLVM that was asked for, and the
# pkg-config directory of that LLVM.  A fake llvm-config and a fake meson
# stand in for the real ones: nothing is built here.

fake_bin=$fixtures/bin
mkdir -p "$fake_bin"

# A fake llvm-config: it names the prefix of the installation it is in.
make_llvm_config() {
	path=$1
	prefix=$2
	cat >"$path" <<EOF
#!/bin/sh
case "\${1:-}" in
--prefix) printf '%s\n' '$prefix' ;;
--libdir) printf '%s\n' '$prefix/lib' ;;
--version) printf '%s\n' '19.1.7' ;;
*) exit 1 ;;
esac
EOF
	chmod +x "$path"
}

# A fake meson: it writes down how it was called and what the environment
# held, and it leaves a build tree behind.
cat >"$fake_bin/meson" <<'EOF'
#!/bin/sh
{
	printf 'meson'
	for arg in "$@"; do
		printf ' %s' "$arg"
	done
	printf '\n'
	printf 'PKG_CONFIG_PATH=%s\n' "${PKG_CONFIG_PATH:-}"
} >>"${MK_MESON_LOG:?}"
if [ -n "${MK_WORK:-}" ]; then
	mkdir -p "$MK_WORK/mesa"
	: >"$MK_WORK/mesa/build.ninja"
fi
exit 0
EOF
chmod +x "$fake_bin/meson"

# The .pc files that the build needs from the selected installation.  The
# build looks for them in the directory of the chosen llvm-config alone, so
# that the package of another installation is never used.
make_pkgconfig() {
	dir=$1
	mkdir -p "$dir"
	for pkg in LLVMSPIRVLib libclc; do
		cat >"$dir/$pkg.pc" <<EOF
prefix=$dir
libdir=$dir
includedir=$dir

Name: $pkg
Description: the $pkg of the test
Version: 19.1.7
Libs: -L$dir -l$pkg
Cflags: -I$dir
EOF
	done
}

prefix_a=$fixtures/llvm-a
prefix_b=$fixtures/llvm-b
mkdir -p "$prefix_a/libdata/pkgconfig" "$prefix_b/libdata/pkgconfig"
make_pkgconfig "$prefix_a/libdata/pkgconfig"
make_pkgconfig "$prefix_b/libdata/pkgconfig"
make_llvm_config "$fixtures/llvm-config-a" "$prefix_a"
make_llvm_config "$fixtures/llvm-config-b" "$prefix_b"

# A llvm-config of another LLVM: the build needs LLVM 19.
cat >"$fixtures/llvm-config-c" <<'EOF'
#!/bin/sh
case "${1:-}" in
--prefix) printf '%s\n' '/nonexistent/llvm-c' ;;
--libdir) printf '%s\n' '/nonexistent/llvm-c/lib' ;;
--version) printf '%s\n' '23.1.0' ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-c"

work=$fixtures/work
log=$fixtures/meson.log
rm -rf "$work"
mkdir -p "$work"

configure_tree() {
	llvm=$1
	: >"$log"
	env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
	    LLVM_CONFIG="$llvm" sh "$top/cloudbsd/make.sh" configure-tree || true
}

configure_tree "$fixtures/llvm-config-a"
assert_count 'the first build sets the tree up once' "$log" 1
assert_has 'the pkg-config directory of the llvm-config is in the environment of meson' \
    "$log" "PKG_CONFIG_PATH=$prefix_a/libdata/pkgconfig"
assert_has 'the native file names the llvm-config' "$work/native-llvm.ini" \
    "llvm-config = '$fixtures/llvm-config-a'"

# The native file is written under a name of its own and renamed into place:
# no file with a predictable name is left behind.
leftovers=$(find "$work" -maxdepth 1 -name 'native-llvm.ini.*' 2>/dev/null | head -1)
if [ -z "$leftovers" ]; then
	printf 'ok   %s\n' 'the native file leaves no temporary file behind'
else
	printf 'FAIL %s: %s holds %s\n' \
	    'the native file leaves no temporary file behind' "$work" "$leftovers"
	fail=1
fi

configure_tree "$fixtures/llvm-config-a"
assert_count 'a tree that was set up with the same llvm-config is left alone' \
    "$log" 0

configure_tree "$fixtures/llvm-config-b"
assert_count 'a tree that was set up with another llvm-config is set up again' \
    "$log" 1
assert_has 'the tree is reconfigured with the native file' "$log" '--reconfigure'
assert_has 'the native file names the new llvm-config' \
    "$work/native-llvm.ini" "llvm-config = '$fixtures/llvm-config-b'"

# A llvm-config that is not the path of an executable file is refused.
run_case 'make.sh refuses a llvm-config that is not a path' 1 \
    env LLVM_CONFIG=llvm-config sh "$top/cloudbsd/make.sh" configure-tree
run_case 'make.sh refuses a llvm-config that is not a file' 1 \
    env LLVM_CONFIG=/nonexistent/llvm-config \
    sh "$top/cloudbsd/make.sh" configure-tree
run_case 'make.sh refuses a llvm-config that is not LLVM 19' 1 \
    env LLVM_CONFIG="$fixtures/llvm-config-c" \
    sh "$top/cloudbsd/make.sh" configure-tree

# The value of LLVM_CONFIG is data and never shell source: a value that
# holds a shell word must not run anything.
sentinel=$fixtures/injected
rm -f "$sentinel"
injection='"; touch '"$sentinel"'; #'
out=$fixtures/injection.out
mkdir -p "$fixtures/no-libnvrm"
(cd "$top" && make build NVRM_SRC="$fixtures/no-libnvrm" WORK="$work" \
    LLVM_CONFIG="$injection") >"$out" 2>&1 || true
assert_absent 'a LLVM_CONFIG that holds a shell word runs nothing' "$sentinel"
assert_has 'make.sh refuses a LLVM_CONFIG that holds a shell word' "$out" \
    'LLVM_CONFIG is not an absolute path'
assert_has 'make.sh names the value it refused' "$out" "$injection"

# CloudBSD fork: the commands that do not use LLVM must run without it.
# The target that installs LLVM 19 cannot be blocked by the check of
# LLVM 19, and the user must be able to read the usage and to clean the
# build directory on a host that has no LLVM at all.

missing_llvm=/nonexistent/llvm-config

out=$fixtures/no-llvm-usage.out
env LLVM_CONFIG="$missing_llvm" sh "$top/cloudbsd/make.sh" >"$out" 2>&1 || true
assert_has 'the usage does not need an llvm-config' "$out" 'usage: make.sh'
assert_lacks 'the usage does not check the llvm-config' "$out" 'LLVM_CONFIG'

out=$fixtures/no-llvm-install-deps.out
env LLVM_CONFIG="$missing_llvm" sh "$top/cloudbsd/make.sh" install-deps \
    </dev/null >"$out" 2>&1 || true
assert_has 'install-deps does not need an llvm-config' "$out" \
    'install-deps: pkg install'
assert_lacks 'install-deps does not check the llvm-config' "$out" 'LLVM_CONFIG'

out=$fixtures/no-llvm-preflight.out
env LLVM_CONFIG="$missing_llvm" sh "$top/cloudbsd/make.sh" preflight \
    </dev/null >"$out" 2>&1 || true
assert_has 'preflight does not need an llvm-config' "$out" 'preflight:'
assert_lacks 'preflight does not check the llvm-config' "$out" 'LLVM_CONFIG'

clean_work=$fixtures/clean-work
rm -rf "$clean_work"
mkdir -p "$clean_work"
out=$fixtures/no-llvm-clean.out
env LLVM_CONFIG="$missing_llvm" MK_WORK="$clean_work" \
    sh "$top/cloudbsd/make.sh" clean >"$out" 2>&1 || true
assert_has 'clean does not need an llvm-config' "$out" "clean: removed $clean_work"
assert_lacks 'clean does not check the llvm-config' "$out" 'LLVM_CONFIG'

# The commands that build Mesa still need the LLVM they were told to use.
run_case 'configure-tree refuses a missing llvm-config' 1 \
    env LLVM_CONFIG="$missing_llvm" sh "$top/cloudbsd/make.sh" configure-tree
run_case 'build refuses a missing llvm-config' 1 \
    env LLVM_CONFIG="$missing_llvm" MK_WORK="$work" \
    sh "$top/cloudbsd/make.sh" build

# CloudBSD fork: the pkg-config directory of the selected llvm-config must
# exist.  When it does not, the build fails instead of using the
# pkg-config path of the caller, which may belong to another LLVM.
mkdir -p "$fixtures/llvm-nopkg"
cat >"$fixtures/llvm-config-nopkg" <<EOF
#!/bin/sh
case "\${1:-}" in
--prefix) printf '%s\n' '$fixtures/llvm-nopkg' ;;
--libdir) printf '%s\n' '$fixtures/llvm-nopkg/lib' ;;
--version) printf '%s\n' '19.1.7' ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-nopkg"

: >"$log"
out=$fixtures/no-pkgconfig.out
env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG="$fixtures/llvm-config-nopkg" \
    PKG_CONFIG_PATH="$prefix_b/libdata/pkgconfig" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_count 'no meson runs without a pkg-config directory' "$log" 0
assert_has 'the refusal names the llvm-config' "$out" \
    "$fixtures/llvm-config-nopkg"
assert_has 'the refusal names the directory that was tried' "$out" \
    "$fixtures/llvm-nopkg/libdata/pkgconfig"

# CloudBSD fork: a directory that exists but holds none of the packages
# that the build needs is not enough.  The package of the caller must not
# be used: the build would then mix two LLVM installations.
mkdir -p "$fixtures/llvm-emptypkg/libdata/pkgconfig"
cat >"$fixtures/llvm-config-emptypkg" <<EOF
#!/bin/sh
case "\${1:-}" in
--prefix) printf '%s\n' '$fixtures/llvm-emptypkg' ;;
--libdir) printf '%s\n' '$fixtures/llvm-emptypkg/lib' ;;
--version) printf '%s\n' '19.1.7' ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-emptypkg"

mkdir -p "$fixtures/caller-pkgconfig"
cp "$prefix_a/libdata/pkgconfig/LLVMSPIRVLib.pc" \
    "$fixtures/caller-pkgconfig/LLVMSPIRVLib.pc"

: >"$log"
out=$fixtures/empty-pkgconfig.out
env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG="$fixtures/llvm-config-emptypkg" \
    PKG_CONFIG_PATH="$fixtures/caller-pkgconfig" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_count 'no meson runs when the selected directory holds no package' \
    "$log" 0
assert_has 'the refusal names the package that is missing' "$out" \
    'LLVMSPIRVLib.pc'
assert_has 'the refusal names the directory of the selected llvm-config' \
    "$out" "$fixtures/llvm-emptypkg/libdata/pkgconfig"

# CloudBSD fork: the llvm-config is asked once for its installation.  A
# llvm-config that answers with another prefix the second time it is asked
# must not make the check and the message of the failure disagree: the
# message names the candidate that was checked.
cat >"$fixtures/llvm-config-switching" <<EOF
#!/bin/sh
case "\${1:-}" in
--prefix)
	counter="$work/switching.prefix.count"
	n=\$(cat "\$counter" 2>/dev/null || echo 0)
	n=\$((n + 1))
	printf '%s\n' "\$n" >"\$counter"
	if [ "\$n" -le 1 ]; then
		printf '%s\n' '$fixtures/llvm-switch-a'
	else
		printf '%s\n' '$fixtures/llvm-switch-b'
	fi
	;;
--libdir) printf '%s\n' '$fixtures/llvm-switch-b/lib' ;;
--version) printf '%s\n' '19.1.7' ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-switching"

: >"$log"
out=$fixtures/switching.out
env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG="$fixtures/llvm-config-switching" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_count 'no meson runs without a pkg-config directory' "$log" 0
assert_has 'the refusal names the candidate that was checked' "$out" \
    "$fixtures/llvm-switch-a/libdata/pkgconfig"
assert_lacks 'the refusal does not name another candidate' "$out" \
    "$fixtures/llvm-switch-b/libdata/pkgconfig"

# CloudBSD fork: a llvm-config that cannot say where its installation is
# is named as such, and the list of what was tried is never empty.
cat >"$fixtures/llvm-config-noprefix" <<'EOF'
#!/bin/sh
case "${1:-}" in
--version) printf '%s\n' '19.1.7' ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-noprefix"

out=$fixtures/noprefix.out
env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG="$fixtures/llvm-config-noprefix" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_has 'the refusal says what was asked and what came back' "$out" \
    '--prefix => nothing came back'
assert_has 'the refusal says what was asked and what came back' "$out" \
    '--libdir => nothing came back'

# CloudBSD fork: a variable that is set but empty is a mistake of the
# user, and it is named as one.  It must not fall back to the other
# variable or to the default.
out=$fixtures/empty-llvm-config.out
env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG='' MK_LLVM_CONFIG="$fixtures/llvm-config-a" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_has 'an empty LLVM_CONFIG is refused' "$out" \
    'LLVM_CONFIG is set but empty'
assert_lacks 'an empty LLVM_CONFIG does not fall back to MK_LLVM_CONFIG' \
    "$out" 'MK_LLVM_CONFIG'
run_case 'make.sh refuses an empty LLVM_CONFIG' 1 \
    env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG='' MK_LLVM_CONFIG="$fixtures/llvm-config-a" \
    sh "$top/cloudbsd/make.sh" configure-tree

# CloudBSD fork: every error of the llvm-config says what to do next.
: >"$fixtures/llvm-config-not-executable"
out=$fixtures/not-executable.out
env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG="$fixtures/llvm-config-not-executable" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_has 'the refusal says what to do about a file that is not executable' \
    "$out" 'choose an executable llvm-config'

cp "$fixtures/llvm-config-a" "$fixtures/llvm-config\"quoted"
chmod +x "$fixtures/llvm-config\"quoted"
out=$fixtures/quoted.out
env PATH="$fake_bin:$PATH" MK_WORK="$work" MK_MESON_LOG="$log" \
    LLVM_CONFIG="$fixtures/llvm-config\"quoted" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_has 'the refusal says what to do about a path that holds a quote' \
    "$out" 'without quote characters'

# CloudBSD fork: only a version of LLVM 19 is accepted.  An llvm-config
# that fails, that says nothing, or that says something that is not a
# version, is refused.
cat >"$fixtures/llvm-config-failversion" <<'EOF'
#!/bin/sh
case "${1:-}" in
--prefix) printf '%s\n' '/nonexistent/llvm-failversion' ;;
--libdir) printf '%s\n' '/nonexistent/llvm-failversion/lib' ;;
--version) exit 1 ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-failversion"

cat >"$fixtures/llvm-config-emptyversion" <<'EOF'
#!/bin/sh
case "${1:-}" in
--prefix) printf '%s\n' '/nonexistent/llvm-emptyversion' ;;
--libdir) printf '%s\n' '/nonexistent/llvm-emptyversion/lib' ;;
--version) printf '%s' '' ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-emptyversion"

cat >"$fixtures/llvm-config-junkversion" <<'EOF'
#!/bin/sh
case "${1:-}" in
--prefix) printf '%s\n' '/nonexistent/llvm-junkversion' ;;
--libdir) printf '%s\n' '/nonexistent/llvm-junkversion/lib' ;;
--version) printf '%s\n' '19junk' ;;
*) exit 1 ;;
esac
EOF
chmod +x "$fixtures/llvm-config-junkversion"

run_case 'make.sh refuses a llvm-config whose version fails' 1 \
    env LLVM_CONFIG="$fixtures/llvm-config-failversion" \
    sh "$top/cloudbsd/make.sh" configure-tree
run_case 'make.sh refuses a llvm-config whose version is empty' 1 \
    env LLVM_CONFIG="$fixtures/llvm-config-emptyversion" \
    sh "$top/cloudbsd/make.sh" configure-tree
run_case 'make.sh refuses a llvm-config that reports 19junk' 1 \
    env LLVM_CONFIG="$fixtures/llvm-config-junkversion" \
    sh "$top/cloudbsd/make.sh" configure-tree

out=$fixtures/junkversion.out
env LLVM_CONFIG="$fixtures/llvm-config-junkversion" \
    sh "$top/cloudbsd/make.sh" configure-tree >"$out" 2>&1 || true
assert_has 'the refusal names the version it refused' "$out" '19junk'

# CloudBSD fork: the value of LLVM_CONFIG is data.  Make must not expand
# it as make syntax, and the value must reach make.sh as it was written.
sentinel=$fixtures/make-expansion-sentinel
for mk in make gmake; do
	command -v "$mk" >/dev/null 2>&1 || continue

	# The value in the environment: it reaches make.sh as it was written.
	rm -f "$sentinel"
	out=$fixtures/make-expansion-$mk.out
	(cd "$top" && LLVM_CONFIG='$$(shell touch '"$sentinel"')' \
	    "$mk" build NVRM_SRC="$fixtures/no-libnvrm" WORK="$work") \
	    >"$out" 2>&1 || true
	assert_absent "the value of LLVM_CONFIG is not run by $mk" "$sentinel"
	assert_has "the value of LLVM_CONFIG reaches make.sh as it was written by $mk" \
	    "$out" '$$(shell touch'

	# The value as a variable of make: make expands it by itself, but it
	# is never run.
	rm -f "$sentinel"
	out=$fixtures/make-expansion-variable-$mk.out
	(cd "$top" && "$mk" build NVRM_SRC="$fixtures/no-libnvrm" WORK="$work" \
	    LLVM_CONFIG='$$(shell touch '"$sentinel"')') >"$out" 2>&1 || true
	assert_absent "the value of LLVM_CONFIG is not run as make syntax by $mk" \
	    "$sentinel"

	# The value as a variable of make reaches make.sh: make.sh names the
	# llvm-config it chose, and the name is the path that was given.
	cmdline_llvm=$fixtures/llvm-config-cmdline-$mk
	make_llvm_config "$cmdline_llvm" "$fixtures/llvm-cmdline-$mk"
	out=$fixtures/make-command-line-$mk.out
	(cd "$top" && "$mk" build NVRM_SRC="$fixtures/no-libnvrm" WORK="$work" \
	    LLVM_CONFIG="$cmdline_llvm") >"$out" 2>&1 || true
	assert_has "the value of LLVM_CONFIG on the command line reaches make.sh by $mk" \
	    "$out" "$cmdline_llvm"
done

# CloudBSD fork: the diagnostic names the variable the user set, and the
# usage names every command on a line of its own.
out=$fixtures/mk-llvm-config-name.out
# (LLVM_CONFIG is unset: settings.sh exports one under make test, and a set
# LLVM_CONFIG wins over MK_LLVM_CONFIG, so the case would not see its own.)
env -u LLVM_CONFIG MK_LLVM_CONFIG=relative sh "$top/cloudbsd/make.sh" configure-tree \
    >"$out" 2>&1 || true
assert_has 'the refusal names the variable the user set' "$out" \
    'make.sh: MK_LLVM_CONFIG is not an absolute path'
assert_lacks 'the refusal does not name the other variable' "$out" \
    'make.sh: LLVM_CONFIG is not an absolute path'

out=$fixtures/usage.out
sh "$top/cloudbsd/make.sh" >"$out" 2>&1 || true
assert_has 'the usage names configure-tree' "$out" 'configure-tree'
assert_no_long_line 'no line of the usage is wider than 80 columns' "$out" 80

assert_has 'the README names configure-tree' "$top/cloudbsd/README.md" \
    'configure-tree'

# The fake backend's profiles are test data that libnvrm links only when its
# build is given NVRM_FAKE_FIXTURES (the installed library carries none).
# build finds the fixtures in the libnvrm checkout or refuses naming the
# file; test refuses a libnvrm that carries no fake profile.
nvrm=$fixtures/fake-nvrm
mkdir -p "$nvrm/tests/libnvrm/fixtures"
: >"$nvrm/tests/libnvrm/fixtures/nvrm_fake_profiles.c"
out=$fixtures/fake-fixtures.out
MK_NVRM_SRC=$nvrm sh "$top/cloudbsd/make.sh" fake-fixtures >"$out" 2>&1 \
    && got=0 || got=$?
if [ "$got" -eq 0 ]; then
	printf 'ok   %s\n' 'fake-fixtures finds the fixtures of a libnvrm checkout'
else
	printf 'FAIL %s (got %s)\n' 'fake-fixtures finds the fixtures of a libnvrm checkout' "$got"
	fail=1
fi
assert_has 'fake-fixtures prints the fixtures file' "$out" \
    "$nvrm/tests/libnvrm/fixtures/nvrm_fake_profiles.c"
out=$fixtures/fake-fixtures-missing.out
MK_NVRM_SRC=$fixtures/no-libnvrm sh "$top/cloudbsd/make.sh" fake-fixtures \
    >"$out" 2>&1 && got=0 || got=$?
if [ "$got" -eq 1 ]; then
	printf 'ok   %s\n' 'fake-fixtures refuses a checkout without them'
else
	printf 'FAIL %s (got %s)\n' 'fake-fixtures refuses a checkout without them' "$got"
	fail=1
fi
assert_has 'the refusal names the missing file and NVRM_SRC' "$out" \
    "no fake profile fixtures at $fixtures/no-libnvrm/tests/libnvrm/fixtures/nvrm_fake_profiles.c (set NVRM_SRC)"

printf 'x\0discrete\0unified\0altra\0untabled\0sparse\0y' >"$fixtures/libnvrm-with-profiles.so"
printf 'x\0empty\0y' >"$fixtures/libnvrm-no-profiles.so"
run_case 'libnvrm-fake-profiles accepts a library that carries the profiles' 0 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-with-profiles.so"
run_case 'libnvrm-fake-profiles rejects a library with no fake profile' 1 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-no-profiles.so"
run_case 'libnvrm-fake-profiles rejects a missing library' 2 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/missing.so"
printf 'x\0discrete\0y' >"$fixtures/libnvrm-discrete-only.so"
printf 'x\0unified\0y' >"$fixtures/libnvrm-unified-only.so"
printf 'discrete GPU, unified memory\0' >"$fixtures/libnvrm-decoy.so"
run_case 'libnvrm-fake-profiles rejects a library whose text only says discrete and unified' 1 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-decoy.so"
run_case 'libnvrm-fake-profiles refuses no argument' 2 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles
run_case 'libnvrm-fake-profiles refuses two arguments' 2 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-with-profiles.so" \
    "$fixtures/libnvrm-with-profiles.so"
sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-discrete-only.so" \
    >"$fixtures/libnvrm-discrete-only.out" 2>&1 || true
assert_has 'the refusal names a missing profile' "$fixtures/libnvrm-discrete-only.out" \
    'missing fake profile: unified altra untabled sparse'
run_case 'libnvrm-fake-profiles requires unified as well as discrete' 1 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-discrete-only.so"
run_case 'libnvrm-fake-profiles requires discrete as well as unified' 1 \
    sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-unified-only.so"

# build-libnvrm hands the fixtures file to libnvrm's make, and stops before
# it when the checkout has none.
mkdir -p "$nvrm/lib/libnvrm/include/nvrm"
: >"$nvrm/lib/libnvrm/include/nvrm/nvrm.h"
out=$fixtures/build-libnvrm.out
STUB_MAKE_ARGS=$fixtures/stub-make.args MK_LIBNVRM_MAKE="$top/cloudbsd/tests/stub-libnvrm-make.sh" \
    MK_NVRM_SRC=$nvrm MK_WORK=$fixtures/build-libnvrm-work \
    sh "$top/cloudbsd/make.sh" build-libnvrm >"$out" 2>&1 && got=0 || got=$?
if [ "$got" -eq 0 ]; then
	printf 'ok   %s\n' 'build-libnvrm builds with the stub make'
else
	printf 'FAIL %s (got %s)\n' 'build-libnvrm builds with the stub make' "$got"
	fail=1
fi
assert_has 'build-libnvrm gives libnvrm the fake fixtures' "$fixtures/stub-make.args" \
    "NVRM_FAKE_FIXTURES=$nvrm/tests/libnvrm/fixtures/nvrm_fake_profiles.c"
# a relative NVRM_SRC reaches libnvrm's make (run in another directory) as an
# absolute path
rm -f "$fixtures/stub-make.args"
(cd "$fixtures" && STUB_MAKE_ARGS=$fixtures/stub-make.args \
    MK_LIBNVRM_MAKE="$top/cloudbsd/tests/stub-libnvrm-make.sh" \
    MK_NVRM_SRC=fake-nvrm MK_WORK=$fixtures/build-libnvrm-work \
    sh "$top/cloudbsd/make.sh" build-libnvrm) >"$fixtures/build-libnvrm-rel.out" 2>&1 || true
assert_has 'build-libnvrm makes a relative NVRM_SRC absolute' "$fixtures/stub-make.args" \
    "NVRM_FAKE_FIXTURES=$fixtures/fake-nvrm/tests/libnvrm/fixtures/nvrm_fake_profiles.c"
rm -f "$fixtures/stub-make.args"
out=$fixtures/build-libnvrm-nofix.out
mkdir -p "$fixtures/nofix-nvrm/lib/libnvrm/include/nvrm"
: >"$fixtures/nofix-nvrm/lib/libnvrm/include/nvrm/nvrm.h"
STUB_MAKE_ARGS=$fixtures/stub-make.args MK_LIBNVRM_MAKE="$top/cloudbsd/tests/stub-libnvrm-make.sh" \
    MK_NVRM_SRC=$fixtures/nofix-nvrm MK_WORK=$fixtures/build-libnvrm-work \
    sh "$top/cloudbsd/make.sh" build-libnvrm >"$out" 2>&1 && got=0 || got=$?
if [ "$got" -eq 1 ]; then
	printf 'ok   %s\n' 'build-libnvrm refuses a checkout without the fixtures'
else
	printf 'FAIL %s (got %s)\n' 'build-libnvrm refuses a checkout without the fixtures' "$got"
	fail=1
fi
assert_has 'build-libnvrm names the missing fixtures' "$out" 'no fake profile fixtures at'
assert_absent 'build-libnvrm ran no make without the fixtures' "$fixtures/stub-make.args"

out=$fixtures/libnvrm-no-profiles.out
sh "$top/cloudbsd/make.sh" libnvrm-fake-profiles "$fixtures/libnvrm-no-profiles.so" \
    >"$out" 2>&1 || true
assert_has 'the refusal names the library and the fix' "$out" \
    'has no fake GPU (missing fake profile: discrete unified altra untabled sparse)'

if [ "$fail" -eq 0 ]; then
	printf '%s\n' 'test-make-checks: ok'
else
	printf '%s\n' 'test-make-checks: FAILED'
	exit 1
fi
