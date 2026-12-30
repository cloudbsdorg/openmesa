/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/div64.c: div.rn, div.rz, div.rm and div.rp of f64 as NIR (CloudBSD fork, Track #3063).
 *
 * The PTX ISA says div.rnd.f64 is IEEE 754 division with the named rounding, for every input: zeros, denormals, infinities and NaN
 * included.  NIR's fdiv on a double is lowered (nir_lower_double_ops, lower_fdiv: a times the reciprocal, the reciprocal flushed to
 * zero below 2^-1022) to a quotient that is wrong in the last bit for ordinary operands and wrong altogether when 1/b is subnormal.
 * Here the quotient is built from fused multiply-adds, branch free, in the way div.c builds the f32 one:
 *
 *   1. Both magnitudes are split into a mantissa in [1, 2) and an exponent (a denormal is first multiplied by 2^54, which is exact).
 *      The numerator is doubled when its mantissa is below the divisor's, so the quotient Q = num / mb is in [1, 2) and nothing
 *      overflows or underflows inside the algorithm.
 *   2. y = the correctly rounded 1/mb (rcp64.c).
 *   3. q = num / mb by Markstein's sequence: q0 = num*y, a remainder, a correction, a second remainder, a second correction.  The last
 *      remainder rem = num - mb*q is exact (q is within an ulp of the quotient) and its sign says on which side of q the quotient is.
 *   4. The mode is applied to the magnitude: .rn keeps q, the other modes move q by one ulp when the remainder says the quotient is
 *      beyond it on the side the mode rounds to ("up" is away from zero, "down" toward zero; .rm and .rp swap with the sign).
 *   5. The exponent goes back with an integer add.  A result at or above 2^1024 is infinity (or the largest finite number when the mode
 *      rounds down), and a result below 2^-1022 is an integer of the denormal grid: the numerator is scaled so that the quotient is
 *      that integer, which is rounded once by the fraction of q and the sign of its exact remainder.
 *   6. The special operands are selected last.
 */

#include "ptx_nir.h"

#include "nir_builder.h"

#define IMM(v) nir_imm_int(b, (int32_t)(v))
#define IMM64(v) nir_imm_int64(b, (int64_t)(v))
#define DIMM(v) nir_imm_double(b, (v))

#define F64_EXP_SHIFT 20
#define F64_FIELD_SHIFT 52
#define F64_SIGN_HI 0x80000000u
#define F64_MAG_HI 0x7fffffffu
#define F64_INF_BITS 0x7ff0000000000000ull
#define F64_MAX_BITS 0x7fefffffffffffffull
#define F64_NAN_BITS 0x7ff8000000000000ull
#define F64_MAX_FIELD 2047
/* Below this exponent of the quotient (Q in [1, 2) times 2^ex) the result is not normal. */
#define F64_MIN_NORMAL_EXP (-1022)
/* The scale that turns the result into an integer of the denormal grid: the quotient times 2^(ex + 1074). */
#define F64_DENORMAL_SCALE 1074
/* Below 2^-2 of the grid the result rounds as a number between 0 and 1/2 does: the scale stops there. */
#define F64_MIN_SCALE (-2)

