/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: the list of the chip rows and the lookup in it.
 */
#include "chips.h"

#include "util/macros.h"

/* The one list of rows: a new chip is its own file, a declaration in chips.h,
 * an entry here and a line in meson.build.
 */
static const struct nvkmd_nvrm_chip *const nvkmd_nvrm_chips[] = {
   &nvkmd_nvrm_chip_gb10,
};

const struct nvkmd_nvrm_chip *
nvkmd_nvrm_chip_find(uint32_t chipset)
{
   for (unsigned i = 0; i < ARRAY_SIZE(nvkmd_nvrm_chips); i++) {
      if (nvkmd_nvrm_chips[i]->chipset == chipset)
         return nvkmd_nvrm_chips[i];
   }
   return NULL;
}
