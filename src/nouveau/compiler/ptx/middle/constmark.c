/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constmark.c: the NIR builder of libnvptx (CloudBSD fork): the kind
 * of the registers (ptx_nir_kinds.h).
 *
 * The kind of an operand, the join of two kinds and the frame object of a slot
 * named directly; the carry list (constslot.c) says which instructions give a
 * value its kind, the analysis of a unit of calls is constunit.c, and what a
 * kind allows at an access is constaddr.c.
 */

#include "ptx_nir_private.h"

/* Does a modifier of the instruction name the state space? */
bool
ptx_nir_insn_names_space(const struct ptx_insn *insn, enum ptx_nir_space want)
{
   enum ptx_nir_space space;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_space_of_modifier(insn->modifiers[i], &space) && space == want)
         return true;
   }

   return false;
}

/* The state space the last space modifier of the instruction names, or PTX_NIR_NSPACES. */
enum ptx_nir_space
ptx_nir_named_space(const struct ptx_insn *insn)
{
   enum ptx_nir_space space = PTX_NIR_NSPACES, sp;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_space_of_modifier(insn->modifiers[i], &sp))
         space = sp;
   }
   return space;
}

bool
ptx_nir_is_op(const struct ptx_insn *insn, const char *name)
{
   return !strcmp(insn->opcode, name);
}

/* Does the name belong to a parameter of the function? */
static bool
names_parameter(struct ptx_nir_ctx *ctx, const char *name)
{
   unsigned i;

   for (i = 0; ctx->root && i < ctx->root->nparams; i++) {
      if (ctx->root->params[i].name && !strcmp(ctx->root->params[i].name, name))
         return true;
   }

   return false;
}

struct ptx_nir_kval
ptx_nir_kv(enum ptx_nir_kind kind, const struct ptx_nir_symbol *obj)
{
   struct ptx_nir_kval v = { kind, obj };

   return v;
}

/* Is the kind one of a value that must not be lost (TABLE, PARAM, MIXED)? */
bool
ptx_nir_kind_is_constdata(enum ptx_nir_kind kind)
{
   return kind == PTX_KIND_TABLE || kind == PTX_KIND_PARAM ||
          kind == PTX_KIND_SHARED || kind == PTX_KIND_MIXED;
}

/* The join of two kinds: what a register that two ways define holds. */
struct ptx_nir_kval
ptx_nir_kjoin(struct ptx_nir_kval a, struct ptx_nir_kval b)
{
   bool a_local = a.kind == PTX_KIND_LOCAL || a.kind == PTX_KIND_LOCALX;
   bool b_local = b.kind == PTX_KIND_LOCAL || b.kind == PTX_KIND_LOCALX;

   if (a.kind == PTX_KIND_UNSET)
      return b;
   if (b.kind == PTX_KIND_UNSET)
      return a;
   if (a.kind == b.kind && a.obj == b.obj)
      return a;
   /* a value that may hold any address, and data: it may hold any address; with an address, or MIXED: MIXED */
   if (a.kind == PTX_KIND_UNKNOWN || b.kind == PTX_KIND_UNKNOWN)
      return a.kind == PTX_KIND_NONE || b.kind == PTX_KIND_NONE
                ? ptx_nir_kv(PTX_KIND_UNKNOWN, NULL) : ptx_nir_kv(PTX_KIND_MIXED, NULL);
   /* two addresses of local objects: some local object; of a local object and of anything else: MIXED */
   if (a_local && b_local)
      return ptx_nir_kv(PTX_KIND_LOCALX, a.obj == b.obj ? a.obj : NULL);
   return ptx_nir_kv(PTX_KIND_MIXED, NULL);
}

/* The kind of a vector of registers: MIXED when an element holds an address (the halves of it are lost). */
static struct ptx_nir_kval
vector_operand_kval(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_NONE, NULL);
   unsigned i;

   for (i = 0; i < op->nelems; i++) {
      struct ptx_nir_kval e = ptx_nir_operand_kval(ctx, &op->elems[i]);

      if (e.kind == PTX_KIND_UNSET)
         return e;
      if (ptx_nir_kind_is_constdata(e.kind) || e.kind == PTX_KIND_LOCAL ||
          e.kind == PTX_KIND_LOCALX)
         r = ptx_nir_kv(PTX_KIND_MIXED, NULL);
      else if (e.kind == PTX_KIND_UNKNOWN && r.kind != PTX_KIND_MIXED)
         r = ptx_nir_kv(PTX_KIND_UNKNOWN, NULL);
   }
   return r;
}

/* The kind an operand has as a value. */
struct ptx_nir_kval
ptx_nir_operand_kval(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   const struct ptx_nir_symbol *sym;
   const struct ptx_nir_reg *reg;
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_NONE, NULL);

   switch (op->kind) {
   case PTX_OPERAND_REG:
      reg = ptx_nir_find_reg(ctx, op->name);
      if (!reg || reg->type == PTX_TYPE_PRED)
         return ptx_nir_kv(PTX_KIND_NONE, NULL); /* a truth value is data */
      return reg->kval;
   case PTX_OPERAND_SYMBOL:
      sym = ptx_nir_find_symbol(ctx, op->name);
      if (sym && sym->space == PTX_NIR_CONST)
         return ptx_nir_kv(PTX_KIND_TABLE, NULL);
      if (sym && sym->space == PTX_NIR_SHARED)
         return ptx_nir_kv(PTX_KIND_SHARED, NULL);
      if (sym && (sym->space == PTX_NIR_LOCAL || sym->is_param))
         return ptx_nir_kv(PTX_KIND_LOCAL, sym);
      return names_parameter(ctx, op->name) ? ptx_nir_kv(PTX_KIND_PARAM, NULL) : r;
   case PTX_OPERAND_VECTOR:
      return vector_operand_kval(ctx, op);
   default:
      return r;
   }
}

/* A local object named directly, or an address that is the start of one: its slot. */
bool
ptx_nir_direct_slot(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr,
                    int64_t *offset, const struct ptx_nir_symbol **obj)
{
   struct ptx_nir_kval b;

   if (!addr || addr->kind != PTX_OPERAND_ADDRESS || !addr->base)
      return false;
   b = ptx_nir_operand_kval(ctx, addr->base);
   if (b.kind != PTX_KIND_LOCAL || !b.obj)
      return false;

   *obj = b.obj;
   *offset = addr->offset;
   return true;
}
