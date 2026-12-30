/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/modrelocs.c: the addresses inside the values of a .global object
 * (a table of pointers).  The object of the value is known by name when the
 * value is read and has its place only when the layout of the module is done,
 * so the value is noted when it is read and resolved afterwards; the launch
 * adds the base of the region (ptx_launch.h, nvptx-compile(1)).
 */

#include "ptx_nir_private.h"

bool
ptx_nir_note_reloc(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                   const char *target, unsigned line, uint64_t at)
{
   struct ptx_nir_reloc *r;

   ctx->relocs = reralloc(ctx->mem_ctx, ctx->relocs, struct ptx_nir_reloc,
                          ctx->nrelocs + 1);
   r = &ctx->relocs[ctx->nrelocs++];
   /* the object is added to modvars after its values were read */
   r->var = ctx->nmodvars;
   r->at = at;
   r->target = ralloc_strdup(ctx->mem_ctx, target);
   r->line = line;
   (void)decl;
   return true;
}

bool
ptx_nir_resolve_relocs(struct ptx_nir_ctx *ctx)
{
   unsigned i, j;

   if (ctx->nrelocs == 0)
      return true;
   ctx->modrelocs = rzalloc_array(ctx->mem_ctx, struct ptx_nir_modreloc,
                                  ctx->nrelocs);
   for (i = 0; i < ctx->nrelocs; i++) {
      const struct ptx_nir_reloc *r = &ctx->relocs[i];
      struct hash_entry *e = ctx->modnames ?
         _mesa_hash_table_search(ctx->modnames, r->target) : NULL;
      struct ptx_nir_modvar *holder = &ctx->modvars[r->var];
      const struct ptx_nir_modvar *target;
      uint8_t *bytes = (uint8_t *)holder->init;

      if (!e) {
         ptx_nir_fail(ctx, r->line, "the value of %s is the address of %s, "
                      "and the module has no .global object of that name "
                      "(an address of an object of another space has no "
                      "place in the region)", holder->name, r->target);
         return false;
      }
      target = &ctx->modvars[(uintptr_t)e->data - 1];
      for (j = 0; j < sizeof(uint64_t); j++)
         bytes[r->at + j] = (uint8_t)(target->offset >> (8 * j));
      ctx->modrelocs[i].var = r->var;
      ctx->modrelocs[i].at = r->at;
   }
   return true;
}
