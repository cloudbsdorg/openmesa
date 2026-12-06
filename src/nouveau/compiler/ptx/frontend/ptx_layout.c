/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * frontend/ptx_layout.c: sizes and layouts of the declarations of a module (CloudBSD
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
   /* the size must not wrap: a count that does is refused, never truncated */
   if (decl->count > UINT64_MAX / bytes) {
      if (why)
         *why = "its size does not fit in 64 bits";
      return 0;
   }
   *size = (uint64_t)(decl->count ? decl->count : 1) * bytes;

   /* the alignment that was written must be a power of two on its own: the
    * natural alignment of the type must not hide a bad one (.align 3 .b64) */
   if (decl->align & (decl->align - 1)) {
      if (why)
         *why = "its alignment is not a power of two";
      return 0;
   }
   *align = decl->align > bytes ? decl->align : bytes;

   /*
    * CloudBSD fork: the alignment must be a power of two.  The ISA says so,
    * and the compiler needs it: the room of an object is taken at that
    * alignment, and the room is rounded up to it.  An alignment that is not
    * a power of two is refused here, where the size of every declaration is
    * computed, so that no part of the compiler rounds up to it.
    */
   if (*align & (*align - 1)) {
      if (why)
         *why = "its alignment is not a power of two";
      return 0;
   }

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
