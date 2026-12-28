/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/div.c: div.rn.f32 of PTX as NIR (CloudBSD fork, Track #2426).
 *
 * The PTX ISA says div.rn.f32 is IEEE 754 division, rounded to nearest even,
 * for every input: zeros, denormals, infinities and NaN included.  The
 * hardware gives a reciprocal only (NAK lowers a plain fdiv to a multiply by
 * it, which is the div.full of the ISA), so the correctly rounded quotient is
 * built here from fused multiply-adds, branch free:
 *
 *   1. Both operands are scaled into [1, 2): a = ma * 2^ea, b = mb * 2^eb
 *      (a denormal is first multiplied by 2^24, which is exact).  The
 *      quotient of the mantissas is then in [1, 2) after doubling ma when
 *      ma < mb, so it never over- or underflows inside the algorithm, and
 *      the hardware reciprocal only ever sees a normal number in [1, 2).
 *   2. y = the correctly rounded 1/mb: the approximation of the reciprocal,
 *      two Newton steps (each is an exact residual and a fused correction),
 *      and a check of the last residual against half an ulp that moves y by
 *      one ulp when the Newton steps ended a rounding away.  The result is
 *      correct for every mb, however far off the hardware approximation is.
 *   3. q = a/mb by the Markstein sequence: q0 = a*y, a remainder, a
 *      correction, a second remainder and a second correction.  With y the
 *      correctly rounded reciprocal and q1 within an ulp of the quotient, the
 *      last fused step is the correctly rounded quotient (Markstein, "Computation
 *      of elementary functions on the IBM RISC System/6000 processor", 1990).
 *   4. The exponent is put back with an integer add.  A result below the
 *      normal range is rounded once, to an integer of the denormal grid: the
 *      numerator is scaled so the quotient is that integer, and a tie of the
 *      rounded quotient is settled by the sign of its exact remainder.  A
 *      result above the range is infinity.
 *   5. The special operands are selected last.
 *
 * Checked against the division of the host for every mantissa of b and for
 * four hundred million inputs of every class, with the reciprocal exact and
 * off by one and two ulps; see ptx_nir_test.c.
 */

#include "ptx_nir.h"

#include "nir_builder.h"

nir_def *
ptx_nir_default_rcp(nir_builder *b, nir_def *x, void *data)
{
   return nir_frcp(b, x);
}

#define IMM(v) nir_imm_int(b, (int32_t)(v))
#define FIMM(v) nir_imm_float(b, (v))

/* The exponent of a normal float, unbiased, and the float itself in [1, 2). */
static void
split(nir_builder *b, nir_def *u, nir_def **mant, nir_def **exp)
{
   nir_def *den = nir_ult(b, u, IMM(0x00800000));
   nir_def *norm = nir_bcsel(b, den, nir_fmul(b, u, FIMM(16777216.0f)), u);
   nir_def *e = nir_iadd_imm(b, nir_ushr_imm(b, norm, 23), -127);

   *exp = nir_isub(b, e, nir_bcsel(b, den, IMM(24), IMM(0)));
   *mant = nir_ior(b, nir_iand(b, norm, IMM(0x007fffff)), IMM(0x3f800000));
}

nir_def *
ptx_nir_div_rn_f32(nir_builder *b, nir_def *a, nir_def *d, ptx_rcp_fn rcp,
                   void *data)
{
   uint32_t saved = b->fp_math_ctrl;
   nir_def *ua, *ub, *sign, *a_nan, *b_nan, *a_inf, *b_inf, *a_zero, *b_zero;
   nir_def *ma, *mb, *ea, *eb, *lt, *num, *ex, *dn, *dd, *dc;
   nir_def *r0, *r1, *r2, *e0, *e1, *e2, *half, *y;
   nir_def *q0, *q1, *q2, *s0, *s1, *normal, *eb_res, *rem, *fl, *frac;
   nir_def *inc, *n, *res;

   if (!rcp)
      rcp = ptx_nir_default_rcp;

   /* Every operation is exact: nothing may be reassociated or fused. */
   b->fp_math_ctrl = nir_fp_no_fast_math;

   ua = nir_iand(b, a, IMM(0x7fffffff));
   ub = nir_iand(b, d, IMM(0x7fffffff));
   sign = nir_iand(b, nir_ixor(b, a, d), IMM(0x80000000));
   a_nan = nir_ult(b, IMM(0x7f800000), ua);
   b_nan = nir_ult(b, IMM(0x7f800000), ub);
   a_inf = nir_ieq(b, ua, IMM(0x7f800000));
   b_inf = nir_ieq(b, ub, IMM(0x7f800000));
   a_zero = nir_ieq(b, ua, IMM(0));
   b_zero = nir_ieq(b, ub, IMM(0));

   split(b, ua, &ma, &ea);
   split(b, ub, &mb, &eb);

   /* The numerator makes the quotient of the mantissas fall in [1, 2). */
   lt = nir_flt(b, ma, mb);
   num = nir_bcsel(b, lt, nir_fadd(b, ma, ma), ma);
   ex = nir_isub(b, nir_isub(b, ea, eb), nir_b2i32(b, lt));

   /*
    * A result below 2^-126 is an integer of the denormal grid: scale the
    * numerator by 2^(ex + 149) so the quotient is that integer.  Below
    * 2^-150 the result is zero, so the scale stops at 2^-1.
    */
   dn = nir_ilt(b, ex, IMM(-126));
   dd = nir_iadd_imm(b, ex, 149);
   dc = nir_imax(b, dd, IMM(-1));
   num = nir_bcsel(b, dn, nir_iadd(b, num, nir_ishl_imm(b, dc, 23)), num);

   /* y: the correctly rounded reciprocal of mb. */
   r0 = rcp(b, mb, data);
   e0 = nir_ffma(b, nir_fneg(b, mb), r0, FIMM(1.0f));
   r1 = nir_ffma(b, e0, r0, r0);
   e1 = nir_ffma(b, nir_fneg(b, mb), r1, FIMM(1.0f));
   r2 = nir_ffma(b, e1, r1, r1);
   e2 = nir_ffma(b, nir_fneg(b, mb), r2, FIMM(1.0f));
   half = nir_fmul(b, mb, FIMM(0x1p-25f)); /* mb * (half an ulp of y) */
   y = nir_bcsel(b, nir_flt(b, half, e2), nir_iadd_imm(b, r2, 1),
                 nir_bcsel(b, nir_flt(b, e2, nir_fneg(b, half)),
                           nir_iadd_imm(b, r2, -1), r2));

   /* The quotient: Markstein's two corrections. */
   q0 = nir_fmul(b, num, y);
   s0 = nir_ffma(b, nir_fneg(b, mb), q0, num);
   q1 = nir_ffma(b, s0, y, q0);
   s1 = nir_ffma(b, nir_fneg(b, mb), q1, num);
   q2 = nir_ffma(b, s1, y, q1);

   /* A normal result: the exponent goes back with an integer add. */
   eb_res = nir_iadd(b, nir_ushr_imm(b, q2, 23), ex);
   normal = nir_bcsel(b, nir_ige(b, eb_res, IMM(255)), IMM(0x7f800000),
                      nir_iadd(b, q2, nir_ishl_imm(b, ex, 23)));

   /* A denormal result: round q2 to an integer; settle a tie by the sign of
    * the exact remainder of q2. */
   rem = nir_ffma(b, nir_fneg(b, mb), q2, num);
   fl = nir_ffloor(b, q2);
   frac = nir_fsub(b, q2, fl);
   inc = nir_bcsel(b, nir_flt(b, FIMM(0.5f), frac), IMM(1),
                   nir_bcsel(b, nir_flt(b, frac, FIMM(0.5f)), IMM(0),
                             nir_bcsel(b, nir_flt(b, FIMM(0.0f), rem), IMM(1),
                                       nir_bcsel(b, nir_flt(b, rem, FIMM(0.0f)),
                                                 IMM(0),
                                                 nir_iand_imm(b, nir_f2u32(b, fl), 1)))));
   n = nir_iadd(b, nir_f2u32(b, fl), inc);
   n = nir_bcsel(b, nir_ilt(b, dd, IMM(-1)), IMM(0), n);

   res = nir_ior(b, nir_bcsel(b, dn, n, normal), sign);

   /* The special operands. */
   res = nir_bcsel(b, nir_ior(b, a_zero, b_inf), sign, res);
   res = nir_bcsel(b, nir_ior(b, b_zero, a_inf),
                   nir_ior(b, sign, IMM(0x7f800000)), res);
   res = nir_bcsel(b,
                   nir_ior(b, nir_ior(b, a_nan, b_nan),
                           nir_ior(b, nir_iand(b, a_zero, b_zero),
                                   nir_iand(b, a_inf, b_inf))),
                   IMM(0x7fffffff), res);

   b->fp_math_ctrl = saved;
   return res;
}
