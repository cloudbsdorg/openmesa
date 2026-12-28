/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/splitaddr.c: the NIR builder of libnvptx (CloudBSD fork): an access
 * through an address that a selp chose between two addresses.
 *
 * Compilers write "p == null ? &local_object : p" as a selp of the address
 * of a local object and a pointer, and then access memory through the
 * result.  The two addresses are in two spaces, and the space of the result
 * is the space of the one that was chosen: it is not known when the module
 * is built.  The access is built twice, behind the predicate of the selp:
 * one copy through the first address, one through the second, each in the
 * space its own address has.  The result of a load or an atomic is written
 * to its register by both copies; the one that runs is the one the selp
 * chose.
 *
 * Only a register whose every definition is such a selp is treated so
 * (find_split_regs), and only while the selp, the registers it chose from and
 * its predicate have not been written since (the counters of writes) and no
 * label has been passed: otherwise the access is refused, as before.
 */

#include "ptx_nir_private.h"

/* The width of an address in a register. */
#define ADDRESS_BITS 64

/* The accesses that are built twice. */
static const char *const access_ops[] = { "ld", "st", "atom", "red" };

/* The registers the instruction may write: its first operand, or a list of a call. */
static void
disqualify(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   struct ptx_nir_reg *r;

   if (op->kind == PTX_OPERAND_REG) {
      r = ptx_nir_find_reg(ctx, op->name);
      if (r)
         r->split_bad = true;
      if (op->name2 && (r = ptx_nir_find_reg(ctx, op->name2)))
         r->split_bad = true;
   }
   for (unsigned i = 0; i < op->nelems; i++)
      disqualify(ctx, &op->elems[i]);
}

/* A selp of two registers on a 64-bit type: the form the access is split for. */
static bool
is_address_selp(const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;

   /* a selp under a guard does not always write its register: it is any other write */
   if (!ptx_nir_is_op(insn, "selp") || insn->guard || insn->noperands != 4 ||
       insn->operands[0].kind != PTX_OPERAND_REG ||
       insn->operands[1].kind != PTX_OPERAND_REG ||
       insn->operands[2].kind != PTX_OPERAND_REG ||
       insn->operands[3].kind != PTX_OPERAND_REG)
      return false;
   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_ty_of_modifier(insn->modifiers[i], &ty))
         return ty.bits == ADDRESS_BITS && !ty.is_float;
   }
   return false;
}

void
ptx_nir_find_split_regs(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat)
{
   hash_table_foreach(ctx->regs, e) {
      struct ptx_nir_reg *r = e->data;

      r->split_ok = false;
      r->split_bad = false;
      r->split_seen = false;
      r->split.valid = false;
      r->writes = 0;
   }
   for (unsigned i = 0; i < flat->nstmts; i++) {
      const struct ptx_insn *insn;

      if (flat->stmts[i]->kind != PTX_STMT_INSN)
         continue;
      insn = &flat->stmts[i]->u.insn;
      if (is_address_selp(insn)) {
         struct ptx_nir_reg *r = ptx_nir_find_reg(ctx, insn->operands[0].name);

         if (r && r->split_seen) {
            r->split_bad = true; /* a second selp: the registers it chose from are not one pair */
         } else if (r) {
            r->split_seen = true;
            r->split_names[0] = insn->operands[1].name;
            r->split_names[1] = insn->operands[2].name;
         }
      } else if (insn->noperands) {
         for (unsigned k = 0; k < insn->noperands; k++) {
            if (k == 0 || insn->operands[k].kind == PTX_OPERAND_LIST)
               disqualify(ctx, &insn->operands[k]);
         }
      }
   }
   /* only a register that no other instruction writes, and that one selp writes, is split */
   hash_table_foreach(ctx->regs, e) {
      struct ptx_nir_reg *r = e->data;

      r->split_ok = r->split_seen && !r->split_bad;
      r->split_seen = false;
   }
}

/* The selp has been lowered: remember what it chose from. */
void
ptx_nir_split_note(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_reg *dst, *a, *b, *p;

   if (!is_address_selp(insn))
      return;
   dst = ptx_nir_find_reg(ctx, insn->operands[0].name);
   a = ptx_nir_find_reg(ctx, insn->operands[1].name);
   b = ptx_nir_find_reg(ctx, insn->operands[2].name);
   p = ptx_nir_find_reg(ctx, insn->operands[3].name);
   if (!dst || !dst->split_ok || !a || !b || !p)
      return;
   dst->split.valid = true;
   dst->split.pred = insn->operands[3];
   dst->split.a = a;
   dst->split.b = b;
   dst->split.p = p;
   dst->split.a_name = insn->operands[1].name;
   dst->split.b_name = insn->operands[2].name;
   dst->split.writes_pred = p->writes;
   dst->split.writes_a = a->writes;
   dst->split.writes_b = b->writes;
   dst->split.writes_dst = dst->writes;
}

/* A label has been passed: no record is true any more. */
void
ptx_nir_split_forget(struct ptx_nir_ctx *ctx)
{
   hash_table_foreach(ctx->regs, e) {
      ((struct ptx_nir_reg *)e->data)->split.valid = false;
   }
}

