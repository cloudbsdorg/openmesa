/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: the GB10 row.  The GB10 is an SoC GPU, and its RM
 * does not always say so (DESIGN.md note 6.1), so the chipset id is the
 * positive signal.
 */
#include "chips.h"

const struct nvkmd_nvrm_chip nvkmd_nvrm_chip_gb10 = {
   .chipset = 0x1bb,
   .flags = NVKMD_NVRM_CHIP_FLAG_SOC,
   .name = "GB10",
};
