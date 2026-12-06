/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: can the CPU use the BAR of the GPU.
 */
#include "platform.h"

/* Fail closed on the host-visible VRAM heap: report the BAR only with a
 * positive signal that CPU maps of it allow any access.  Capability
 * NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE is the OS layer's sysctl
 * hw.nvidia.altra_device_wc_active (the name belongs to the driver
 * repository, nvidia-gb10-freebsd): 1 means write-combining falls back to
 * Device-nGnRE (aligned 1, 2, 4 and 8 byte accesses only: the Ampere
 * Altra), 0 means the BAR is mapped write-combined (Normal non-cacheable
 * on arm64).  So the BAR is usable only when the value is reported and is
 * 0.  Without that, VRAM is device-local and not host-visible
 * (DESIGN.md 6.2).  The sysctl exists on arm64 only (the module registers
 * it under __aarch64__), so on amd64 the value is not reported and the BAR
 * is hidden: a lost ReBAR path, not a defect (cloudbsd/README.md).
 *
 * CloudBSD fork: an earlier version tested for a nonzero value, which
 * reported the BAR on exactly the hosts where it is a device mapping.
 */
bool
nvkmd_nvrm_platform_host_bar_visible(const nvrm_device_info *info)
{
   const nvrm_u64 *wc = &info->caps[NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE];

   return NVRM_HAVE(*wc) && wc->value == 0;
}
