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

# One file per step of the build; they are read in this order, at this place.
. "$top/cloudbsd/make/common.sh"
. "$top/cloudbsd/make/settings.sh"
. "$top/cloudbsd/make/llvm.sh"
. "$top/cloudbsd/make/host.sh"
. "$top/cloudbsd/make/llvm_native.sh"
. "$top/cloudbsd/make/build.sh"
. "$top/cloudbsd/make/checks.sh"
. "$top/cloudbsd/make/test.sh"
. "$top/cloudbsd/make/clean.sh"

case $cmd in
preflight) do_preflight "$@" ;;
install-deps) do_install_deps ;;
configure) do_configure ;;
configure-tree) refuse_root; configure_mesa ;;
build) do_build ;;
build-libnvrm) refuse_root; build_libnvrm ;;
fake-fixtures) do_fake_fixtures ;;
libnvrm-fake-profiles) libnvrm_has_fake_profiles "$@" ;;
test) do_test ;;
no-nouveau) no_nouveau "$@" ;;
no-host-visible-vram) no_host_visible_vram "$@" ;;
compute-faults-at-engine) compute_faults_at_engine "$@" ;;
draw-faults-at-engine) draw_faults_at_engine "$@" ;;
no-gallium-nouveau) no_gallium_nouveau "$@" ;;
clean) do_clean ;;
*) printf '%s\n' "$USAGE" >&2; exit 1 ;;
esac
