/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/sqrt.c: the NIR builder of libnvptx (CloudBSD fork): sqrt, the
 * square root of the ISA (9.7.3.15).
 */

#include "ptx_nir_insns.h"

/*
 * sqrt.  The ISA has two forms: .rn is the square root rounded to nearest
 * even: for f32 the unit of the hardware gives an approximation only (NIR's
 * fsqrt is MUFU.SQRT), so the rounded root is built from it (sqrtrn.c), and .approx
 * is the square root the hardware gives, which has no operation in NIR and is
 * refused; .ftz is a form of both: it flushes the denormals of the operand
 * and of the result, before and after.  The square root of a negative number
 * is NaN, as the ISA says.
 */
bool
ptx_nir_lower_sqrt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool ftz;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;

   if (ty.type != PTX_TYPE_F32 && ty.type != PTX_TYPE_F64) {
      ptx_nir_fail(ctx, insn->line, "the instruction sqrt is supported for f32 "
                            "and f64 only");
      return false;
   }
   if (ptx_nir_has_modifier(insn, "ftz") && ty.type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "sqrt.ftz exists for f32 only, not for "
                            ".%s: drop .ftz", ptx_type_name(ty.type));
      return false;
   }
   if (ptx_nir_has_modifier(insn, "approx")) {
      ptx_nir_fail(ctx, insn->line, "the instruction sqrt.approx is not "
                            "supported yet: write sqrt.rn");
      return false;
   }
   if (!ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "sqrt needs a form: .rn (the square root "
                            "rounded to nearest even)");
      return false;
   }

   ftz = ptx_nir_has_modifier(insn, "ftz");

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   if (ftz)
      x = ptx_nir_flush_denormal(ctx, x, &ty);

   /* CloudBSD fork: the unit gives an approximation: the rounded root is built from it (sqrtrn.c) */
   r = ty.type == PTX_TYPE_F32 ? ptx_nir_sqrt_rn_f32(&ctx->b, x, NULL, NULL) : nir_fsqrt(&ctx->b, x);

   if (ftz)
      r = ptx_nir_flush_denormal(ctx, r, &ty);

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
