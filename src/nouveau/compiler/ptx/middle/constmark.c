/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constmark.c: the NIR builder of libnvptx (CloudBSD fork): the
 * registers that may hold the address of constant data.
 *
 * Two kinds of address are offsets into a constant buffer of the launch, which
 * no global access can read: the address of an initialized object of the
 * module (a table, constant buffer 1) and the address of a parameter of the
 * kernel (mov of the name of a parameter, cvta.param; constant buffer 0).  The
 * builder follows such an address while it can (mem.c, arith.c) and refuses an
 * access through a register it can no longer follow (constaddr.c).  This pass
 * finds the registers that need the refusal: a register that is written from
 * such an address, or from a register that is, by anything but a load.  It
 * looks at the whole function, not at the order the code is reached in, so a
 * loop, a select and a join cannot hide an address from it.
 *
 * The two kinds differ in one place: a read of the parameter space through
 * the address of a parameter (ld.param [%rd+8]) is right, and a read of the
 * parameter space through the address of a table is not.
 */

#include "ptx_nir_private.h"

/* What a value may be an address of. */
enum {
   KIND_TABLE = 1, /* an initialized object */
   KIND_PARAM = 2, /* a parameter of the kernel */
};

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

/* The kinds of address the value of an operand may be. */
static unsigned
operand_kinds(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   const struct ptx_nir_symbol *sym;
   const struct ptx_nir_reg *reg;
   unsigned i, kinds = 0;

   switch (op->kind) {
   case PTX_OPERAND_REG:
      reg = ptx_nir_find_reg(ctx, op->name);
      if (reg && reg->maybe_const)
         kinds |= KIND_TABLE;
      if (reg && reg->maybe_param)
         kinds |= KIND_PARAM;
      return kinds;
   case PTX_OPERAND_SYMBOL:
      sym = ptx_nir_find_symbol(ctx, op->name);
      if (sym && sym->space == PTX_NIR_CONST)
         kinds |= KIND_TABLE;
      if (names_parameter(ctx, op->name))
         kinds |= KIND_PARAM;
      return kinds;
   case PTX_OPERAND_VECTOR:
      for (i = 0; i < op->nelems; i++)
         kinds |= operand_kinds(ctx, &op->elems[i]);
      return kinds;
   default:
      return 0;
   }
}

/* Mark the register or the registers of a destination; true if one changed. */
static bool
mark_dest(struct ptx_nir_ctx *ctx, const struct ptx_operand *op, unsigned kinds)
{
   struct ptx_nir_reg *reg;
   bool changed = false;
   unsigned i;

   if (op->kind == PTX_OPERAND_VECTOR) {
      for (i = 0; i < op->nelems; i++)
         changed |= mark_dest(ctx, &op->elems[i], kinds);
      return changed;
   }

   if (op->kind != PTX_OPERAND_REG)
      return false;

   reg = ptx_nir_find_reg(ctx, op->name);
   /* A predicate is a truth value, never an address. */
   if (!reg || reg->type == PTX_TYPE_PRED)
      return false;

   if (((kinds & KIND_TABLE) && !reg->maybe_const) ||
       ((kinds & KIND_PARAM) && !reg->maybe_param))
      changed = true;
   reg->maybe_const |= (kinds & KIND_TABLE) != 0;
   reg->maybe_param |= (kinds & KIND_PARAM) != 0;

   return changed;
}

/* The instructions whose result is what memory holds, not a copy of an operand. */
static bool
result_is_loaded_data(const struct ptx_insn *insn)
{
   static const char *const loads[] = { "ld", "ldu", "atom", "ldmatrix" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(loads); i++) {
      if (!strcmp(insn->opcode, loads[i]))
         return true;
   }

   return false;
}

/* Does the access name a space that is not local memory (a spill)? */
static bool
names_other_space(const struct ptx_insn *insn)
{
   return ptx_nir_insn_names_space(insn, PTX_NIR_GLOBAL) ||
          ptx_nir_insn_names_space(insn, PTX_NIR_SHARED) ||
          ptx_nir_insn_names_space(insn, PTX_NIR_CONST);
}

/* The kinds an instruction gives to the register it writes. */
static unsigned
insn_result_kinds(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  unsigned local_kinds)
{
   unsigned j, kinds = 0;

   /* cvta.param: the address of a parameter, as a generic address. */
   if (!strcmp(insn->opcode, "cvta") &&
       ptx_nir_insn_names_space(insn, PTX_NIR_PARAM))
      kinds |= KIND_PARAM;

   /* What is loaded from local memory may be what was stored there. */
   if (!strcmp(insn->opcode, "ld"))
      return names_other_space(insn) ? 0 : local_kinds;

   if (result_is_loaded_data(insn))
      return 0;

   for (j = 1; j < insn->noperands; j++)
      kinds |= operand_kinds(ctx, &insn->operands[j]);

   return kinds;
}

/*
 * The registers of a function that may hold such an address, to a fixed
 * point.  stmts and scopes are the statements in the order they are lowered
 * and the scope of each (for the objects it names).
 */
void
ptx_nir_mark_constdata_regs(struct ptx_nir_ctx *ctx,
                            const struct ptx_stmt *const *stmts,
                            const struct ptx_nir_scope *const *scopes,
                            unsigned nstmts)
{
   const struct ptx_nir_scope *scope = ctx->scope;
   unsigned local_kinds = 0; /* what a store to local memory has put there */
   bool changed = true;
   unsigned i;

   while (changed) {
      changed = false;

      for (i = 0; i < nstmts; i++) {
         const struct ptx_insn *insn;
         unsigned kinds;

         if (stmts[i]->kind != PTX_STMT_INSN)
            continue;

         insn = &stmts[i]->u.insn;
         ctx->scope = scopes[i];
         if (insn->noperands < 2)
            continue;

         if (!strcmp(insn->opcode, "st")) {
            kinds = names_other_space(insn) ? 0 : operand_kinds(ctx, &insn->operands[1]);
            if ((kinds | local_kinds) != local_kinds) {
               local_kinds |= kinds;
               changed = true;
            }
            continue;
         }

         kinds = insn_result_kinds(ctx, insn, local_kinds);
         if (kinds && mark_dest(ctx, &insn->operands[0], kinds))
            changed = true;
      }
   }

   ctx->scope = scope;
}
