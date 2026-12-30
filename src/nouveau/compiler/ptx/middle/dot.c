/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/dot.c: the NIR builder of libnvptx (CloudBSD fork): the dot
 * products of PTX (dp4a).
 */

#include "ptx_nir_private.h"

/*
 * dp4a.atype.btype d, a, b, c: the four byte products of a and b, summed,
 * with c added.  .s32 reads the bytes of an operand as signed and .u32 as
 * unsigned.  NIR has one operation per pair of kinds (sdot, sudot, udot);
 * the mixed pair is one dot product with the operands the other way round,
 * so the builder swaps them rather than carrying a second operation.
 */
bool
ptx_nir_lower_dot(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty_a, ty_b, ty;
   nir_def *a, *b, *c, *r;
   bool a_signed, b_signed;
   nir_op op;

   if (!ptx_nir_require_isa_form(ctx, insn->line, PTX_NIR_ISA_FORM_DP4A))
      return false;
   if (!ptx_nir_check_form(ctx, insn, 4, true))
      return false;

   /* dp4a names the type of its first operand, then of its second. */
   if (insn->nmodifiers != 2 ||
       !ptx_nir_ty_of_modifier(insn->modifiers[0], &ty_a) ||
       !ptx_nir_ty_of_modifier(insn->modifiers[1], &ty_b) ||
       (ty_a.type != PTX_TYPE_S32 && ty_a.type != PTX_TYPE_U32) ||
       (ty_b.type != PTX_TYPE_S32 && ty_b.type != PTX_TYPE_U32)) {
      ptx_nir_fail(ctx, insn->line, "the instruction dp4a takes a 32-bit integer "
                            "type for each of its operands: .s32 or .u32");
      return false;
   }

   a_signed = ty_a.is_signed;
   b_signed = ty_b.is_signed;

   /* The operands and the result are 32-bit values of any kind. */
   ty.bits = 32;
   ty.is_float = false;
   ty.is_signed = false;
   ty.type = PTX_TYPE_B32;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   b = ptx_nir_operand_value(ctx, &insn->operands[2], &ty, insn);
   c = ptx_nir_operand_value(ctx, &insn->operands[3], &ty, insn);
   if (!a || !b || !c)
      return false;

   if (a_signed && b_signed)
      op = nir_op_sdot_4x8_iadd;
   else if (!a_signed && !b_signed)
      op = nir_op_udot_4x8_uadd;
   else {
      op = nir_op_sudot_4x8_iadd;
      if (!a_signed) {
         /* .u32.s32: the dot product is symmetric, so the signed operand is
          * the first one NIR's signed-unsigned operation takes. */
         nir_def *swap = a;

         a = b;
         b = swap;
      }
   }

   r = nir_build_alu3(&ctx->b, op, a, b, c);
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
