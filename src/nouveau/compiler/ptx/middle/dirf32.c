/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/dirf32.c: div, rcp and sqrt of f32 rounded toward zero, toward minus infinity and toward plus infinity (CloudBSD fork, Track #3063).
 *
 * The result to nearest even is built already (div.c, sqrtrn.c), correct for every input.  A directed result is that value moved by one
 * ulp, or not moved: the exact value lies within half an ulp of it, so on which side of it the exact value is says everything.  The
 * side is the sign of the remainder
 *
 *     rem = |a| - |d| * |q|          (the quotient)      rem = |x| - |q| * |q|          (the root)
 *
 * which is computed in f64 with one fused multiply-add: the operands are f32, so their product has 48 bits and the remainder is exact in
 * f64, and the sign of a fused result is the sign of the exact one in any case.  rem > 0 says the exact magnitude is above |q|, rem < 0
 * below it.  The magnitude moves by one unit of the bits (the next float up or down, across the powers of two, the denormals, zero and
 * the largest number, and an overflowed quotient comes back to the largest finite number) when the mode rounds that way:
 *
 *   - up, away from zero: .rp for a positive result, .rm for a negative one: one more when rem > 0;
 *   - down, toward zero: .rz, and .rp for a negative result, .rm for a positive one: one less when rem < 0.
 *
 * A NaN remainder (an infinity, a zero divisor, an infinite quotient) compares false both ways and leaves the value where it is, which is
 * right for every special operand.  .ftz flushes the denormals of the operands before and of the result after, as the instructions do.
 */

#include "ptx_nir.h"

#include "nir_builder.h"

#define IMM(v) nir_imm_int(b, (int32_t)(v))

#define F32_MAG 0x7fffffffu
#define F32_SIGN 0x80000000u
#define F32_MIN_NORMAL_BITS 0x00800000u
#define F32_ONE_BITS 0x3f800000u

/* The denormals of an f32 (its bits) flushed to the zero of their sign. */
static nir_def *
flush(nir_builder *b, nir_def *x)
{
   nir_def *denormal = nir_ult(b, nir_iand_imm(b, x, F32_MAG), IMM(F32_MIN_NORMAL_BITS));

   return nir_bcsel(b, denormal, nir_iand_imm(b, x, F32_SIGN), x);
}

/* q (the result to nearest) moved by the mode, given the f64 magnitudes of the factors of the remainder |a| - |p| * |q|. */
static nir_def *
move(nir_builder *b, nir_def *q, nir_def *a64, nir_def *p64, enum ptx_round mode, bool root)
{
   nir_def *q64 = nir_fabs(b, nir_f2f64(b, q));
   nir_def *rem = nir_ffma(b, nir_fneg(b, root ? q64 : p64), q64, a64);
   nir_def *sign = nir_iand_imm(b, q, F32_SIGN);
   nir_def *neg = root ? nir_imm_false(b) : nir_ine_imm(b, sign, 0);
   nir_def *up, *down, *mag;

   ptx_nir_round_dirs(b, mode, neg, &up, &down);
   up = nir_iand(b, up, nir_flt(b, nir_imm_double(b, 0.0), rem));
   down = nir_iand(b, down, nir_flt(b, rem, nir_imm_double(b, 0.0)));
   mag = nir_isub(b, nir_iadd(b, nir_iand_imm(b, q, F32_MAG), nir_b2i32(b, up)), nir_b2i32(b, down));
   return nir_ior(b, mag, sign);
}

nir_def *
ptx_nir_div_f32_directed(nir_builder *b, nir_def *a, nir_def *d, enum ptx_round mode, bool ftz)
{
   uint32_t saved = b->fp_math_ctrl;
   nir_def *q, *res;

   b->fp_math_ctrl = nir_fp_no_fast_math;
   if (ftz) {
      a = flush(b, a);
      d = flush(b, d);
   }
   q = ptx_nir_div_rn_f32(b, a, d, NULL, NULL);
   res = move(b, q, nir_fabs(b, nir_f2f64(b, a)), nir_fabs(b, nir_f2f64(b, d)), mode, false);
   b->fp_math_ctrl = saved;
   return ftz ? flush(b, res) : res;
}

nir_def *
ptx_nir_rcp_f32_directed(nir_builder *b, nir_def *x, enum ptx_round mode, bool ftz)
{
   return ptx_nir_div_f32_directed(b, nir_imm_int(b, F32_ONE_BITS), x, mode, ftz);
}

nir_def *
ptx_nir_sqrt_f32_directed(nir_builder *b, nir_def *x, enum ptx_round mode, bool ftz)
{
   uint32_t saved = b->fp_math_ctrl;
   nir_def *s, *res;

   b->fp_math_ctrl = nir_fp_no_fast_math;
   if (ftz)
      x = flush(b, x);
   s = ptx_nir_sqrt_rn_f32(b, x, NULL, NULL);
   res = move(b, s, nir_fabs(b, nir_f2f64(b, x)), NULL, mode, true);
   b->fp_math_ctrl = saved;
   return ftz ? flush(b, res) : res;
}