static bool
is_access(const struct ptx_insn *insn)
{
   for (unsigned i = 0; i < ARRAY_SIZE(access_ops); i++) {
      if (ptx_nir_is_op(insn, access_ops[i]))
         return true;
   }
   return false;
}

/* The register of the split address the instruction goes through, or NULL. */
static struct ptx_nir_reg *
split_base(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned *index)
{
   if (!is_access(insn))
      return NULL;
   for (unsigned i = 0; i < insn->noperands; i++) {
      const struct ptx_operand *op = &insn->operands[i];
      struct ptx_nir_reg *r;

      if (op->kind != PTX_OPERAND_ADDRESS || !op->base || op->base->kind != PTX_OPERAND_REG)
         continue;
      r = ptx_nir_find_reg(ctx, op->base->name);
      /*
       * Only an address of two spaces is split: its kind is the mixed one.  Two
       * addresses of one space are an ordinary address, and an access that names
       * its space is believed (or refused by constaddr.c), not split.
       */
      if (r && r->split_ok && ptx_nir_operand_kval(ctx, op->base).kind == PTX_KIND_MIXED &&
          ptx_nir_named_space(insn) == PTX_NIR_NSPACES) {
         *index = i;
         return r;
      }
   }
   return NULL;
}

static bool
record_holds(const struct ptx_nir_reg *r)
{
   const struct ptx_nir_split *s = &r->split;

   return s->valid && s->p->writes == s->writes_pred && s->a->writes == s->writes_a &&
          s->b->writes == s->writes_b && r->writes == s->writes_dst;
}

/* The instruction with the base of its address replaced by a register. */
static struct ptx_insn
through(const struct ptx_insn *insn, unsigned index, struct ptx_operand *base,
        const struct ptx_operand *orig, const char *name)
{
   struct ptx_insn copy = *insn;

   *base = *orig->base;
   base->name = name;
   copy.operands[index].base = base;
   return copy;
}

/*
 * An atomic through a generic address names no space in the instruction; the
 * copy of it through one address takes the space that address has (a pointer
 * of no known space is global, as everywhere in the builder).  Local memory
 * has no atomics.
 */
static bool
name_atomic_space(struct ptx_nir_ctx *ctx, struct ptx_insn *copy, const struct ptx_nir_reg *src)
{
   enum ptx_nir_space space = src->space == PTX_NIR_NSPACES ? PTX_NIR_GLOBAL : src->space;

   if ((!ptx_nir_is_op(copy, "atom") && !ptx_nir_is_op(copy, "red")) ||
       ptx_nir_named_space(copy) != PTX_NIR_NSPACES)
      return true;
   if (space == PTX_NIR_LOCAL || copy->nmodifiers >= PTX_MAX_MODIFIERS) {
      ptx_nir_fail(ctx, copy->line, "the instruction %s goes through a selp between two "
                           "addresses, one of them in local memory, which has no atomics",
                   copy->opcode);
      return false;
   }
   copy->modifiers[copy->nmodifiers++] = ptx_nir_space_names[space];
   return true;
}

bool
ptx_nir_split_access(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, bool *handled,
                     bool (*lower)(struct ptx_nir_ctx *, const struct ptx_insn *))
{
   unsigned index = 0;
   struct ptx_nir_reg *r = split_base(ctx, insn, &index);
   const struct ptx_operand *orig;
   struct ptx_operand base_a, base_b;
   struct ptx_insn via_a, via_b;
   nir_block *then_b, *else_b, *cont;
   nir_def *cond;

   *handled = r != NULL;
   if (!r)
      return false;
   orig = &insn->operands[index];
   if (!record_holds(r)) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s reads or writes through %s, "
                   "the result of a selp between two addresses, and the selp is "
                   "not in the same run of instructions (a label, or a write of "
                   "a register it chose from, comes between): put the access "
                   "next to the selp", insn->opcode, orig->base->name);
      return false;
   }
   cond = ptx_nir_predicate_value(ctx, &r->split.pred, insn);
   if (!cond)
      return false;
   via_a = through(insn, index, &base_a, orig, r->split.a_name);
   via_b = through(insn, index, &base_b, orig, r->split.b_name);

   if (!name_atomic_space(ctx, &via_a, r->split.a) || !name_atomic_space(ctx, &via_b, r->split.b))
      return false;

   then_b = ptx_nir_new_block(ctx);
   else_b = ptx_nir_new_block(ctx);
   cont = ptx_nir_new_block(ctx);
   nir_goto_if(&ctx->b, then_b, cond, else_b);
   ctx->block = then_b;
   ctx->b.cursor = nir_after_block(then_b);
   if (!lower(ctx, &via_a))
      return false;
   nir_goto(&ctx->b, cont);
   ctx->block = else_b;
   ctx->b.cursor = nir_after_block(else_b);
   if (!lower(ctx, &via_b))
      return false;
   nir_goto(&ctx->b, cont);
   ctx->block = cont;
   ctx->b.cursor = nir_after_block(cont);
   return true;
}
