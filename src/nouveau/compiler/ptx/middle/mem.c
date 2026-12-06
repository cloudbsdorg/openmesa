/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/mem.c: the NIR builder of libnvptx (CloudBSD fork): ld, st and the
 * state spaces they name.
 */

#include "ptx_nir_private.h"

/* The state space the modifiers of an instruction name. */
static bool
space_of_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const char *verbs, enum ptx_nir_space *space)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_space_of_modifier(insn->modifiers[i], space))
         return true;
   }

   ptx_nir_fail(ctx, insn->line, "the instruction %s does not name the state space "
                         "it %s", insn->opcode, verbs);
   return false;
}

/*
 * The .param object of a call (or the parameter of an inlined function) that
 * an address names, or NULL: the address of a kernel parameter names none.
 */
const struct ptx_nir_symbol *
ptx_nir_param_object(struct ptx_nir_ctx *ctx, const struct ptx_operand *base)
{
   const struct ptx_nir_symbol *sym;

   if (!base || base->kind != PTX_OPERAND_SYMBOL)
      return NULL;

   sym = ctx->aliases ? ptx_nir_hash_find(ctx->aliases, base->name) : NULL;
   if (!sym)
      sym = ptx_nir_scope_find(ctx->scope ? ctx->scope : ctx->symbols, base->name);

   return sym && sym->is_param ? sym : NULL;
}

/*
 * ld: the read of a value.  st: the write of a value.
 *
 * A load and a store are the same instruction with the operands the other
 * way round: a load reads the address in its second operand and writes the
 * value in its first, a store writes the address in its first operand and
 * reads the value in its second.
 */
bool
ptx_nir_lower_mem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   enum ptx_nir_space space;
   bool is_load = !strcmp(insn->opcode, "ld");
   unsigned addr_operand = is_load ? 1 : 0;
   const char *verb = is_load ? "read" : "write";
   const char *verbs = is_load ? "reads" : "writes";
   nir_def *addr, *value;

   if (!ptx_nir_check_form(ctx, insn, 2, is_load) || !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !space_of_insn(ctx, insn, verbs, &space))
      return false;

   if (insn->operands[addr_operand].kind != PTX_OPERAND_ADDRESS) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not %s an address",
                   insn->opcode, verb);
      return false;
   }

   /* CloudBSD fork: a parameter of a call is an object of local memory. */
   if (space == PTX_NIR_PARAM &&
       ptx_nir_param_object(ctx, insn->operands[addr_operand].base))
      space = PTX_NIR_LOCAL;

   addr = ptx_nir_address_value(ctx, &insn->operands[addr_operand], insn);
   if (!addr)
      return false;

   if (is_load) {
      value = nir_load_deref(&ctx->b, ptx_nir_deref_of_address(ctx, space, addr, &ty));
      return ptx_nir_store_to_reg(ctx, insn->operands[0].name, value, insn->line);
   }

   value = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!value)
      return false;

   /*
    * CloudBSD fork: the parameters of a kernel are the ones of the launch:
    * they are read only.  The builder refuses the store with the line of
    * the instruction, which the lowering cannot give: the NIR it lowers
    * does not carry the line of the statement it came from.
    */
   if (space == PTX_NIR_PARAM) {
      ptx_nir_fail(ctx, insn->line, "a store to the parameter space is not supported "
                            "yet");
      return false;
   }

   nir_store_deref(&ctx->b, ptx_nir_deref_of_address(ctx, space, addr, &ty), value, 1);
   return true;
}