static nir_def *
div_f64_long(nir_builder *b, nir_def *a, nir_def *d, enum ptx_round mode, ptx_rcp_fn rcp, void *data)
{
   uint32_t saved = b->fp_math_ctrl;
   nir_def *hi_a, *hi_d, *sign_hi, *sign, *neg, *aa, *dd, *a_nan, *d_nan, *a_inf, *d_inf, *a_zero, *d_zero;
   nir_def *lt, *num, *ex, *dn, *dc, *numx, *y, *q0, *s0, *q1, *s1, *q2, *rem, *up, *down;
   nir_def *inc_up, *inc_down, *inc_rn, *qn, *eb_res, *overflow, *normal, *fl, *frac, *odd, *inc, *n, *res;
   struct ptx_nir_f64_parts pa, pd;

   if (!rcp)
      rcp = ptx_nir_default_rcp;

   /* Every operation is exact or meant: nothing may be reassociated or fused. */
   b->fp_math_ctrl = nir_fp_no_fast_math;

   hi_a = nir_unpack_64_2x32_split_y(b, a);
   hi_d = nir_unpack_64_2x32_split_y(b, d);
   sign_hi = nir_iand(b, nir_ixor(b, hi_a, hi_d), IMM(F64_SIGN_HI));
   sign = nir_pack_64_2x32_split(b, IMM(0), sign_hi);
   neg = nir_ine(b, sign_hi, IMM(0));

   aa = nir_fabs(b, a);
   dd = nir_fabs(b, d);
   a_nan = nir_fneu(b, a, a);
   d_nan = nir_fneu(b, d, d);
   a_inf = nir_feq(b, aa, nir_imm_double(b, INFINITY));
   d_inf = nir_feq(b, dd, nir_imm_double(b, INFINITY));
   a_zero = nir_feq(b, aa, DIMM(0.0));
   d_zero = nir_feq(b, dd, DIMM(0.0));

   pa = ptx_nir_f64_split(b, aa);
   pd = ptx_nir_f64_split(b, dd);

   /* The numerator makes the quotient of the mantissas fall in [1, 2). */
   lt = nir_flt(b, pa.mant, pd.mant);
   num = nir_bcsel(b, lt, nir_fadd(b, pa.mant, pa.mant), pa.mant);
   ex = nir_isub(b, nir_isub(b, pa.ea, pd.ea), nir_b2i32(b, lt));

   /* A result below 2^-1022 is an integer of the denormal grid: scale the numerator so the quotient is that integer. */
   dn = nir_ilt(b, ex, IMM(F64_MIN_NORMAL_EXP));
   dc = nir_imax(b, nir_iadd_imm(b, ex, F64_DENORMAL_SCALE), IMM(F64_MIN_SCALE));
   numx = nir_bcsel(b, dn, nir_iadd(b, num, nir_ishl_imm(b, nir_i2i64(b, dc), F64_FIELD_SHIFT)), num);

   /* The quotient: Markstein's two corrections from the correctly rounded reciprocal. */
   y = ptx_nir_rcp_mantissa_f64(b, pd.mant, rcp, data);
   q0 = nir_fmul(b, numx, y);
   s0 = nir_ffma(b, nir_fneg(b, pd.mant), q0, numx);
   q1 = nir_ffma(b, s0, y, q0);
   s1 = nir_ffma(b, nir_fneg(b, pd.mant), q1, numx);
   q2 = nir_ffma(b, s1, y, q1);

   /* The exact remainder of q2: positive when the quotient is above q2. */
   rem = nir_ffma(b, nir_fneg(b, pd.mant), q2, numx);

   /* The direction of the mode on the magnitude: away from zero (up) or toward it (down); .rn is neither. */
   ptx_nir_round_dirs(b, mode, neg, &up, &down);

   /* A normal result: q2 moved by an ulp as the mode says, and the exponent put back with an integer add. */
   qn = nir_iadd(b, q2, nir_b2i64(b, nir_iand(b, up, nir_flt(b, DIMM(0.0), rem))));
   qn = nir_isub(b, qn, nir_b2i64(b, nir_iand(b, down, nir_flt(b, rem, DIMM(0.0)))));
   eb_res = nir_iadd(b, nir_ushr_imm(b, nir_unpack_64_2x32_split_y(b, qn), F64_EXP_SHIFT), ex);
   overflow = nir_ige(b, eb_res, IMM(F64_MAX_FIELD));
   normal = nir_bcsel(b, overflow, nir_bcsel(b, down, IMM64(F64_MAX_BITS), IMM64(F64_INF_BITS)),
                      nir_iadd(b, qn, nir_ishl_imm(b, nir_i2i64(b, ex), F64_FIELD_SHIFT)));

   /* A denormal result: round q2 to an integer by the mode; the sign of the exact remainder settles what q2's own rounding hid. */
   fl = nir_ffloor(b, q2);
   frac = nir_fsub(b, q2, fl);
   odd = nir_iand_imm(b, nir_f2u64(b, fl), 1);
   inc_rn = nir_bcsel(b, nir_flt(b, DIMM(0.5), frac), IMM64(1),
                      nir_bcsel(b, nir_flt(b, frac, DIMM(0.5)), IMM64(0),
                                nir_bcsel(b, nir_flt(b, DIMM(0.0), rem), IMM64(1),
                                          nir_bcsel(b, nir_flt(b, rem, DIMM(0.0)), IMM64(0), odd))));
   inc_up = nir_bcsel(b, nir_flt(b, DIMM(0.0), frac), IMM64(1),
                      nir_bcsel(b, nir_flt(b, DIMM(0.0), rem), IMM64(1), IMM64(0)));
   inc_down = nir_bcsel(b, nir_flt(b, DIMM(0.0), frac), IMM64(0),
                        nir_bcsel(b, nir_flt(b, rem, DIMM(0.0)), IMM64(-1), IMM64(0)));
   inc = nir_bcsel(b, up, inc_up, nir_bcsel(b, down, inc_down, inc_rn));
   n = nir_iadd(b, nir_f2u64(b, fl), inc);

   res = nir_ior(b, nir_bcsel(b, dn, n, normal), sign);

   /* The special operands: zero over anything finite and anything finite over infinity are zero; the rest are infinities and NaN. */
   res = nir_bcsel(b, nir_ior(b, a_zero, d_inf), sign, res);
   res = nir_bcsel(b, nir_ior(b, d_zero, a_inf), nir_ior(b, sign, IMM64(F64_INF_BITS)), res);
   res = nir_bcsel(b, nir_ior(b, nir_ior(b, a_nan, d_nan), nir_ior(b, nir_iand(b, a_zero, d_zero), nir_iand(b, a_inf, d_inf))),
                   IMM64(F64_NAN_BITS), res);

   b->fp_math_ctrl = saved;
   return res;
}

