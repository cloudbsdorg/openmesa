/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: is the GPU part of an SoC.
 */
#include "platform.h"

#include "../chips/chips.h"

bool
nvkmd_nvrm_platform_is_soc(uint32_t chipset, const nvrm_device_info *info)
{
   const struct nvkmd_nvrm_chip *chip = nvkmd_nvrm_chip_find(chipset);
   const nvrm_u64 *soc = &info->caps[NVKMD_NVRM_CAP_SOC];

   if (chip != NULL && (chip->flags & NVKMD_NVRM_CHIP_FLAG_SOC))
      return true;
   return NVRM_HAVE(*soc) && soc->value != 0;
}
