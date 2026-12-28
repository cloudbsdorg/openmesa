/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ex2.c: the NIR builder of libnvptx (CloudBSD fork): ex2 and lg2, the
 * base-2 exponential and logarithm of an f32.
 *
 * PTX ISA, ex2.approx{.ftz}.f32 d, a and lg2.approx{.ftz}.f32 d, a: the fast
 * approximations of 2^a and of log2(a), which are the instructions MUFU.EX2
 * and MUFU.LG2 of the hardware (NIR's fexp2 and flog2 are those in NAK).
 * Only the .approx form exists for f32, and it is the only one built; .ftz
 * flushes a denormal input and a denormal result to the zero of its sign.
 * The special values of the ISA (2^-inf is 0, 2^+-0 is 1, 2^inf is inf, a
 * NaN is a NaN; the log of a negative number is NaN, of +-0 is -inf) are the
 * ones of the hardware and the host.
 */

#include "ptx_nir_insns.h"

bool
ptx_nir_lower_exp_log(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool is_exp = !strcmp(insn->opcode, "ex2");
   bool ftz = ptx_nir_has_modifier(insn, "ftz");
   nir_builder *b = &ctx->b;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;
   if (ty.type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s is supported for f32 only", insn->opcode);
      return false;
   }
   if (ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "the modifier rn of the instruction %s is not a form of "
                            "the approximation: write .approx", insn->opcode);
      return false;
   }
   if (!ptx_nir_has_modifier(insn, "approx")) {
      ptx_nir_fail(ctx, insn->line, "%s.f32 needs the form .approx: it is the fast approximation",
                   insn->opcode);
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;
   x = ftz ? ptx_nir_flush_denormal(ctx, x, &ty) : x;
   r = is_exp ? nir_fexp2(b, x) : nir_flog2(b, x);
   r = ftz ? ptx_nir_flush_denormal(ctx, r, &ty) : r;
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
