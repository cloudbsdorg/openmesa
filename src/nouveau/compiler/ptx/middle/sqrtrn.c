/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/sqrtrn.c: sqrt.rn.f32 of PTX as NIR (CloudBSD fork).
 *
 * The PTX ISA (9.7.3.15) says sqrt.rn.f32 is the square root rounded to
 * nearest even, for every input.  The hardware unit gives an approximation
 * (sqrt.approx: relative error 2^-23; rsqrt.approx: 2^-22.9), so the
 * correctly rounded root is built from it, branch free:
 *
 *   1. x = m * 2^(2k) with m in [1, 4): a denormal is first multiplied by
 *      2^24 (exact, an even power of two), the exponent is made even, and
 *      the root s = sqrt(m) * 2^k is a normal number for every input.
 *   2. y = the approximation of 1/sqrt(m), taken from the unit; g = m*y and
 *      h = y/2 are refined with fused multiply-adds (Markstein): one step of
 *      the coupled iteration, then the last correction g + (m - g*g) * h.
 *      This gives g within an ulp of s.
 *   3. The last ulp is decided exactly, with no rounding at all: m, g and
 *      the two midpoints around g are integers of 2^-23 and 2^-24, so
 *      comparing m with the squares of the midpoints is a comparison of
 *      integers of at most 52 bits.  A midpoint is never the root of a float
 *      (its square has an odd last bit that m has not), so there is no tie.
 *      The result is correct whenever g is within an ulp, however far off
 *      the approximation of the unit was (the test measures how far).
 *   4. The exponent goes back with an integer add; zeros, infinity, NaN and
 *      the negative numbers are selected last.
 */

#include "ptx_nir.h"

#include "nir_builder.h"

#define IMM(v) nir_imm_int(b, (int32_t)(v))
#define FIMM(v) nir_imm_float(b, (v))

/* The bits of a 32-bit float. */
enum { F32_EXP_SHIFT = 23, F32_MANT_MASK = 0x007fffff, F32_HIDDEN = 0x00800000, F32_ONE = 0x3f800000,
       F32_INF = 0x7f800000, F32_ABS = 0x7fffffff, F32_BIAS = 127,
       DENORMAL_SHIFT = 24, F32_QNAN = 0x7fffffff };

#define F32_SIGN 0x80000000u

/* The bits of the root in [1, 2] are those of the integer G (in units of 2^-23) plus this. */
#define ROOT_BASE 0x3f000000

/* The default approximation of 1/sqrt: the unit of the hardware (nir_frsq). */
static nir_def *
default_rsq(nir_builder *b, nir_def *x, void *data)
{
   return nir_frsq(b, x);
}

/* x = m * 2^(2k): m (as the integer of 2^-23, in [2^23, 2^25)) and k. */
static void
split_even(nir_builder *b, nir_def *ua, nir_def **mi, nir_def **k)
{
   nir_def *den = nir_ult(b, ua, IMM(F32_HIDDEN));
   nir_def *norm = nir_bcsel(b, den, nir_fmul(b, ua, FIMM(0x1p24f)), ua);
   nir_def *e = nir_iadd_imm(b, nir_ushr_imm(b, norm, F32_EXP_SHIFT), -F32_BIAS);
   nir_def *odd, *mant;

   e = nir_isub(b, e, nir_bcsel(b, den, IMM(DENORMAL_SHIFT), IMM(0)));
   odd = nir_iand_imm(b, e, 1);
   mant = nir_ior_imm(b, nir_iand_imm(b, norm, F32_MANT_MASK), F32_HIDDEN);
   *mi = nir_ishl(b, mant, odd);
   *k = nir_ishr_imm(b, e, 1);
}

/* The float m in [1, 4) of its integer of 2^-23. */
static nir_def *
float_of_mantissa(nir_builder *b, nir_def *mi)
{
   nir_def *two = nir_uge_imm(b, mi, 2 * F32_HIDDEN);
   nir_def *bits = nir_iadd_imm(b, nir_iand_imm(b, nir_bcsel(b, two, nir_ushr_imm(b, mi, 1), mi), F32_MANT_MASK),
                                F32_ONE);

   /* [2, 4): the exponent is one more than that of the mantissa */
   return nir_bcsel(b, two, nir_iadd_imm(b, bits, F32_HIDDEN), bits);
}

/* g within an ulp of sqrt(m), from the approximation y of 1/sqrt(m). */
static nir_def *
refine(nir_builder *b, nir_def *m, nir_def *y)
{
   nir_def *g0 = nir_fmul(b, m, y);
   nir_def *h0 = nir_fmul(b, y, FIMM(0.5f));
   nir_def *r0 = nir_ffma(b, nir_fneg(b, g0), h0, FIMM(0.5f));
   nir_def *g1 = nir_ffma(b, g0, r0, g0);
   nir_def *h1 = nir_ffma(b, h0, r0, h0);
   nir_def *d = nir_ffma(b, nir_fneg(b, g1), g1, m);

   return nir_ffma(b, d, h1, g1);
}

/* The square of an odd-or-even integer of at most 26 bits, as a 64-bit integer. */
static nir_def *
square64(nir_builder *b, nir_def *v)
{
   return nir_umul_2x32_64(b, v, v);
}

/* The integer of 2^-23 of the correctly rounded root, given g near it and m as an integer. */
static nir_def *
decide(nir_builder *b, nir_def *g, nir_def *mi)
{
   nir_def *gi = nir_isub(b, g, IMM(ROOT_BASE));
   nir_def *two_g = nir_ishl_imm(b, gi, 1);
   nir_def *m64 = nir_ishl_imm(b, nir_u2u64(b, mi), 25);
   nir_def *below = nir_ult(b, m64, square64(b, nir_iadd_imm(b, two_g, -1)));
   nir_def *above = nir_ult(b, square64(b, nir_iadd_imm(b, two_g, 1)), m64);

   return nir_iadd(b, nir_isub(b, gi, nir_b2i32(b, below)), nir_b2i32(b, above));
}

nir_def *
ptx_nir_sqrt_rn_f32(nir_builder *b, nir_def *x, ptx_rcp_fn rsq, void *data)
{
   uint32_t saved = b->fp_math_ctrl;
   nir_def *ua, *sign, *mi, *k, *m, *root, *res;
   nir_def *is_nan, *is_zero, *is_inf;

   if (!rsq)
      rsq = default_rsq;

   /* Every operation is exact: nothing may be reassociated or fused. */
   b->fp_math_ctrl = nir_fp_no_fast_math;

   ua = nir_iand(b, x, IMM(F32_ABS));
   sign = nir_iand(b, x, IMM(F32_SIGN));
   split_even(b, ua, &mi, &k);
   m = float_of_mantissa(b, mi);
   root = nir_iadd(b, nir_iadd_imm(b, decide(b, refine(b, m, rsq(b, m, data)), mi), ROOT_BASE),
                   nir_ishl_imm(b, k, F32_EXP_SHIFT));

   is_nan = nir_ior(b, nir_ult(b, IMM(F32_INF), ua), nir_iand(b, nir_ine_imm(b, sign, 0), nir_ine_imm(b, ua, 0)));
   is_zero = nir_ieq_imm(b, ua, 0);
   is_inf = nir_ieq_imm(b, ua, F32_INF);
   res = nir_bcsel(b, is_zero, x, root);
   res = nir_bcsel(b, is_inf, IMM(F32_INF), res);
   res = nir_bcsel(b, is_nan, IMM(F32_QNAN), res);
   b->fp_math_ctrl = saved;
   return res;
}
