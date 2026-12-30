/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/rcp64.c: rcp.rn.f64 of PTX as NIR (CloudBSD fork, Track #2970).
 *
 * The ISA says rcp.rn.f64 is the reciprocal rounded to nearest even, for
 * every input.  The hardware gives an approximation only, so the correctly
 * rounded reciprocal is built from fused multiply-adds, in the way div.c
 * builds the f32 quotient:
 *
 *   1. |x| is scaled to a mantissa m in [1, 2) and an exponent ea (a denormal
 *      is first multiplied by 2^54, which is exact).
 *   2. y = the correctly rounded 1/m: the approximation of the reciprocal,
 *      three Newton steps (an exact residual and a fused correction each) and
 *      a check of the last residual against half an ulp that moves y by one
 *      ulp when the steps ended a rounding away.
 *   3. 1/|x| = y * 2^-ea.  The exponent goes back with an integer add.  When
 *      the result is below the normal range (ea >= 1022) it is rounded once,
 *      to an integer of the denormal grid; a tie of y (half of a grid step)
 *      is settled by the sign of the exact residual 1 - m*y.  A result above
 *      the range is infinity.
 *   4. The special operands are selected last: zero gives an infinity, an
 *      infinity gives a zero (both with the sign of the operand), and NaN a
 *      quiet NaN.
 */

#include <math.h>

#include "ptx_nir.h"
#include "ptx_nir_insns.h"

#include "nir_builder.h"

#define IMM(v) nir_imm_int(b, (int32_t)(v))
#define DIMM(v) nir_imm_double(b, (v))
#define BITS64(v) nir_imm_int64(b, (int64_t)(v))

/* Bits of the exponent field of a double, and of the quiet NaN and the infinity. */
#define F64_MANT_HI 0x000fffffu
#define F64_ONE_HI 0x3ff00000u
#define F64_EXP_SHIFT 20
#define F64_INF_BITS 0x7ff0000000000000ull
#define F64_NAN_BITS 0x7ff8000000000000ull
#define F64_SIGN_HI 0x80000000u
#define F64_MAG_HI 0x7fffffffu
#define F64_MAX_FIELD 2047
#define F64_BIAS 1023
#define F64_SUBNORMAL_SCALE 54  /* a denormal times 2^54 is normal, exactly */
#define F64_ULP_FIELD_SHIFT 52

/* The mantissa of a normal double in [1, 2) and its unbiased exponent. */
struct ptx_nir_f64_parts
ptx_nir_f64_split(nir_builder *b, nir_def *a)
{
   nir_def *hi = nir_unpack_64_2x32_split_y(b, a);
   nir_def *sub = nir_ult(b, hi, IMM(1u << F64_EXP_SHIFT));
   nir_def *norm = nir_bcsel(b, sub, nir_fmul(b, a, DIMM(0x1p54)), a);
   nir_def *nhi = nir_unpack_64_2x32_split_y(b, norm);
   nir_def *nlo = nir_unpack_64_2x32_split_x(b, norm);
   nir_def *ea = nir_iadd_imm(b, nir_ushr_imm(b, nhi, F64_EXP_SHIFT), -F64_BIAS);
   struct ptx_nir_f64_parts p;

   p.ea = nir_isub(b, ea, nir_bcsel(b, sub, IMM(F64_SUBNORMAL_SCALE), IMM(0)));
   p.mant = nir_pack_64_2x32_split(
      b, nlo, nir_ior(b, nir_iand(b, nhi, IMM(F64_MANT_HI)), IMM(F64_ONE_HI)));
   return p;
}

/* The correctly rounded 1/m for m in [1, 2), from the approximation rcp. */
nir_def *
ptx_nir_rcp_mantissa_f64(nir_builder *b, nir_def *m, ptx_rcp_fn rcp, void *data)
{
   enum { NEWTON_STEPS = 3 };
   nir_def *y = rcp(b, m, data), *e, *half;

   for (unsigned i = 0; i < NEWTON_STEPS; i++) {
      e = nir_ffma(b, nir_fneg(b, m), y, DIMM(1.0));
      y = nir_ffma(b, e, y, y);
   }
   /* 1/m is in (0.5, 1]: half an ulp is 2^-54 of m in the residual. */
   e = nir_ffma(b, nir_fneg(b, m), y, DIMM(1.0));
   half = nir_fmul(b, m, DIMM(0x1p-54));
   return nir_bcsel(b, nir_flt(b, half, e), nir_iadd_imm(b, y, 1),
                    nir_bcsel(b, nir_flt(b, e, nir_fneg(b, half)),
                              nir_iadd_imm(b, y, -1), y));
}

/* A result in the denormal grid: y * 2^-ea rounded once to 2^-1074 steps. */
static nir_def *
rcp64_denormal(nir_builder *b, nir_def *m, nir_def *y, nir_def *ea)
{
   enum { TOP_EA = 1023 };
   nir_def *scale = nir_bcsel(b, nir_ieq_imm(b, ea, TOP_EA), DIMM(0x1p51), DIMM(0x1p52));
   nir_def *q = nir_fmul(b, y, scale);
   nir_def *fl = nir_ffloor(b, q);
   nir_def *frac = nir_fsub(b, q, fl);
   nir_def *rem = nir_ffma(b, nir_fneg(b, m), y, DIMM(1.0));
   nir_def *odd = nir_iand_imm(b, nir_f2u64(b, fl), 1);
   nir_def *inc;

   inc = nir_bcsel(b, nir_flt(b, DIMM(0.5), frac), BITS64(1),
                   nir_bcsel(b, nir_flt(b, frac, DIMM(0.5)), BITS64(0),
                             nir_bcsel(b, nir_flt(b, DIMM(0.0), rem), BITS64(1),
                                       nir_bcsel(b, nir_flt(b, rem, DIMM(0.0)),
                                                 BITS64(0), odd))));
   return nir_iadd(b, nir_f2u64(b, fl), inc);
}

static nir_def *
rcp_rn_f64_long(nir_builder *b, nir_def *x, ptx_rcp_fn rcp, void *data)
{
   uint32_t saved = b->fp_math_ctrl;
   nir_def *hi, *sign, *a, *res, *y, *resf, *shifted, *normal, *rim;
   struct ptx_nir_f64_parts p;

   if (!rcp)
      rcp = ptx_nir_default_rcp;
   b->fp_math_ctrl = nir_fp_no_fast_math;

   hi = nir_unpack_64_2x32_split_y(b, x);
   sign = nir_pack_64_2x32_split(b, IMM(0), nir_iand(b, hi, IMM(F64_SIGN_HI)));
   a = nir_fabs(b, x);
   p = ptx_nir_f64_split(b, a);
   y = ptx_nir_rcp_mantissa_f64(b, p.mant, rcp, data);

   /* the exponent field of the result: that of y minus ea */
   resf = nir_isub(b, nir_ushr_imm(b, nir_unpack_64_2x32_split_y(b, y), F64_EXP_SHIFT), p.ea);
   shifted = nir_ishl_imm(b, nir_i2i64(b, nir_ineg(b, p.ea)), F64_ULP_FIELD_SHIFT);
   normal = nir_iadd(b, y, shifted);
   rim = rcp64_denormal(b, p.mant, y, p.ea);

   res = nir_bcsel(b, nir_ige(b, resf, IMM(1)), normal, rim);
   res = nir_bcsel(b, nir_ige(b, resf, IMM(F64_MAX_FIELD)), BITS64(F64_INF_BITS), res);
   res = nir_bcsel(b, nir_feq(b, a, DIMM(0.0)), BITS64(F64_INF_BITS), res);
   res = nir_bcsel(b, nir_feq(b, a, nir_imm_double(b, INFINITY)), BITS64(0), res);
   res = nir_ior(b, res, sign);
   res = nir_bcsel(b, nir_fneu(b, x, x), BITS64(F64_NAN_BITS), res);

   b->fp_math_ctrl = saved;
   return res;
}

/* rcp.rn.f64: the form of the instruction and its operand, then the reciprocal. */
bool
ptx_nir_lower_rcp_f64(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                      const struct ptx_nir_ty *ty)
{
   nir_def *x;

   enum ptx_round mode;

   if (ptx_nir_has_modifier(insn, "ftz") || ptx_nir_has_modifier(insn, "approx") ||
       !ptx_nir_float_rounding(insn, &mode)) {
      ptx_nir_fail(ctx, insn->line, "rcp.f64 is supported as rcp.rn.f64, .rz, .rm and .rp only (the "
                            "ISA has no .ftz form of the rounded one, and "
                            "rcp.approx.ftz.f64 is not built yet)");
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], ty, insn);
   if (!x)
      return false;

   /* CloudBSD fork (Track #3063): the directed reciprocals are the quotient 1 / x (div64.c). */
   x = mode == PTX_ROUND_RN ? ptx_nir_rcp_rn_f64(&ctx->b, x, NULL, NULL) :
                              ptx_nir_div_f64(&ctx->b, nir_imm_double(&ctx->b, 1.0), x, mode, NULL, NULL);
   ptx_nir_sync_block(ctx);
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, x, insn->line);
}

