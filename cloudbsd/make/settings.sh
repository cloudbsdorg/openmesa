#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 REVYTECH, Inc.
#
# cloudbsd/make/settings.sh: the settings, the lists of packages and tools,
# and the usage text.
# Sourced by cloudbsd/make.sh; not run by itself.

nvrm_src=${MK_NVRM_SRC:-$HOME/work/gb10/nvidia-gb10-freebsd}
work=${MK_WORK:-$top/cloudbsd-build}
jobs=${MK_JOBS:-}
# CloudBSD fork: the build needs LLVM 19.  Meson picks llvm-config23 when
# both are installed and then cannot find LLVMSPIRVLib.  The llvm-config to
# use is named in a meson native file; LLVM_CONFIG (or MK_LLVM_CONFIG)
# overrides it.  The value comes from the environment, so it is never read
# as shell source.  The name of the variable that supplied the value is
# kept, so that every message names the control the user has to correct.
#
# A variable that is set is used, even when it is set to nothing: an empty
# LLVM_CONFIG is a mistake of the user and is named as one, and not taken
# for a variable that was never set.
if [ "${LLVM_CONFIG+x}" = x ]; then
	llvm_config=$LLVM_CONFIG
	llvm_config_var=LLVM_CONFIG
elif [ "${MK_LLVM_CONFIG+x}" = x ]; then
	llvm_config=$MK_LLVM_CONFIG
	llvm_config_var=MK_LLVM_CONFIG
else
	llvm_config=/usr/local/bin/llvm-config19
	llvm_config_var=LLVM_CONFIG
fi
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
TOOLS="git cc meson ninja rustc bindgen python3 pkg-config vulkaninfo \
glslangValidator"
# CloudBSD fork: one command per line, with a short description, so that no
# command name is split when the terminal is eighty columns wide.
USAGE="usage: make.sh <command>
  preflight           report the tools that are missing
  install-deps        install the packages the build needs (asks first)
  configure           print the build options
  configure-tree      set the Mesa build tree up with the chosen llvm-config
  build               build libnvrm and NVK into WORK/prefix
  test                run the tests on libnvrm's fake backend
  fake-fixtures       print the fake profile file libnvrm is built with
  libnvrm-fake-profiles LIB
                      check that LIB carries the fake profiles
  build-libnvrm       build libnvrm only
  no-nouveau          fail when a file names nouveau
  no-gallium-nouveau  fail when the gallium nouveau sources are built
  no-host-visible-vram FILE
                      check a probe JSON Lines file for host-visible VRAM
  compute-faults-at-engine STATUS JSONL ERRLOG
                      check that the compute probe faulted at the engine
  draw-faults-at-engine STATUS JSONL ERRLOG
                      check that the draw test faulted at the engine
  clean               remove the build directory"
