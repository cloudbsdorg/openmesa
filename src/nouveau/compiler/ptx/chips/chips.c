/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * chips/chips.c: the list of the SM families and the lookup in it (CloudBSD
 * fork, Track #2426).
 */

#include "ptx_chips.h"

extern const struct ptx_chip_family ptx_chip_family_sm5x;
extern const struct ptx_chip_family ptx_chip_family_sm6x;
extern const struct ptx_chip_family ptx_chip_family_sm7x;
extern const struct ptx_chip_family ptx_chip_family_sm8x;
extern const struct ptx_chip_family ptx_chip_family_sm9x;
extern const struct ptx_chip_family ptx_chip_family_sm10x;
extern const struct ptx_chip_family ptx_chip_family_sm11x;
extern const struct ptx_chip_family ptx_chip_family_sm12x;

/* The one list of families: a new family needs its declaration above and an
 * entry here. */
static const struct ptx_chip_family *const ptx_default_families[] = {
   &ptx_chip_family_sm5x,
   &ptx_chip_family_sm6x,
   &ptx_chip_family_sm7x,
   &ptx_chip_family_sm8x,
   &ptx_chip_family_sm9x,
   &ptx_chip_family_sm10x,
   &ptx_chip_family_sm11x,
   &ptx_chip_family_sm12x,
};

const struct ptx_chip_registry ptx_chip_registry_default = {
   .families = ptx_default_families,
   .nfamilies = PTX_CHIPS_COUNT(ptx_default_families),
};

const struct ptx_chip *
ptx_chip_at(const struct ptx_chip_registry *registry, unsigned index)
{
   unsigned f;

   for (f = 0; f < registry->nfamilies; f++) {
      const struct ptx_chip_family *family = registry->families[f];

      if (index < family->nchips)
         return &family->chips[index];
      index -= family->nchips;
   }
   return NULL;
}

const struct ptx_chip *
ptx_chip_find(const struct ptx_chip_registry *registry, unsigned sm)
{
   unsigned f, i;

   for (f = 0; f < registry->nfamilies; f++) {
      const struct ptx_chip_family *family = registry->families[f];

      for (i = 0; i < family->nchips; i++) {
         if (family->chips[i].sm == sm)
            return &family->chips[i];
      }
   }
   return NULL;
}
