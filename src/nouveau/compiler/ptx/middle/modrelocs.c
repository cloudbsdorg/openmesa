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
   /* the holder is found by its name when the addresses are resolved: no position is kept */
   r->holder = ralloc_strdup(ctx->mem_ctx, decl->name);
   r->at = at;
   r->target = ralloc_strdup(ctx->mem_ctx, target);
   r->line = line;
   return true;
}

/* The index in modvars of the object of that name, or -1 when the region has none. */
static int
modvar_index(const struct ptx_nir_ctx *ctx, const char *name)
{
   struct hash_entry *e = ctx->modnames ? _mesa_hash_table_search(ctx->modnames, name) : NULL;

   return e ? (int)((uintptr_t)e->data - 1) : -1;
}

/* Why there is no .global object of that name: it is an object of another space, or it is not declared. */
static bool
fail_no_target(struct ptx_nir_ctx *ctx, const struct ptx_nir_reloc *r)
{
   const struct ptx_nir_symbol *sym = ptx_nir_scope_find(ctx->symbols, r->target);

   if (sym)
      ptx_nir_fail(ctx, r->line, "the value of %s is the address of %s, which is an object of another state "
                   "space: only the address of a .global object has a place in the region",
                   r->holder, r->target);
   else
      ptx_nir_fail(ctx, r->line, "the value of %s is the address of %s, and the module declares no object "
                   "of that name", r->holder, r->target);
   return false;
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
      int hi = modvar_index(ctx, r->holder), ti = modvar_index(ctx, r->target);
      struct ptx_nir_modvar *holder;
      uint8_t *bytes;

      if (hi < 0 || !ctx->modvars[hi].init || r->at > ctx->modvars[hi].size ||
          ctx->modvars[hi].size - r->at < sizeof(uint64_t)) {
         ptx_nir_fail_internal(ctx, r->line, "internal error: the address at byte %llu of %s has no place in the "
                               "values of the object", (unsigned long long)r->at, r->holder);
         return false;
      }
      if (ti < 0)
         return fail_no_target(ctx, r);
      holder = &ctx->modvars[hi];
      bytes = (uint8_t *)holder->init;
      for (j = 0; j < sizeof(uint64_t); j++)
         bytes[r->at + j] = (uint8_t)(ctx->modvars[ti].offset >> (8 * j));
      ctx->modrelocs[i].var = (unsigned)hi;
      ctx->modrelocs[i].at = r->at;
   }
   return true;
}
