/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/sqrt.c: sqrt of PTX as NIR (CloudBSD fork, Track #2426).
 *
 * The PTX ISA says sqrt.rn, sqrt.rz, sqrt.rm and sqrt.rp are IEEE 754 square
 * roots, rounded as the mode says, for f32 and f64 (the f64 forms have no
 * flush).  The hardware gives an approximation only, so the rounded root is
 * built here from fused multiply-adds, branch free, for both widths:
 *
 *   1. A value below 2^-64 (f32) or 2^-900 (f64), denormals included, is
 *      scaled up by an even power of two, so that every residual below is
 *      exact; the root is scaled back at the end (an exact multiply).
 *   2. r0 is the approximation of the root (NAK's MUFU or its lowering of
 *      the double square root).  Two Newton steps with one reciprocal,
 *      h = 0.5 / r0, give r within about half an ulp of the root when r0 is
 *      within 2^-16 (f32) or 2^-24 (f64) of it: each step is an exact
 *      residual e = x - r*r (fused) and a fused correction r + e*h.
 *   3. For the rounding to nearest even, e = x - r*r is exact once r is
 *      within an ulp (Boldo, "Pitfalls of a full floating-point proof",
 *      the residual of a square root), and the decision whether the root
 *      lies more than half an ulp from r is made exactly: the root is above
 *      r + u/2 when e > r*u + u*u/4, the test being d = e - r*u > u*u/4
 *      (a difference of numbers within a factor of two, exact), and below
 *      r - ul/2 when e + r*ul < ul*ul/4, where u and ul are the spacings
 *      above and below r.  There is no tie: x has too few bits for the
 *      square of a midpoint.  r moves by one ulp (an integer add) when
 *      either test holds.
 *   4. The directed modes read the sign of e: the toward-zero and the
 *      downward roots are r when r*r <= x and the float below r otherwise,
 *      the upward root is r when r*r >= x and the float above r otherwise
 *      (the root is never negative, so toward zero and downward agree).
 *   5. The special operands are selected last: a zero (of either sign), an
 *      infinity and a NaN pass through for the plus ones, and a negative
 *      operand, minus infinity included, gives the canonical NaN.
 *
 * Checked against the host's square root, in every rounding mode, with the
 * approximation exact and off by several ulps in both directions; see
 * tests/features/sqrt.c.
 */

#include "ptx_nir_private.h"

/* The exponent bias, the stored mantissa bits and the exponent field. */
struct sqrt_fmt {
   unsigned bits;
   unsigned mant_bits;
   unsigned bias;
   int small_exp; /* below 2^small_exp the operand is scaled up */
   int up_exp;    /* by 2^up_exp, and the root back down by 2^-(up_exp / 2) */
};

static const struct sqrt_fmt sqrt_f32 = { 32, 23, 127, -64, 96 };
static const struct sqrt_fmt sqrt_f64 = { 64, 52, 1023, -900, 192 };

/* The bits of the float 2^k of the format. */
static uint64_t
pow2_bits(const struct sqrt_fmt *f, int k)
{
   return (uint64_t)(int64_t)((int)f->bias + k) << f->mant_bits;
}

static nir_def *
imm(nir_builder *b, const struct sqrt_fmt *f, uint64_t v)
{
   return nir_imm_intN_t(b, v, f->bits);
}

/* One Newton step of the root with the fixed factor h = 0.5 / r0. */
static nir_def *
newton(nir_builder *b, nir_def *x, nir_def *r, nir_def *h)
{
   return nir_ffma(b, nir_ffma(b, nir_fneg(b, r), r, x), h, r);
}

/* The spacing of the floats above r, and below it, as floats. */
static void
spacings(nir_builder *b, const struct sqrt_fmt *f, nir_def *r, nir_def **up,
         nir_def **down)
{
   uint64_t exp_mask = (uint64_t)(2 * f->bias + 1) << f->mant_bits;
   uint64_t one = 1ull << f->mant_bits;
   nir_def *exp = nir_iand_imm(b, r, exp_mask);
   nir_def *u = nir_isub(b, exp, imm(b, f, (uint64_t)f->mant_bits << f->mant_bits));
   nir_def *at_power = nir_ieq_imm(b, nir_iand_imm(b, r, one - 1), 0);

   *up = u;
   /* Below a power of two the floats are twice as close. */
   *down = nir_bcsel(b, at_power, nir_isub(b, u, imm(b, f, one)), u);
}

/* The root of x rounded to nearest even, from r within an ulp of it. */
static nir_def *
round_nearest(nir_builder *b, const struct sqrt_fmt *f, nir_def *r, nir_def *e)
{
   nir_def *u, *ul, *quarter = imm(b, f, pow2_bits(f, -2));
   nir_def *q, *ql, *d_up, *d_dn;

   spacings(b, f, r, &u, &ul);
   q = nir_fmul(b, nir_fmul(b, u, u), quarter);
   ql = nir_fmul(b, nir_fmul(b, ul, ul), quarter);
   d_up = nir_ffma(b, nir_fneg(b, r), u, e);
   d_dn = nir_ffma(b, r, ul, e);

   return nir_bcsel(b, nir_flt(b, q, d_up), nir_iadd_imm(b, r, 1),
                    nir_bcsel(b, nir_flt(b, d_dn, ql),
                              nir_iadd_imm(b, r, -1), r));
}

nir_def *
ptx_nir_sqrt(nir_builder *b, nir_def *x, unsigned bits, enum ptx_nir_round rnd,
             ptx_sqrt_fn approx, void *data)
{
   const struct sqrt_fmt *f = bits == 64 ? &sqrt_f64 : &sqrt_f32;
   uint32_t saved = b->fp_math_ctrl;
   uint64_t sign = 1ull << (bits - 1);
   uint64_t exp_mask = (uint64_t)(2 * f->bias + 1) << f->mant_bits;
   nir_def *zero = imm(b, f, 0);
   nir_def *ax, *small, *xs, *r0, *h, *r, *e, *res;
   nir_def *passthru, *negative;

   /* Every operation is exact: nothing may be reassociated or fused. */
   b->fp_math_ctrl = nir_fp_no_fast_math;

   ax = nir_iand_imm(b, x, sign - 1);
   small = nir_ult(b, ax, imm(b, f, pow2_bits(f, f->small_exp)));
   xs = nir_bcsel(b, small, nir_fmul(b, x, imm(b, f, pow2_bits(f, f->up_exp))),
                  x);

   r0 = approx ? approx(b, xs, data) : nir_fsqrt(b, xs);
   h = nir_fmul(b, nir_frcp(b, r0), imm(b, f, pow2_bits(f, -1)));
   r = newton(b, xs, newton(b, xs, r0, h), h);
   e = nir_ffma(b, nir_fneg(b, r), r, xs);

   switch (rnd) {
   case PTX_NIR_ROUND_RN:
      res = round_nearest(b, f, r, e);
      break;
   case PTX_NIR_ROUND_RZ:
   case PTX_NIR_ROUND_RM:
      res = nir_bcsel(b, nir_flt(b, e, zero), nir_iadd_imm(b, r, -1), r);
      break;
   default:
      res = nir_bcsel(b, nir_flt(b, zero, e), nir_iadd_imm(b, r, 1), r);
      break;
   }

   res = nir_bcsel(b, small,
                   nir_fmul(b, res, imm(b, f, pow2_bits(f, -f->up_exp / 2))),
                   res);

   /* The special operands. */
   passthru = nir_ior(b, nir_ior(b, nir_ieq_imm(b, ax, 0),
                                 nir_ieq_imm(b, ax, exp_mask)),
                      nir_ult(b, imm(b, f, exp_mask), ax));
   res = nir_bcsel(b, passthru, x, res);
   negative = nir_iand(b, nir_ilt_imm(b, x, 0),
                       nir_inot(b, nir_ior(b, nir_ieq_imm(b, ax, 0),
                                           nir_ult(b, imm(b, f, exp_mask), ax))));
   res = nir_bcsel(b, negative, imm(b, f, exp_mask | (1ull << (f->mant_bits - 1))), res);

   b->fp_math_ctrl = saved;
   return res;
}

/*
 * sqrt.  The ISA's forms: sqrt.approx{.ftz}.f32, sqrt.rnd{.ftz}.f32 and
 * sqrt.rnd.f64, with rnd one of .rn, .rz, .rm and .rp.  .ftz flushes the
 * denormals of an f32 operand (a root is never a denormal).  The form must
 * name its rounding or .approx.
 */
bool
ptx_nir_lower_sqrt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const struct {
      const char *name;
      enum ptx_nir_round rnd;
   } modes[] = {
      { "rn", PTX_NIR_ROUND_RN }, { "rz", PTX_NIR_ROUND_RZ },
      { "rm", PTX_NIR_ROUND_RM }, { "rp", PTX_NIR_ROUND_RP },
   };
   struct ptx_nir_ty ty;
   bool approx, ftz, found = false;
   enum ptx_nir_round rnd = PTX_NIR_ROUND_RN;
   unsigned i, expected = 2;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   if (ty.type != PTX_TYPE_F32 && ty.type != PTX_TYPE_F64) {
      ptx_nir_fail(ctx, insn->line, "sqrt takes f32 or f64 (the type is %s)",
                   ptx_type_name(ty.type));
      return false;
   }

   approx = ptx_nir_has_modifier(insn, "approx");
   ftz = ptx_nir_has_modifier(insn, "ftz");
   for (i = 0; i < ARRAY_SIZE(modes); i++) {
      if (ptx_nir_has_modifier(insn, modes[i].name)) {
         rnd = modes[i].rnd;
         found = true;
      }
   }

   if (!approx && !found) {
      ptx_nir_fail(ctx, insn->line, "sqrt needs a form: .rn, .rz, .rm or .rp "
                            "(IEEE) or .approx");
      return false;
   }
   if (approx && ty.type == PTX_TYPE_F64) {
      ptx_nir_fail(ctx, insn->line, "sqrt.approx is a form of f32 only: write "
                            "sqrt.rn.f64");
      return false;
   }
   if (ftz && ty.type == PTX_TYPE_F64) {
      ptx_nir_fail(ctx, insn->line, "the modifier ftz of sqrt is a form of f32 "
                            "only");
      return false;
   }
   expected += ftz;
   if (insn->nmodifiers != expected) {
      ptx_nir_fail(ctx, insn->line, "the instruction sqrt has no modifier but "
                            "its type, its form and .ftz");
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   if (ftz)
      x = ptx_nir_flush_denormal(ctx, x);

   if (approx) {
      uint32_t saved = ctx->b.fp_math_ctrl;

      ctx->b.fp_math_ctrl |= nir_fp_exact;
      r = nir_fsqrt(&ctx->b, x);
      ctx->b.fp_math_ctrl = saved;
   } else {
      r = ptx_nir_sqrt(&ctx->b, x, ty.bits, rnd, NULL, NULL);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
