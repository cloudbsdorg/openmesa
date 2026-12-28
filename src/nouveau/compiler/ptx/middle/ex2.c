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

/* The smallest normal f32 and the scales that bring a denormal into the range of the unit. */
#define F32_MIN_NORMAL 0x1p-126f
#define EX2_SCALE_BELOW -126.0f
#define LG2_SCALE_UP 0x1p24f
#define LG2_SCALE_LOG 24.0f

/*
 * PTX ISA 9.7.3.21 and 9.7.3.20: "By default, subnormal numbers are supported.
 * ex2.ftz.f32 flushes subnormal inputs and results to sign-preserving zero" (lg2
 * says the same), so a program without .ftz needs both.  The unit of the hardware
 * (MUFU) is not relied on to give them: ex2 of x below -126
 * is (2^(x/2))^2, whose last product is the rounding to the denormal grid;
 * lg2 of a denormal is lg2 of 2^24 times it, less 24.  The range is the only
 * thing scaled; the one unit instruction is the one of the ISA.
 */
static nir_def *
ex2_scaled(nir_builder *b, nir_def *x)
{
   nir_def *small = nir_flt(b, x, nir_imm_float(b, EX2_SCALE_BELOW));
   nir_def *y = nir_fexp2(b, nir_bcsel(b, small, nir_fmul_imm(b, x, 0.5f), x));

   return nir_bcsel(b, small, nir_fmul(b, y, y), y);
}

static nir_def *
lg2_scaled(nir_builder *b, nir_def *x)
{
   nir_def *denormal = nir_iand(b, nir_flt(b, nir_fabs(b, x), nir_imm_float(b, F32_MIN_NORMAL)),
                                nir_fneu(b, x, nir_imm_float(b, 0.0f)));
   nir_def *y = nir_flog2(b, nir_bcsel(b, denormal, nir_fmul_imm(b, x, LG2_SCALE_UP), x));

   return nir_bcsel(b, denormal, nir_fadd_imm(b, y, -LG2_SCALE_LOG), y);
}

bool
ptx_nir_lower_exp_log(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool is_exp = !strcmp(insn->opcode, "ex2");
   bool ftz = ptx_nir_has_modifier(insn, "ftz");
   nir_builder *b = &ctx->b;
   uint32_t saved = b->fp_math_ctrl;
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
   b->fp_math_ctrl |= nir_fp_exact;
   if (ftz)
      r = is_exp ? nir_fexp2(b, x) : nir_flog2(b, x);
   else
      r = is_exp ? ex2_scaled(b, x) : lg2_scaled(b, x);
   b->fp_math_ctrl = saved;
   r = ftz ? ptx_nir_flush_denormal(ctx, r, &ty) : r;
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
