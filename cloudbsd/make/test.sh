#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/test.sh: the step test.
# Sourced by cloudbsd/make.sh; not run by itself.

do_test() {
	refuse_root
	check_llvm_config
	[ -x "$(probe_bin)" ] && [ -x "$(compute_bin)" ] && [ -x "$(draw_bin)" ] && [ -x "$(pixels_test_bin)" ] && [ -f "$(icd_json)" ] || die "no build in $work: run make build first (with the same WORK)"
	# the fake rows need a libnvrm built with the fake profiles: say so once
	# here (the function names the library and what is missing) and stop,
	# and do not let thirty rows fail one by one
	libnvrm_has_fake_profiles "$(libnvrm_dir)/libnvrm.so" || exit 1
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

	# The unit tests of the nvrm backend (cloudbsd/tests/nvkmd/):
	# every operation and every error path, against the fake backend.
	check "the unit test was built: libnvrm.a must be in $(libnvrm_dir); run make build first" \
	    test -x "$(mesa_dir)/src/nouveau/vulkan/nvkmd_nvrm_test"
	TMPDIR="$work/tmp" meson test -v -C "$(mesa_dir)" --no-rebuild nvkmd_nvrm \
	    >"$out/nvkmd-nvrm-test.log" 2>&1 && unit_status=0 || unit_status=$?
	check "nvkmd nvrm backend unit tests pass" test "$unit_status" -eq 0
	# a test that was not built, or ran nothing, must not pass for lack of output
	check "nvkmd nvrm backend unit tests ran their checks" \
	    grep -Eq 'nvkmd_nvrm_test: [1-9][0-9]* checks, 0 failed' "$out/nvkmd-nvrm-test.log"

	# CloudBSD fork: the tests of the suite cloudbsd are not Mesa's own tests
	# (build-tests is off): they are registered not to be built by default, so
	# they are built here by name and run by suite.  A test that cannot run
	# here says "skipped" and why (status 77); the count is in the log.
	ninja -C "$(mesa_dir)" src/util/os_available_memory_test \
	    src/nouveau/vulkan/nvkmd_nvrm_options_test \
	    >"$out/cloudbsd-tests-build.log" 2>&1 && cb_build=0 || cb_build=$?
	check "the cloudbsd unit tests were built" test "$cb_build" -eq 0
	TMPDIR="$work/tmp" meson test -v -C "$(mesa_dir)" --no-rebuild --suite cloudbsd \
	    >"$out/cloudbsd-tests.log" 2>&1 && cb_status=0 || cb_status=$?
	check "the cloudbsd unit tests pass (os_available_memory, nvkmd_nvrm_options)" \
	    test "$cb_status" -eq 0
	# a skipped test passes for meson: each of these two must have run, so
	# each is looked for by name with its own status (a later test that needs
	# a fake libnvrm may skip, and says why; it is not in this list)
	check "cloudbsd test os_available_memory ran and is OK" \
	    grep -Eq 'cloudbsd - mesa:os_available_memory +OK' "$out/cloudbsd-tests.log"
	check "cloudbsd test nvkmd_nvrm_options ran and is OK" \
	    grep -Eq 'cloudbsd - mesa:nvkmd_nvrm_options +OK' "$out/cloudbsd-tests.log"
	grep -E '^(Ok|Skipped|Fail):|skip - ' "$out/cloudbsd-tests.log" || :

	# CloudBSD fork: the parser tests of libnvptx, the PTX front end of
	# native CUDA (Track #2426).  The programs are built first, and the suite
	# does not run when the build did not end (a build that stops at one file
	# leaves the program of the build before, and its counts are those of
	# other sources): the program prints the checksum of the sources it was
	# built from, and it must be the checksum of this tree.
	ptx_dir=$top/src/nouveau/compiler/ptx
	# the whole default target: no list of names to go stale
	ninja -C "$(mesa_dir)" >"$out/ptx-build.log" 2>&1 && ptx_build=0 || ptx_build=$?
	check "the PTX compiler and its test programs were built (the build ended with status 0)" \
	    test "$ptx_build" -eq 0
	check "the checksum of the sources behaves (skips, symbolic links, framing)" \
	    python3 "$ptx_dir/tests/source_stamp.py" --selftest
	ptx_tree_stamp=$(python3 "$ptx_dir/tests/source_stamp.py" "$ptx_dir") || ptx_tree_stamp=
	ptx_prog_stamp=$("$(mesa_dir)/src/nouveau/compiler/ptx/ptx_features_test" --stamp 2>/dev/null | sed -n '1s/^source stamp //p') || ptx_prog_stamp=
	check "the PTX test program was built from the sources of this tree" \
	    test -n "$ptx_prog_stamp" -a "$ptx_prog_stamp" = "$ptx_tree_stamp"
	if [ "$ptx_build" -eq 0 ] && [ -n "$ptx_prog_stamp" ] && [ "$ptx_prog_stamp" = "$ptx_tree_stamp" ]; then
		check "libnvptx parser tests" \
		    env TMPDIR="$work/tmp" meson test -C "$(mesa_dir)" --no-rebuild \
		    --suite nvptx --print-errorlogs
	else
		check "libnvptx parser tests (not run: the build or the stamp above failed)" false
	fi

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

		# The draw test: the same ending as the compute dispatch, later.
		# NVK compiles the six pipelines (a triangle, a quad and a depth
		# test, through a render pass and through dynamic rendering),
		# allocates the images and records the six command buffers, and
		# the first submit reaches the channel, which faults at the engine.
		# The draws and the pixel checks run only on the card.
		run_fake "$p" "$(draw_bin)" --submit-only \
		    >"$out/$p.draw.jsonl" 2>"$out/$p.draw.err" && dr_status=0 || dr_status=$?
		check "$p: draw: six pipelines and command buffers made, the first submit faults at the engine (the fake runs no NVK shader)" \
		    draw_faults_at_engine "$dr_status" "$out/$p.draw.jsonl" "$out/$p.draw.err"
		check "$p: program output contains no nouveau names" \
		    no_nouveau "$out/$p.jsonl" "$out/$p.err" "$out/$p.vulkaninfo" \
		    "$out/$p.compute.jsonl" "$out/$p.compute.err" \
		    "$out/$p.draw.jsonl" "$out/$p.draw.err"
	done

	# The draw test's own refusals, none of which needs a GPU.  A bad command
	# line is refused before any Vulkan call: exit status 4, the usage on
	# stderr, nothing on stdout.
	for args in "--bogus" "extra" "--path" "--path sideways" "--case" \
	    "--case cube" "--submit-only --submit-only=1"; do
		check "draw: the command line '$args' is refused with the usage" \
		    draw_usage_refused "$out" $args
	done
	# No GPU: with no device in any ICD the loader itself answers
	# VK_ERROR_INITIALIZATION_FAILED to the enumeration, so the test fails that
	# step (status 1) and names it; its own "no device" (status 2, the
	# enumeration succeeded and listed none) cannot be reached on the fake.
	run_fake discrete NVRM_FAKE_FAIL=nogpu "$(draw_bin)" \
	    >"$out/nogpu.draw.jsonl" 2>"$out/nogpu.draw.err" && ng_status=0 || ng_status=$?
	check "no GPU: the draw test fails with status 1" test "$ng_status" -eq 1
	check "no GPU: the failing step is the enumeration, with its reason" \
	    has "$out/nogpu.draw.jsonl" '"step":"vkEnumeratePhysicalDevices","result":"VK_ERROR_INITIALIZATION_FAILED"'
	check "no GPU: the verdict names that step and is not ok" \
	    has "$out/nogpu.draw.jsonl" '"verdict":"a step failed: vkEnumeratePhysicalDevices","ok":false'
	check "no GPU: no run was started" \
	    lacks "$out/nogpu.draw.jsonl" 'vkCreateImage'
	# the channel refused: the failing step is named, and no later step runs
	run_fake discrete NVRM_FAKE_FAIL=chancreate "$(draw_bin)" --submit-only \
	    >"$out/chancreate.draw.jsonl" 2>"$out/chancreate.draw.err" \
	    && dcc_status=0 || dcc_status=$?
	check "channel creation refused: the draw test fails with status 1" \
	    test "$dcc_status" -eq 1
	check "channel creation refused: the failing step is named" \
	    has "$out/chancreate.draw.jsonl" '"step":"vkCreateDevice","result":"VK_ERROR_INITIALIZATION_FAILED"'
	check "channel creation refused: nothing runs after the device" \
	    lacks "$out/chancreate.draw.jsonl" 'vkCreateShaderModule'
	check "channel creation refused: the driver log has the reason" \
	    has "$out/chancreate.draw.err" "channel creation"
	# one run only: --path and --case pick it, and its submit is the first
	run_fake discrete "$(draw_bin)" --submit-only --path dynamic --case depth \
	    >"$out/one.draw.jsonl" 2>"$out/one.draw.err" && one_status=0 || one_status=$?
	check "draw --path dynamic --case depth: one run, its submit faults at the engine" \
	    test "$one_status" -eq 1 -a "$(grep -c vkCreateGraphicsPipelines "$out/one.draw.jsonl")" = 1
	check "draw --path dynamic --case depth: the verdict names that run" \
	    has "$out/one.draw.jsonl" '"verdict":"a step failed: dynamic/depth vkQueueSubmit"'
	# where the RM cannot bind the copy engine on a graphics channel the draw
	# test ends as it does on discrete
	run_fake discrete NVRM_FAKE_FAIL=nocopygraphics "$(draw_bin)" --submit-only \
	    >"$out/nocopy.draw.jsonl" 2>"$out/nocopy.draw.err" && ndr_status=0 || ndr_status=$?
	check "no copy engine on the graphics channel: the draw test faults at the engine as on discrete" \
	    draw_faults_at_engine "$ndr_status" "$out/nocopy.draw.jsonl" "$out/nocopy.draw.err"

	# The pixel check on images the CPU makes: green on right ones, red on
	# wrong ones, and it must have run its checks.
	"$(pixels_test_bin)" >"$out/pixels-test.log" 2>&1 && pt_status=0 || pt_status=$?
	check "draw pixel check: green on CPU-made images, red on wrong ones" \
	    test "$pt_status" -eq 0
	check "draw pixel check: its checks ran" \
	    grep -Eq 'pixels-test: [1-9][0-9]* checks, 0 failed' "$out/pixels-test.log"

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
