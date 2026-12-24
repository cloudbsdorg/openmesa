/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constaddr.c: the NIR builder of libnvptx (CloudBSD fork): the
 * check of an address that may be the address of an initialized object.
 *
 * The data of an initialized object (.const, or .global with an initializer)
 * is in the constant buffer of the launch, and the address of the object is
 * an offset into it.  The builder follows that address while it can (a mov,
 * a cvta and an add keep it, mem.c and arith.c) and reads the data from the
 * constant buffer.  When it can no longer follow it (the address went through
 * a select, a join, an operation that does not keep it), an access through it
 * is refused here: the access would read global memory at an offset, the
 * wrong memory, and the kernel would run with a wrong value.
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

/*
 * May the base register hold the address of an initialized object without
 * the builder knowing it at this point?  (ctx->regs: maybe_const is found for
 * the whole function before it is lowered, body.c.)  False, and a diagnostic,
 * when an access through it must be refused.
 */
bool
ptx_nir_check_constdata_address(struct ptx_nir_ctx *ctx,
                                const struct ptx_operand *base,
                                const struct ptx_insn *insn)
{
   const struct ptx_nir_reg *reg;

   if (!base || base->kind != PTX_OPERAND_REG || ptx_nir_insn_names_space(insn, PTX_NIR_CONST))
      return true;

   reg = ptx_nir_find_reg(ctx, base->name);
   if (!reg || !reg->maybe_const || reg->space != PTX_NIR_NSPACES)
      return true;

   ptx_nir_fail(ctx, insn->line, "the address %s may be the address of an "
                         "initialized object, which is constant data, and the "
                         "builder does not know here which one: an access "
                         "through it would read the wrong memory.  Use the "
                         "address the object gives (mov, cvta and add of an "
                         "offset keep it), or read the table with ld.const",
                base->name);
   return false;
}

/*
 * A value that may be the address of an initialized object, stored where the
 * builder cannot follow it: to memory other than local memory, or to a
 * parameter of a call or of a return (the function that is called is built at
 * the call, and it reads the parameter back as memory).  Local memory is
 * followed (the spill map of joins.c) and what is loaded from it is marked by
 * the pass of body.c.  False, and a diagnostic, when the store is refused.
 */
bool
ptx_nir_check_constdata_store(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                              const struct ptx_operand *value,
                              const struct ptx_operand *addr_base,
                              enum ptx_nir_space space)
{
   const struct ptx_nir_reg *reg;

   if (!value || value->kind != PTX_OPERAND_REG)
      return true;
   if (space == PTX_NIR_LOCAL && !ptx_nir_param_object(ctx, addr_base))
      return true;

   reg = ptx_nir_find_reg(ctx, value->name);
   if (!reg || !reg->maybe_const)
      return true;

   ptx_nir_fail(ctx, insn->line, "the register %s may hold the address of an "
                         "initialized object, which is constant data: it cannot "
                         "be stored to memory other than local memory, nor "
                         "passed to a function or returned from one, where the "
                         "builder does not follow it",
                value->name);
   return false;
}
