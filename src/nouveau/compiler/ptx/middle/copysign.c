/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/copysign.c: the NIR builder of libnvptx (CloudBSD fork): copysign,
 * the sign of one float on the value of another (PTX ISA, Floating Point
 * Instructions: copysign).
 */

#include "ptx_nir_insns.h"

/*
 * copysign.type d, a, b copies the sign bit of a into the value of b: the
 * result has the magnitude bits of b and the sign bit of a, for the types f32
 * and f64.  A NaN and a zero are taken as the bits they are, so the sign of a
 * NaN or of a negative zero is copied like any other.
 */
bool
ptx_nir_lower_copysign(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_def *sign, *magnitude, *r;
   uint64_t sign_bit;

   if (!ptx_nir_check_form(ctx, insn, 3, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;

   if (!ty.is_float || (ty.bits != 32 && ty.bits != 64)) {
      ptx_nir_fail(ctx, insn->line, "the instruction copysign is supported for "
                            "f32 and f64 only");
      return false;
   }

   sign = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   magnitude = ptx_nir_operand_value(ctx, &insn->operands[2], &ty, insn);
   if (!sign || !magnitude)
      return false;

   sign_bit = 1ull << (ty.bits - 1);
   r = nir_ior(&ctx->b, nir_iand_imm(&ctx->b, sign, sign_bit),
               nir_iand_imm(&ctx->b, magnitude, ~sign_bit));

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