struct div_args {
   nir_def *a, *d;
   enum ptx_round mode;
   ptx_rcp_fn rcp;
   void *data;
};

static nir_def *
div_short_arm(nir_builder *b, const void *p)
{
   const struct div_args *x = p;

   return ptx_nir_div_f64_short(b, x->a, x->d, x->mode, x->rcp, x->data);
}

static nir_def *
div_long_arm(nir_builder *b, const void *p)
{
   const struct div_args *x = p;

   return div_f64_long(b, x->a, x->d, x->mode, x->rcp, x->data);
}

nir_def *
ptx_nir_div_f64(nir_builder *b, nir_def *a, nir_def *d, enum ptx_round mode, ptx_rcp_fn rcp, void *data)
{
   const struct div_args args = { a, d, mode, rcp, data };
   enum ptx_f64_path path = ptx_nir_f64_path();
   uint32_t saved = b->fp_math_ctrl;
   nir_def *res;

   if (path == PTX_F64_PATH_LONG)
      return div_f64_long(b, a, d, mode, rcp, data);
   b->fp_math_ctrl = nir_fp_no_fast_math;
   if (path == PTX_F64_PATH_SHORT)
      res = ptx_nir_div_f64_short(b, a, d, mode, rcp, data);
   else
      res = ptx_nir_f64_branch(b,
                               nir_iand(b, ptx_nir_f64_window(b, nir_iand_imm(b, nir_unpack_64_2x32_split_y(b, a), F64_MAG_HI)),
                                        ptx_nir_f64_window(b, nir_iand_imm(b, nir_unpack_64_2x32_split_y(b, d), F64_MAG_HI))),
                               div_short_arm, div_long_arm, &args);
   b->fp_math_ctrl = saved;
   return res;
}