struct rcp_args {
   nir_def *x;
   ptx_rcp_fn rcp;
   void *data;
};

static nir_def *
rcp_short_arm(nir_builder *b, const void *p)
{
   const struct rcp_args *x = p;

   return ptx_nir_div_f64_short(b, DIMM(1.0), x->x, PTX_ROUND_RN, x->rcp, x->data);
}

static nir_def *
rcp_long_arm(nir_builder *b, const void *p)
{
   const struct rcp_args *x = p;

   return rcp_rn_f64_long(b, x->x, x->rcp, x->data);
}

nir_def *
ptx_nir_rcp_rn_f64(nir_builder *b, nir_def *x, ptx_rcp_fn rcp, void *data)
{
   const struct rcp_args args = { x, rcp, data };
   enum ptx_f64_path path = ptx_nir_f64_path();
   uint32_t saved = b->fp_math_ctrl;
   nir_def *res;

   if (path == PTX_F64_PATH_LONG)
      return rcp_rn_f64_long(b, x, rcp, data);
   b->fp_math_ctrl = nir_fp_no_fast_math;
   if (path == PTX_F64_PATH_SHORT)
      res = rcp_short_arm(b, &args);
   else
      res = ptx_nir_f64_branch(b, ptx_nir_f64_window(b, nir_iand_imm(b, nir_unpack_64_2x32_split_y(b, x), F64_MAG_HI)), rcp_short_arm,
                               rcp_long_arm, &args);
   b->fp_math_ctrl = saved;
   return res;
}

