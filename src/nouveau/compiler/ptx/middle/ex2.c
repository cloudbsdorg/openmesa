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
/* rsqrt of a denormal: 2^12 times the root of 2^24 times it. */
#define RSQ_SCALE_LOG 0x1p12f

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

/*
 * lg2 and rsqrt of a denormal (a number below 2^-126 that is not zero): the unit takes 2^24 times it, and the result is put
 * back: lg2 less 24, rsqrt times 2^12 (the root of 2^24).
 */
static nir_def *
denormal_scaled(nir_builder *b, nir_def *x, bool rsqrt)
{
   nir_def *denormal = nir_iand(b, nir_flt(b, nir_fabs(b, x), nir_imm_float(b, F32_MIN_NORMAL)),
                                nir_fneu(b, x, nir_imm_float(b, 0.0f)));
   nir_def *in = nir_bcsel(b, denormal, nir_fmul_imm(b, x, LG2_SCALE_UP), x);
   nir_def *y = rsqrt ? nir_frsq(b, in) : nir_flog2(b, in);

   return nir_bcsel(b, denormal, rsqrt ? nir_fmul_imm(b, y, RSQ_SCALE_LOG) : nir_fadd_imm(b, y, -LG2_SCALE_LOG), y);
}

/* The result of the unit for the instruction: ex2, lg2 or rsqrt, scaled unless the form flushes. */
static nir_def *
unit_result(nir_builder *b, const struct ptx_insn *insn, nir_def *x, bool ftz)
{
   bool is_exp = !strcmp(insn->opcode, "ex2"), is_rsq = !strcmp(insn->opcode, "rsqrt");

   if (ftz)
      return is_exp ? nir_fexp2(b, x) : is_rsq ? nir_frsq(b, x) : nir_flog2(b, x);
   return is_exp ? ex2_scaled(b, x) : denormal_scaled(b, x, is_rsq);
}

/* The instructions of the approximations take f32 and .approx, and no .rn. */
static bool
approx_f32_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_ty *ty)
{
   if (ty->type != PTX_TYPE_F32) {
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
   return true;
}

bool
ptx_nir_lower_exp_log(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool ftz = ptx_nir_has_modifier(insn, "ftz");
   nir_builder *b = &ctx->b;
   uint32_t saved = b->fp_math_ctrl;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;
   if (!approx_f32_form(ctx, insn, &ty))
      return false;

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;
   x = ftz ? ptx_nir_flush_denormal(ctx, x, &ty) : x;
   b->fp_math_ctrl |= nir_fp_exact;
   r = unit_result(b, insn, x, ftz);
   b->fp_math_ctrl = saved;
   r = ftz ? ptx_nir_flush_denormal(ctx, r, &ty) : r;
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/*
 * sin.approx{.ftz}.f32 and cos.approx{.ftz}.f32: the fast sine and cosine
 * (PTX ISA: maximum absolute error 2^-20.9 for an input in [-100 pi, 100 pi]).
 * From sm_70 the hardware sine and cosine take the angle in turns and are
 * exact only near zero, so the angle is brought into [-pi, pi] first:
 * n = round(x / 2 pi), f = x - n 2 pi, then f / 2 pi turns go to the NIR
 * operation of turns.  2 pi is split in two f32 parts and both products are
 * fused multiply-adds (nir_fp_exact keeps them fused): the product n * TWO_PI_HI
 * is not exact in f32 for a large n, only inside the fused operation, so the
 * accuracy relies on the fusion.  Below sm_70 the operation of radians is
 * used and the backend reduces the range.  A NaN or an infinity gives a NaN,
 * as the ISA says.  Only .approx exists for f32.
 */
#define TWO_PI_HI 6.28318548202514648f   /* 2 pi rounded to f32 */
#define TWO_PI_LO -1.74845553e-7f        /* 2 pi less TWO_PI_HI, as an f32 */
#define ONE_OVER_TWO_PI 0.159154943091895336f
#define FIRST_UNIT_WITH_TURNS 70

bool
ptx_nir_lower_sincos(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool ftz = ptx_nir_has_modifier(insn, "ftz"), is_sin = !strcmp(insn->opcode, "sin");
   bool turns;
   nir_builder *b = &ctx->b;
   uint32_t saved = b->fp_math_ctrl;
   nir_def *x, *r;
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;
   if (!approx_f32_form(ctx, insn, &ty))
      return false;

   /* A module with no target takes the old unit: the parser refuses one, but it must fail safe. */
   turns = ctx->module->ntargets > 0;
   for (i = 0; i < ctx->module->ntargets; i++)
      turns = turns && ctx->module->targets[i].sm >= FIRST_UNIT_WITH_TURNS;

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;
   x = ftz ? ptx_nir_flush_denormal(ctx, x, &ty) : x;
   b->fp_math_ctrl |= nir_fp_exact;
   if (turns) {
      nir_def *n = nir_fround_even(b, nir_fmul_imm(b, x, ONE_OVER_TWO_PI));
      nir_def *f = nir_ffma(b, nir_fneg(b, n), nir_imm_float(b, TWO_PI_HI), x);

      f = nir_ffma(b, nir_fneg(b, n), nir_imm_float(b, TWO_PI_LO), f);
      f = nir_fmul_imm(b, f, ONE_OVER_TWO_PI);
      r = is_sin ? nir_fsin_normalized_2_pi(b, f) : nir_fcos_normalized_2_pi(b, f);
   } else {
      r = is_sin ? nir_fsin(b, x) : nir_fcos(b, x);
   }
   b->fp_math_ctrl = saved;
   r = ftz ? ptx_nir_flush_denormal(ctx, r, &ty) : r;
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/*
 * tanh.approx is refused with its reason (#3068): the code generator (NAK) has no operation for the unit that gives the hyperbolic tangent
 * and aborts on a NIR ftanh, so no path from valid PTX may reach it.
 */
bool
ptx_nir_lower_tanh(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   ptx_nir_fail(ctx, insn->line, "the instruction tanh.approx is not supported yet: the code generator (NAK) has no operation for the "
                         "tanh of the unit");
   return false;
}
