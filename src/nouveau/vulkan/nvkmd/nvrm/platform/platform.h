/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: the decisions that depend on the host and on the
 * kind of GPU, one file per decision beside this one.  The generic files of
 * the backend ask these functions and know no host, no board and no sysctl.
 */
#ifndef NVKMD_NVRM_PLATFORM_H
#define NVKMD_NVRM_PLATFORM_H 1

#include <stdbool.h>
#include <stdint.h>

#include <nvrm/nvrm.h>

/* The indexes of the capabilities libnvrm reports in info->caps[]
 * (nvrm_cap_name() names them).
 */
enum nvkmd_nvrm_cap {
   /* Nonzero: the RM says the GPU is part of an SoC. */
   NVKMD_NVRM_CAP_SOC = 4,
   /* 1: write-combining fell back to Device-nGnRE and the BAR is not usable
    * with any access; 0: it works.  Only 0 makes the BAR usable.
    */
   NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE = 6,
};

/* Whether the GPU is part of an SoC.  Only on a positive signal: the chip
 * row says so, or the RM SoC flag is set (DESIGN.md note 6.1).  platform/soc.c.
 */
bool
nvkmd_nvrm_platform_is_soc(uint32_t chipset, const nvrm_device_info *info);

/* Whether the CPU can map the BAR with any access.  Fail closed: only when
 * the OS layer reports the value of the capability and it is 0.
 * platform/host_bar.c.
 */
bool
nvkmd_nvrm_platform_host_bar_visible(const nvrm_device_info *info);

#endif
