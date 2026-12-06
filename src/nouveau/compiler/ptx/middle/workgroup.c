/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/workgroup.c: the NIR builder of libnvptx (CloudBSD fork): the work
 * group size of a kernel (.reqntid, .maxntid).
 */

#include "ptx_nir_private.h"

/* The largest component of a work group size: NIR keeps it in 16 bits. */
#define PTX_NIR_MAX_WG_COMPONENT UINT16_MAX

/* A list of up to three sizes, the missing ones being 1. */
static bool
wg_sizes(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
         const char *directive, const unsigned *values, unsigned n,
         unsigned out[3])
{
   unsigned j;

   for (j = 0; j < 3; j++) {
      out[j] = j < n ? values[j] : 1;
      if (out[j] == 0 || out[j] > PTX_NIR_MAX_WG_COMPONENT) {
         /*
          * CloudBSD fork: the message names the component, as the message
          * of the .reqntid that is larger than the .maxntid does: the
          * reader must not count the components to find the one that is
          * wrong.
          */
         ptx_nir_fail(ctx, func->line, "the %s component %c (%u) of the kernel %s is "
                               "not between 1 and %u", directive, "xyz"[j],
                      out[j], func->name, PTX_NIR_MAX_WG_COMPONENT);
         return false;
      }
   }

   return true;
}

/*
 * The work group size a kernel names.  .reqntid is the exact size of the
 * work group.  .maxntid is only a bound the size may not go beyond, so a
 * kernel with it alone has a size set at launch.  A kernel that names both
 * must not ask for more than the bound.
 */
bool
ptx_nir_kernel_workgroup(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
                         struct ptx_nir_wg *wg)
{
   unsigned bound[3], exact[3], j;

   memset(wg, 0, sizeof(*wg));

   if (func->nmaxntid &&
       !wg_sizes(ctx, func, ".maxntid", func->maxntid, func->nmaxntid, bound))
      return false;

   if (func->nreqntid) {
      if (!wg_sizes(ctx, func, ".reqntid", func->reqntid, func->nreqntid,
                    exact))
         return false;

      for (j = 0; func->nmaxntid && j < 3; j++) {
         if (exact[j] > bound[j]) {
            ptx_nir_fail(ctx, func->line, "the .reqntid component %c (%u) of the "
                                  "kernel %s is larger than its .maxntid (%u; "
                                  "a component that is not given is 1)",
                         "xyz"[j], exact[j], func->name, bound[j]);
            return false;
         }
      }

      wg->kind = WG_EXACT;
      memcpy(wg->size, exact, sizeof(exact));
   } else if (func->nmaxntid) {
      wg->kind = WG_BOUND;
      memcpy(wg->size, bound, sizeof(bound));
   }

   return true;
}
