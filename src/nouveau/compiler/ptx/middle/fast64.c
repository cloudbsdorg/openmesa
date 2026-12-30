/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/fast64.c: the short path of div and rcp of f64, and what the short paths share (CloudBSD fork, Track #3063).
 *
 * Nearly every operand of a program lies far from the ends of the range, and then the long sequences of div64.c, rcp64.c and sqrt64.c
 * do work that is not needed: the scaling of denormals, the special operands, a correctly rounded reciprocal, a result that may fall
 * into the denormal grid or overflow.  A quotient of two numbers with exponents inside 2^-480 .. 2^480 is a normal number whose
 * remainder is exact, so:
 *
 *   1. y = 1/d: the single precision approximation of the mantissa of d (the exponent of d put back with an integer subtract) and one
 *      Newton step, which leaves y with a relative error of about 2^-44.
 *   2. q0 = a*y, r0 = a - d*q0 (fused: exact), q1 = q0 + r0*y.  The error of q1 is the error of y squared plus the rounding of the last
 *      fused step: q1 is within half an ulp (and a few units of 2^-40 of an ulp) of the quotient.
 *   3. rem = a - d*q1 is exact, and its sign says on which side of q1 the quotient is.  To nearest the result is q1 moved by one ulp
 *      when the quotient is beyond the midpoint (2*rem against d*ulp, an exact comparison with no ties: a quotient of two 53-bit
 *      numbers is never a midpoint unless d is a power of two, and then y is exact); the other modes move q1 by one ulp when the
 *      quotient is beyond it on the side the mode rounds to.
 *   4. The sign is applied with an integer or.
 *
 * The branch on the window is made by the callers (div64.c, rcp64.c, sqrt64.c), which keep the long sequences behind it.
 */

#include <string.h>

#include "ptx_nir.h"

#include "nir_builder.h"

#define IMM(v) nir_imm_int(b, (int32_t)(v))
#define IMM64(v) nir_imm_int64(b, (int64_t)(v))
#define DIMM(v) nir_imm_double(b, (v))

#define F64_EXP_SHIFT 20
#define F64_EXP_HI 0x7ff00000u
#define F64_ONE_HI 0x3ff00000u
#define F64_MANT_HI 0x000fffffu
#define F64_SIGN_HI 0x80000000u
#define F64_FIELD_BITS 52
#define F64_BIAS 1023
/* The window: the exponent field of the operand is in [FAST_LO_FIELD, FAST_LO_FIELD + FAST_SPAN), that is 2^-480 .. 2^480.  A quotient of
 * two such numbers is above 2^-961, so that its ulp (2^-1013 and up) is a normal number, and the remainders and the product of the divisor
 * and that ulp are exact; a reciprocal and a root are well inside the range. */
#define FAST_HALF_RANGE PTX_F64_WINDOW_HALF_RANGE
#define FAST_LO_FIELD (F64_BIAS - FAST_HALF_RANGE)
#define FAST_SPAN (2 * FAST_HALF_RANGE + 1)

/*
 * Both paths, unless a test program forces one: nothing in the environment changes what is built.  The choice belongs to the thread that
 * sets it, which is the thread that compiles, so that a compilation in another thread is not changed by it.
 */
static _Thread_local enum ptx_f64_path forced_path = PTX_F64_PATH_BOTH;

void
ptx_nir_test_force_f64_path(enum ptx_f64_path path)
{
   forced_path = path;
}

enum ptx_f64_path
ptx_nir_f64_path(void)
{
   return forced_path;
}

nir_def *
ptx_nir_f64_window(nir_builder *b, nir_def *hi)
{
   return nir_ult_imm(b, nir_iadd_imm(b, hi, -((int32_t)FAST_LO_FIELD << F64_EXP_SHIFT)), (uint32_t)FAST_SPAN << F64_EXP_SHIFT);
}

nir_def *
ptx_nir_short_rcp(nir_builder *b, nir_def *x, void *data)
{
   return nir_f2f64(b, nir_frcp(b, nir_f2f32(b, x)));
}

nir_def *
ptx_nir_short_rsq(nir_builder *b, nir_def *x, void *data)
{
   return nir_f2f64(b, nir_frsq(b, nir_f2f32(b, x)));
}

/*
 * The two paths behind a branch on cond.  The function the front end builds is not structured yet (its blocks are joined by jumps, and
 * a later pass makes ifs of them), so there the result goes through a variable; a structured shader (the test of the paths) gets an if
 * and a phi.  Each arm is straight-line code.
 */
static nir_block *
branch_block(nir_builder *b)
{
   nir_block *block = nir_block_create(b->impl);

   block->cf_node.parent = &b->impl->cf_node;
   exec_list_push_tail(&b->impl->body, &block->cf_node.node);
   return block;
}

static nir_def *
branch_jumps(nir_builder *b, nir_def *cond, ptx_f64_arm short_arm, ptx_f64_arm long_arm, const void *args)
{
   nir_variable *var = nir_local_variable_create(b->impl, glsl_uint64_t_type(), "f64_path");
   nir_block *then_b = branch_block(b), *else_b = branch_block(b), *cont = branch_block(b);

   nir_goto_if(b, then_b, cond, else_b);
   b->cursor = nir_after_block(then_b);
   nir_store_var(b, var, short_arm(b, args), 1);
   nir_goto(b, cont);
   b->cursor = nir_after_block(else_b);
   nir_store_var(b, var, long_arm(b, args), 1);
   nir_goto(b, cont);
   b->cursor = nir_after_block(cont);
   return nir_load_var(b, var);
}

nir_def *
ptx_nir_f64_branch(nir_builder *b, nir_def *cond, ptx_f64_arm short_arm, ptx_f64_arm long_arm, const void *args)
{
   nir_def *short_res, *long_res;

   if (!b->impl->structured)
      return branch_jumps(b, cond, short_arm, long_arm, args);
   nir_push_if(b, cond);
   short_res = short_arm(b, args);
   nir_push_else(b, NULL);
   long_res = long_arm(b, args);
   nir_pop_if(b, NULL);
   return nir_if_phi(b, short_res, long_res);
}

void
ptx_nir_round_dirs(nir_builder *b, enum ptx_round mode, nir_def *neg, nir_def **up, nir_def **down)
{
   switch (mode) {
   case PTX_ROUND_RN:
      *up = nir_imm_false(b);
      *down = nir_imm_false(b);
      break;
   case PTX_ROUND_RZ:
      *up = nir_imm_false(b);
      *down = nir_imm_true(b);
      break;
   case PTX_ROUND_RP:
      *up = nir_inot(b, neg);
      *down = neg;
      break;
   default:
      *up = neg;
      *down = nir_inot(b, neg);
      break;
   }
}

/* y = 1/|d| with a relative error of about 2^-44: the single precision approximation of the mantissa, scaled, and one Newton step. */
static nir_def *
short_reciprocal(nir_builder *b, nir_def *dd, nir_def *d, ptx_rcp_fn rcp, void *data)
{
   nir_def *hi = nir_unpack_64_2x32_split_y(b, d);
   nir_def *field = nir_iand_imm(b, hi, F64_EXP_HI);
   nir_def *mhi = nir_ior(b, nir_iand_imm(b, hi, F64_MANT_HI), IMM(F64_ONE_HI));
   nir_def *ym = rcp(b, nir_pack_64_2x32_split(b, nir_unpack_64_2x32_split_x(b, d), mhi), data);
   nir_def *yhi = nir_isub(b, nir_unpack_64_2x32_split_y(b, ym), nir_iadd_imm(b, field, -(int32_t)F64_ONE_HI));
   nir_def *y0 = nir_pack_64_2x32_split(b, nir_unpack_64_2x32_split_x(b, ym), yhi);
   nir_def *e = nir_ffma(b, nir_fneg(b, dd), y0, DIMM(1.0));

   return nir_ffma(b, e, y0, y0);
}

/* The quotient q1 within half an ulp, and the exact remainder of it. */
static nir_def *
short_quotient(nir_builder *b, nir_def *aa, nir_def *dd, nir_def *y, nir_def **rem)
{
   nir_def *q0 = nir_fmul(b, aa, y);
   nir_def *r0 = nir_ffma(b, nir_fneg(b, dd), q0, aa);
   nir_def *q1 = nir_ffma(b, r0, y, q0);

   *rem = nir_ffma(b, nir_fneg(b, dd), q1, aa);
   return q1;
}

/* The two conditions of the rounding to nearest: the quotient is beyond the midpoint above q1, and beyond the one below it. */
static void
short_midpoints(nir_builder *b, nir_def *q1, nir_def *dd, nir_def *rem, nir_def **up, nir_def **down)
{
   nir_def *qhi = nir_unpack_64_2x32_split_y(b, q1);
   nir_def *u = nir_pack_64_2x32_split(b, IMM(0), nir_iadd_imm(b, nir_iand_imm(b, qhi, F64_EXP_HI), -((int32_t)F64_FIELD_BITS << F64_EXP_SHIFT)));
   nir_def *du = nir_fmul(b, dd, u);
   /* below a power of two the spacing is half */
   nir_def *pow2 = nir_ieq_imm(b, nir_ior(b, nir_iand_imm(b, qhi, F64_MANT_HI), nir_unpack_64_2x32_split_x(b, q1)), 0);
   nir_def *du_dn = nir_bcsel(b, pow2, nir_fmul(b, du, DIMM(0.5)), du);
   nir_def *rem2 = nir_fadd(b, rem, rem);

   *up = nir_flt(b, du, rem2);
   *down = nir_flt(b, rem2, nir_fneg(b, du_dn));
}

nir_def *
ptx_nir_div_f64_short(nir_builder *b, nir_def *a, nir_def *d, enum ptx_round mode, ptx_rcp_fn rcp, void *data)
{
   nir_def *sign_hi = nir_iand_imm(b, nir_ixor(b, nir_unpack_64_2x32_split_y(b, a), nir_unpack_64_2x32_split_y(b, d)), F64_SIGN_HI);
   nir_def *aa = nir_fabs(b, a), *dd = nir_fabs(b, d);
   nir_def *rem, *q1, *up, *down, *res;

   if (!rcp)
      rcp = ptx_nir_short_rcp;
   q1 = short_quotient(b, aa, dd, short_reciprocal(b, dd, d, rcp, data), &rem);
   if (mode == PTX_ROUND_RN) {
      short_midpoints(b, q1, dd, rem, &up, &down);
   } else {
      ptx_nir_round_dirs(b, mode, nir_ine_imm(b, sign_hi, 0), &up, &down);
      up = nir_iand(b, up, nir_flt(b, DIMM(0.0), rem));
      down = nir_iand(b, down, nir_flt(b, rem, DIMM(0.0)));
   }
   res = nir_isub(b, nir_iadd(b, q1, nir_b2i64(b, up)), nir_b2i64(b, down));
   return nir_ior(b, res, nir_pack_64_2x32_split(b, IMM(0), sign_hi));
}
