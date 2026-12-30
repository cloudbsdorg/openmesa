/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/sqrt64.c: sqrt.rn, sqrt.rz, sqrt.rm and sqrt.rp of f64 as NIR (CloudBSD fork, Track #3063).
 *
 * The PTX ISA says sqrt.rnd.f64 is the IEEE square root with the named rounding, for every input.  NIR's fsqrt on a double is lowered
 * (nir_lower_double_ops, lower_sqrt_rsq) from a single precision approximation by one Goldschmidt and one Newton step: close, but not
 * the rounded root.  Here the root is built from fused multiply-adds, branch free, in the way sqrtrn.c builds the f32 one:
 *
 *   1. x is split into a mantissa m in [1, 2) and an exponent e (a denormal is first multiplied by 2^54, which is exact).  An odd e
 *      moves one factor of two into the mantissa: m2 = 2m in [2, 4), e = e - 1.  The root is sqrt(m2) * 2^(e/2) with sqrt(m2) in [1, 2).
 *   2. g = the approximation of sqrt(m2): a Goldschmidt step and a Newton step from the approximation of 1/sqrt(m2) (any approximation
 *      within a few percent leads to a g within an ulp of the root).
 *   3. The exact remainder r = m2 - g*g (fused, exact for a g within an ulp) decides the rounding to nearest: the root is at or above
 *      g + u/2 when r > g*u, at or below g - u/2 when r <= -g*u (u is the ulp of g; g and the exact remainder are integer multiples of
 *      u and u*u, so the comparison is an integer one and has no ties).  g moves by one ulp accordingly.
 *   4. The other modes move that nearest value by one more ulp when the exact remainder of it says that the root is beyond it on the
 *      side the mode rounds to.
 *   5. The exponent goes back with an integer add: the root of a finite positive number is always normal.
 *   6. The special operands are selected last: the root of a negative number (not -0) is NaN, of +-0 is itself, of +inf is +inf.
 */

#include "ptx_nir.h"

#include "nir_builder.h"

#define IMM(v) nir_imm_int(b, (int32_t)(v))
#define IMM64(v) nir_imm_int64(b, (int64_t)(v))
#define DIMM(v) nir_imm_double(b, (v))

#define F64_FIELD_SHIFT 52
#define F64_EXP_SHIFT 20
#define F64_BIAS 1023
#define F64_MANT_HI 0x000fffffu
#define F64_ONE_HI 0x3ff00000u
#define F64_TWO_HI 0x40000000u
#define F64_SIGN_HI 0x80000000u
#define F64_NAN_BITS 0x7ff8000000000000ull

static nir_def *
default_rsq(nir_builder *b, nir_def *x, void *data)
{
   return nir_frsq(b, x);
}

/*
 * The root of m2 in [1, 4) (a double in [1, 2] comes out, as bits): g from the approximation of 1/sqrt, a Goldschmidt step and a Newton
 * step, the rounding to nearest by the exact remainder, and the other modes by one more ulp when the remainder of that value says so.
 */
static nir_def *
sqrt_root(nir_builder *b, nir_def *m2, enum ptx_round mode, ptx_rcp_fn rsq, void *data)
{
   nir_def *y0, *h0, *g0, *r0, *g1, *h1, *r1, *g2, *g, *wide, *u_up, *r, *up, *dn, *gs, *r3;

   y0 = rsq(b, m2, data);
   h0 = nir_fmul(b, DIMM(0.5), y0);
   g0 = nir_fmul(b, m2, y0);
   r0 = nir_ffma(b, nir_fneg(b, h0), g0, DIMM(0.5));
   g1 = nir_ffma(b, g0, r0, g0);
   h1 = nir_ffma(b, h0, r0, h0);
   r1 = nir_ffma(b, nir_fneg(b, g1), g1, m2);
   g2 = nir_ffma(b, h1, r1, g1);
   g = nir_fmax(b, g2, DIMM(1.0));

   /* The ulp above g (2^-52, twice that from 2 on) and below it (2^-52: g is at least 1 and a root below 2 is above 1). */
   wide = nir_fge(b, g, DIMM(2.0));
   u_up = nir_bcsel(b, wide, DIMM(0x1p-51), DIMM(0x1p-52));

   /* Round to nearest: move g by one ulp when the root is at least half an ulp beyond it.  The tests are integer ones. */
   r = nir_ffma(b, nir_fneg(b, g), g, m2);
   up = nir_flt(b, nir_fmul(b, g, u_up), r);
   dn = nir_fge(b, nir_fneg(b, nir_fmul(b, g, DIMM(0x1p-52))), r);
   gs = nir_iadd(b, g, nir_b2i64(b, up));
   gs = nir_isub(b, gs, nir_b2i64(b, dn));

   /* The other modes: one more ulp when the exact remainder of the nearest value says the root is beyond it. */
   r3 = nir_ffma(b, nir_fneg(b, gs), gs, m2);
   switch (mode) {
   case PTX_ROUND_RP:
      return nir_iadd(b, gs, nir_b2i64(b, nir_flt(b, DIMM(0.0), r3)));
   case PTX_ROUND_RN:
      return gs;
   default: /* .rz and .rm: toward zero for a positive root */
      return nir_isub(b, gs, nir_b2i64(b, nir_flt(b, r3, DIMM(0.0))));
   }
}

static nir_def *
sqrt_f64_long(nir_builder *b, nir_def *x, enum ptx_round mode, ptx_rcp_fn rsq, void *data)
{
   nir_def *ax, *x_nan, *x_zero, *x_inf, *negative, *odd, *m2, *eh, *gf, *res;
   struct ptx_nir_f64_parts p;

   if (!rsq)
      rsq = default_rsq;

   ax = nir_fabs(b, x);
   x_nan = nir_fneu(b, x, x);
   x_zero = nir_feq(b, ax, DIMM(0.0));
   x_inf = nir_feq(b, ax, nir_imm_double(b, INFINITY));
   negative = nir_iand(b, nir_ine(b, nir_iand(b, nir_unpack_64_2x32_split_y(b, x), IMM(F64_SIGN_HI)), IMM(0)),
                       nir_inot(b, x_zero));

   p = ptx_nir_f64_split(b, ax);
   odd = nir_ine(b, nir_iand_imm(b, p.ea, 1), IMM(0));
   m2 = nir_bcsel(b, odd, nir_fadd(b, p.mant, p.mant), p.mant);
   eh = nir_ishr_imm(b, p.ea, 1);

   gf = sqrt_root(b, m2, mode, rsq, data);
   res = nir_iadd(b, gf, nir_ishl_imm(b, nir_i2i64(b, eh), F64_FIELD_SHIFT));

   /* The special operands. */
   res = nir_bcsel(b, x_inf, x, res);
   res = nir_bcsel(b, x_zero, x, res);
   return nir_bcsel(b, nir_ior(b, x_nan, negative), IMM64(F64_NAN_BITS), res);
}

/* The short path: x a positive normal number well inside the range (ptx_nir_f64_window), no denormal to scale, no special operand. */
static nir_def *
sqrt_f64_short(nir_builder *b, nir_def *x, enum ptx_round mode, ptx_rcp_fn rsq, void *data)
{
   nir_def *hi = nir_unpack_64_2x32_split_y(b, x);
   nir_def *t = nir_iadd_imm(b, nir_ushr_imm(b, hi, F64_EXP_SHIFT), -F64_BIAS);
   nir_def *odd = nir_ine(b, nir_iand_imm(b, t, 1), IMM(0));
   nir_def *mhi = nir_ior(b, nir_iand(b, hi, IMM(F64_MANT_HI)), nir_bcsel(b, odd, IMM(F64_TWO_HI), IMM(F64_ONE_HI)));
   nir_def *m2 = nir_pack_64_2x32_split(b, nir_unpack_64_2x32_split_x(b, x), mhi);
   nir_def *gf;

   if (!rsq)
      rsq = ptx_nir_short_rsq;
   gf = sqrt_root(b, m2, mode, rsq, data);
   return nir_iadd(b, gf, nir_ishl_imm(b, nir_i2i64(b, nir_ishr_imm(b, t, 1)), F64_FIELD_SHIFT));
}

struct sqrt_args {
   nir_def *x;
   enum ptx_round mode;
   ptx_rcp_fn rsq;
   void *data;
};

static nir_def *
sqrt_short_arm(nir_builder *b, const void *p)
{
   const struct sqrt_args *a = p;

   return sqrt_f64_short(b, a->x, a->mode, a->rsq, a->data);
}

static nir_def *
sqrt_long_arm(nir_builder *b, const void *p)
{
   const struct sqrt_args *a = p;

   return sqrt_f64_long(b, a->x, a->mode, a->rsq, a->data);
}

nir_def *
ptx_nir_sqrt_f64(nir_builder *b, nir_def *x, enum ptx_round mode, ptx_rcp_fn rsq, void *data)
{
   const struct sqrt_args args = { x, mode, rsq, data };
   enum ptx_f64_path path = ptx_nir_f64_path();
   uint32_t saved = b->fp_math_ctrl;
   nir_def *res;

   /* Every operation is exact or meant: nothing may be reassociated or fused. */
   b->fp_math_ctrl = nir_fp_no_fast_math;
   if (path == PTX_F64_PATH_LONG)
      res = sqrt_f64_long(b, x, mode, rsq, data);
   else if (path == PTX_F64_PATH_SHORT)
      res = sqrt_f64_short(b, x, mode, rsq, data);
   else
      res = ptx_nir_f64_branch(b, ptx_nir_f64_window(b, nir_unpack_64_2x32_split_y(b, x)), sqrt_short_arm, sqrt_long_arm, &args);
   b->fp_math_ctrl = saved;
   return res;
}