/*
 * rcp.f32.  The ISA has two forms: .rn is the reciprocal rounded to nearest
 * even, which is the same value as 1.0/x under div.rn.f32, so it is built
 * with the same code (the hardware reciprocal alone is up to a few ulps off);
 * .approx is the reciprocal the hardware gives, which NIR's frcp is.  .ftz
 * is a form of both: it flushes the denormals of the operand and of the
 * result, before and after the reciprocal.  .sat is refused by the modifier
 * check, as the builder refuses it everywhere but fma and mad.
 */
bool
ptx_nir_lower_rcp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool approx, ftz, rounded;
   enum ptx_round mode;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers_float(ctx, insn))
      return false;

   if (ty.is_float && ty.bits == 64)
      return ptx_nir_lower_rcp_f64(ctx, insn, &ty);
   if (ty.type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "the instruction rcp is supported for f32 and f64 only");
      return false;
   }

   approx = ptx_nir_has_modifier(insn, "approx");
   ftz = ptx_nir_has_modifier(insn, "ftz");

   rounded = ptx_nir_float_rounding(insn, &mode);
   if (!approx && !rounded) {
      ptx_nir_fail(ctx, insn->line, "rcp.f32 needs a form: a rounding (.rn, .rz, .rm or .rp) "
                            "or .approx");
      return false;
   }
   if (approx && rounded) {
      ptx_nir_fail(ctx, insn->line, "rcp.f32 names both a rounding and .approx: write "
                            "one of them");
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   /* CloudBSD fork (Track #3063): .rz, .rm and .rp (dirf32.c) */
   if (rounded && mode != PTX_ROUND_RN) {
      r = ptx_nir_rcp_f32_directed(&ctx->b, x, mode, ftz);
      ptx_nir_sync_block(ctx);
      return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
   }

   if (ftz)
      x = ptx_nir_flush_denormal(ctx, x, &ty);

   if (approx)
      r = nir_frcp(&ctx->b, x);
   else
      r = ptx_nir_div_rn_f32(&ctx->b, nir_imm_float(&ctx->b, 1.0f), x, NULL,
                             NULL);

   if (ftz)
      r = ptx_nir_flush_denormal(ctx, r, &ty);

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
