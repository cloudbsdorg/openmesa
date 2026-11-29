/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_layout.c: sizes and layouts of the declarations of a module (CloudBSD
 * fork, Track #2426).  See ptx_launch.h.
 */

#include "ptx.h"
#include "ptx_launch.h"

#include <stdio.h>

int
ptx_decl_geometry(const struct ptx_decl *decl, uint64_t *size, unsigned *align,
                  const char **why)
{
   unsigned bits = ptx_type_bits(decl->type);
   unsigned bytes;

   if (decl->type == PTX_TYPE_PRED || bits < 8) {
      if (why)
         *why = "its type has no bytes";
      return 0;
   }

   if (decl->unsized) {
      if (why)
         *why = "it has no size of its own";
      return 0;
   }

   bytes = (bits + 7) / 8;
   *size = (uint64_t)(decl->count ? decl->count : 1) * bytes;
   *align = decl->align > bytes ? decl->align : bytes;
   return 1;
}

int
ptx_param_layout(const struct ptx_decl *params, unsigned n,
                 struct ptx_param_slot *slots, uint64_t *total, char *err,
                 unsigned err_size)
{
   uint64_t off = 0;
   unsigned i;

   for (i = 0; i < n; i++) {
      uint64_t size;
      unsigned align;
      const char *why = "";

      if (!ptx_decl_geometry(&params[i], &size, &align, &why)) {
         if (err && err_size)
            snprintf(err, err_size, "the parameter %s has no layout: %s",
                     params[i].name, why);
         return 0;
      }

      off = (off + align - 1) / align * align;
      slots[i].offset = off;
      slots[i].size = size;
      slots[i].align = align;
      off += size;
   }

   *total = off;
   return 1;
}
