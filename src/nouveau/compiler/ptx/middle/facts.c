/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/facts.c: the NIR builder of libnvptx (CloudBSD fork): the values
 * the builder knows while it builds (ptx_nir_facts.h).
 */

#include "ptx_nir_facts.h"

/* A value stored in the local memory at a known address. */
struct ptx_nir_slot_fact {
   uint64_t addr;  /* the offset in the local arena */
   unsigned bytes; /* the width of the store */
   uint64_t value;
   enum ptx_nir_space space; /* the space the value names, or NSPACES */
};

struct ptx_nir_facts {
   struct ptx_nir_slot_fact *slots;
   unsigned nslots;
};

static struct ptx_nir_facts *
facts_of(struct ptx_nir_ctx *ctx)
{
   if (!ctx->facts)
      ctx->facts = rzalloc(ctx->mem_ctx, struct ptx_nir_facts);

   return ctx->facts;
}

bool
ptx_nir_known_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                    uint64_t *value)
{
   if (op->kind == PTX_OPERAND_IMM_INT) {
      *value = op->imm_bits;
      return true;
   }

   if (op->kind == PTX_OPERAND_SYMBOL)
      return ptx_nir_symbol_offset(ctx, op->name, value);

   if (op->kind == PTX_OPERAND_REG) {
      struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, op->name);

      if (!reg || !reg->known)
         return false;
      *value = reg->value;
      return true;
   }

   return false;
}

void
ptx_nir_set_reg_known(struct ptx_nir_ctx *ctx, const char *name, uint64_t value)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, name);

   if (!reg)
      return;

   reg->known = true;
   reg->value = value;
}

void
ptx_nir_facts_forget(struct ptx_nir_ctx *ctx)
{
   if (ctx->regs) {
      hash_table_foreach(ctx->regs, entry) {
         struct ptx_nir_reg *reg = entry->data;

         reg->known = false;
      }
   }

   if (ctx->facts)
      ctx->facts->nslots = 0;
}

/* The object a symbol operand names, when it lives in the local memory. */
static bool
local_object_offset(struct ptx_nir_ctx *ctx, const struct ptx_operand *base,
                    uint64_t *offset)
{
   const struct ptx_nir_symbol *sym = ptx_nir_find_symbol(ctx, base->name);

   if (!sym || (!sym->is_param && sym->space != PTX_NIR_LOCAL))
      return false;

   *offset = sym->offset;
   return true;
}

bool
ptx_nir_known_local_address(struct ptx_nir_ctx *ctx,
                            const struct ptx_operand *addr_op, uint64_t *addr)
{
   const struct ptx_operand *base = addr_op->base;
   uint64_t at;

   if (!base)
      return false;

   if (base->kind == PTX_OPERAND_SYMBOL) {
      if (!local_object_offset(ctx, base, &at))
         return false;
   } else if (base->kind == PTX_OPERAND_REG) {
      if (ptx_nir_operand_space(ctx, base) != PTX_NIR_LOCAL ||
          !ptx_nir_known_value(ctx, base, &at))
         return false;
   } else {
      return false;
   }

   *addr = at + (uint64_t)addr_op->offset;
   return true;
}

/* Drop the facts that overlap the bytes of [addr, addr + bytes). */
static void
drop_overlapping(struct ptx_nir_facts *f, uint64_t addr, unsigned bytes)
{
   unsigned i, n = 0;

   for (i = 0; i < f->nslots; i++) {
      const struct ptx_nir_slot_fact *s = &f->slots[i];

      if (s->addr < addr + bytes && addr < s->addr + s->bytes)
         continue;
      f->slots[n++] = *s;
   }
   f->nslots = n;
}

void
ptx_nir_facts_forget_range(struct ptx_nir_ctx *ctx, uint64_t addr, unsigned bytes)
{
   drop_overlapping(facts_of(ctx), addr, bytes);
}

void
ptx_nir_facts_store(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr_op,
                    unsigned bytes, const struct ptx_operand *value_op)
{
   struct ptx_nir_facts *f = facts_of(ctx);
   uint64_t addr, value;

   /* A store at an address that is not a fact may land on any value. */
   if (!ptx_nir_known_local_address(ctx, addr_op, &addr)) {
      f->nslots = 0;
      return;
   }

   drop_overlapping(f, addr, bytes);

   if (!value_op || !ptx_nir_known_value(ctx, value_op, &value))
      return;

   if (f->nslots == PTX_NIR_MAX_FACTS)
      f->nslots = 0;

   f->slots = reralloc(ctx->mem_ctx, f->slots, struct ptx_nir_slot_fact,
                       f->nslots + 1);
   f->slots[f->nslots++] = (struct ptx_nir_slot_fact){
      .addr = addr,
      .bytes = bytes,
      .value = value,
      .space = ptx_nir_operand_space(ctx, value_op),
   };
}

bool
ptx_nir_facts_value_at(struct ptx_nir_ctx *ctx, uint64_t addr, unsigned bytes,
                       uint64_t *value, enum ptx_nir_space *space)
{
   struct ptx_nir_facts *f = facts_of(ctx);
   unsigned i;

   for (i = 0; i < f->nslots; i++) {
      const struct ptx_nir_slot_fact *s = &f->slots[i];

      if (s->addr == addr && s->bytes == bytes) {
         *value = s->value;
         if (space)
            *space = s->space;
         return true;
      }
   }

   return false;
}

void
ptx_nir_facts_load(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr_op,
                   unsigned bytes, const char *dst)
{
   uint64_t addr, value;

   if (ptx_nir_known_local_address(ctx, addr_op, &addr) &&
       ptx_nir_facts_value_at(ctx, addr, bytes, &value, NULL))
      ptx_nir_set_reg_known(ctx, dst, value);
}
