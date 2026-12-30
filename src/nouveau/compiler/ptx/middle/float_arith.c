/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/float_arith.c: the NIR builder of libnvptx (CloudBSD fork): the
 * forms of the arithmetic of the floats and of min and max: the checks of the
 * forms of min and max (integers and floats), the division of f32, the fused
 * multiply-add and the packed multiply of the halves.
 */

#include "ptx_nir_insns.h"

/* The forms of min and max: the widths and the modifiers. */
bool
ptx_nir_check_minmax_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                          const struct ptx_nir_ty *ty)
{
   /*
    * The integers are 32 or 64 bits and the floats 32 or 64.  NAK's IMNMX
    * takes 32-bit integers; a 64-bit imin or umin is lowered by
    * nir_lower_int64 (NAK asks for every 64-bit operation but the ones it
    * names, and min and max are not among them).  The 16-bit forms are not
    * built.
    */
   if (!strcmp(insn->opcode, "min") || !strcmp(insn->opcode, "max")) {
      if (ty->is_float && ty->bits != 32 && ty->bits != 64) {
         ptx_nir_fail(ctx, insn->line, "%s of f%u is not supported by this "
                               "compiler: f32 and f64 are", insn->opcode,
                      ty->bits);
         return false;
      }
      if (!ty->is_float && ty->bits != 32 && ty->bits != 64) {
         ptx_nir_fail(ctx, insn->line, "%s of %u-bit integers is not supported "
                               "by this compiler: s32, u32, s64 and u64 are",
                      insn->opcode, ty->bits);
         return false;
      }
      /*
       * .relu clamps to zero, .NaN makes a NaN win and .xorsign.abs xors the
       * sign, and none of the three is modelled.
       */
      if (ptx_nir_has_modifier(insn, "relu")) {
         ptx_nir_fail(ctx, insn->line, "the relu form of %s is not supported by "
                               "this compiler: the plain form does not clamp "
                               "to zero; remove .relu only if that is "
                               "acceptable", insn->opcode);
         return false;
      }
      if (ptx_nir_has_modifier(insn, "NaN") ||
          ptx_nir_has_modifier(insn, "nan")) {
         ptx_nir_fail(ctx, insn->line, "the NaN form of %s is not supported by "
                               "this compiler: the plain form returns the "
                               "non-NaN operand; remove .NaN only if that is "
                               "acceptable", insn->opcode);
         return false;
      }
      if (ptx_nir_has_modifier(insn, "xorsign")) {
         ptx_nir_fail(ctx, insn->line, "the xorsign form of %s is not supported "
                               "by this compiler: the plain form does not xor "
                               "the sign; remove .xorsign only if that is "
                               "acceptable", insn->opcode);
         return false;
      }
      if (ptx_nir_has_modifier(insn, "abs")) {
         ptx_nir_fail(ctx, insn->line, "the modifier abs of %s is not "
                               "supported by this compiler: .abs is the "
                               "second half of .xorsign.abs, which does not "
                               "take the absolute value alone; remove it "
                               "only if the plain form is acceptable",
                      insn->opcode);
         return false;
      }
   }

   return true;
}

/*
 * div.f32.  The ISA (div) has three forms: .rn is IEEE division, correctly
 * rounded to nearest even; .approx and .full may use the reciprocal, which
 * is what NAK makes of a plain fdiv.  A div.f32 with none of them is
 * refused: the ISA requires one of the three.  .ftz flushes the denormals
 * of the operands and of the result of the .rn form to zero.
 */
nir_def *
ptx_nir_div_f32(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                nir_def *a, nir_def *b)
{
   const struct ptx_nir_ty f32 = { 32, true, true, PTX_TYPE_F32 };
   bool ftz = ptx_nir_has_modifier(insn, "ftz");
   enum ptx_round mode;
   nir_def *r;

   if (ptx_nir_has_modifier(insn, "approx") || ptx_nir_has_modifier(insn, "full")) {
      nir_def *q;

      /* The .ftz of the fast forms flushes the operands and the quotient. */
      if (ftz) {
         a = ptx_nir_flush_denormal(ctx, a, &f32);
         b = ptx_nir_flush_denormal(ctx, b, &f32);
      }
      q = nir_fdiv(&ctx->b, a, b);
      return ftz ? ptx_nir_flush_denormal(ctx, q, &f32) : q;
   }

   if (ptx_nir_float_rounding(insn, &mode) && mode != PTX_ROUND_RN) {
      /* CloudBSD fork (Track #3063): .rz, .rm and .rp (dirf32.c) */
      r = ptx_nir_div_f32_directed(&ctx->b, a, b, mode, ftz);
      ptx_nir_sync_block(ctx);
      return r;
   }
   if (!ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "div.f32 needs a form: .rn (IEEE), .rz, .rm, .rp, .approx or "
                            ".full; write div.rn.f32 for IEEE division");
      return NULL;
   }

   if (ftz) {
      a = ptx_nir_flush_denormal(ctx, a, &f32);
      b = ptx_nir_flush_denormal(ctx, b, &f32);
   }
   r = ptx_nir_div_rn_f32(&ctx->b, a, b, NULL, NULL);
   return ftz ? ptx_nir_flush_denormal(ctx, r, &f32) : r;
}

/*
 * CloudBSD fork (Track #3063): div.f64.  The ISA gives it the four roundings and no other form (no .approx, no .full, no .ftz); one of
 * them is required.  The quotient is built in div64.c, correctly rounded for every input.
 */
nir_def *
ptx_nir_div_f64_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, nir_def *a, nir_def *b)
{
   enum ptx_round mode;

   if (ptx_nir_has_modifier(insn, "approx") || ptx_nir_has_modifier(insn, "full")) {
      ptx_nir_fail(ctx, insn->line, "div.f64 has no .approx or .full form: write div.rn.f64 (or .rz, .rm, .rp)");
      return NULL;
   }
   if (!ptx_nir_float_rounding(insn, &mode)) {
      ptx_nir_fail(ctx, insn->line, "div.f64 needs a rounding mode: write div.rn.f64 (or .rz, .rm, .rp)");
      return NULL;
   }
   a = ptx_nir_div_f64(&ctx->b, a, b, mode, NULL, NULL);
   ptx_nir_sync_block(ctx);
   return a;
}

/*
 * The float forms of mad and fma.  Both are float operations of 32 or 64
 * bits and the ISA requires a rounding mode on them.  Only .rn can be
 * built: NIR has no rounding mode on one operation, so .rz, .rm and .rp are
 * refused by ptx_nir_refuse_modifiers, never rounded to nearest.  .ftz and .sat are
 * the forms of f32 only.
 *
 * CloudBSD fork: the ISA gives mad a rounding mode of its own, .rn alone
 * (mad.rnd).  Without it the product is rounded to the precision of the
 * type before the addition, which is two roundings, and NIR has no
 * operation that rounds twice: mad.rn is the fused one, the same as
 * fma.rn.  A mad of floats without .rn is therefore refused rather than
 * built as the fused operation, which would round once.
 */
bool
ptx_nir_check_fmad_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                        const struct ptx_nir_ty *ty)
{
   bool is_fma = !strcmp(insn->opcode, "fma");
   static const char *const f32_only[] = { "ftz", "sat" };
   unsigned i;

   if (is_fma && (!ty->is_float || (ty->bits != 32 && ty->bits != 64))) {
      ptx_nir_fail(ctx, insn->line, "the instruction fma is supported for f32 and "
                            "f64 only");
      return false;
   }

   if (is_fma && !ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "fma needs a rounding mode: write fma.rn.%s; "
                            "only .rn is supported",
                   ty->bits == 64 ? "f64" : "f32");
      return false;
   }

   if (!is_fma && ty->is_float) {
      if (ty->bits != 32 && ty->bits != 64) {
         ptx_nir_fail(ctx, insn->line, "the instruction mad is supported for f32 and "
                               "f64 only");
         return false;
      }

      if (!ptx_nir_has_modifier(insn, "rn")) {
         ptx_nir_fail(ctx, insn->line, "mad needs a rounding mode: write mad.rn.%s; "
                               "only .rn is supported",
                      ty->bits == 64 ? "f64" : "f32");
         return false;
      }
   }

   for (i = 0; i < ARRAY_SIZE(f32_only); i++) {
      if (ptx_nir_has_modifier(insn, f32_only[i]) &&
          (!ty->is_float || ty->bits != 32)) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s needs "
                               "the type f32", f32_only[i], insn->opcode);
         return false;
      }
   }

   return true;
}

/*
 * The value of an arithmetic operation that is not div.  A float mad or fma
 * with .rn is fused and rounded once, to nearest even: the operation is
 * exact, so that no pass splits it into a multiply and an add.  .ftz
 * flushes the denormals of the operands and of the result, and .sat
 * saturates the result.
 */
nir_def *
ptx_nir_mad_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   const struct ptx_nir_op *op, const struct ptx_nir_ty *ty,
                   const struct ptx_nir_ty *dst_ty, nir_def *a, nir_def *b,
                   nir_def *c)
{
   bool fp_mad = op->is_mad && ty->is_float;
   bool ftz = fp_mad && ty->bits == 32 && ptx_nir_has_modifier(insn, "ftz");
   uint32_t saved = ctx->b.fp_math_ctrl;
   nir_def *r;

   /*
    * CloudBSD fork: the float arithmetic of PTX is IEEE.  Every operation is
    * rounded once, to nearest even, and it is neither reassociated nor
    * contracted: the ISA says so of add, sub and mul, and a fused mad is
    * rounded once as well.  NIR reassociates the float arithmetic that is
    * not marked exact (the algebraic pass of NIR rewrites
    * fadd(fmul(a,b), fmul(a,c)) into fmul(a, fadd(b,c))), so every float
    * operation the builder makes is marked exact.  The division does the
    * same with nir_fp_no_fast_math.
    */
   if (ty->is_float)
      ctx->b.fp_math_ctrl |= nir_fp_exact;
   if (ftz) {
      a = ptx_nir_flush_denormal(ctx, a, ty);
      b = ptx_nir_flush_denormal(ctx, b, ty);
      c = ptx_nir_flush_denormal(ctx, c, ty);
   }
   r = ptx_nir_arith_result(ctx, op, dst_ty, ptx_nir_has_modifier(insn, "hi"), a, b, c);
   ctx->b.fp_math_ctrl = saved;
   if (ftz)
      r = ptx_nir_flush_denormal(ctx, r, ty);
   if (fp_mad && ptx_nir_has_modifier(insn, "sat"))
      r = nir_fsat(&ctx->b, r);

   return r;
}

/*
 * mul.rn.f16x2: the two halves of each operand multiply as the two halves of
 * the result (NAK's HMUL2).  The ISA's rounding mode is .rn, the only one
 * this compiler builds.
 */
bool
ptx_nir_lower_mul_f16x2(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                        const struct ptx_nir_ty *ty)
{
   nir_def *a, *b, *ua, *ub, *packed;

   if (!ptx_nir_require_isa_form(ctx, insn->line, PTX_NIR_ISA_FORM_MUL_F16))
      return false;
   if (!ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "mul.rn.f16x2 needs the rounding mode .rn");
      return false;
   }

   a = ptx_nir_operand_value(ctx, &insn->operands[1], ty, insn);
   b = ptx_nir_operand_value(ctx, &insn->operands[2], ty, insn);
   if (!a || !b)
      return false;

   /* The register is the packed pattern: unpack, multiply, pack back. */
   ua = nir_unpack_32_2x16(&ctx->b, a);
   ub = nir_unpack_32_2x16(&ctx->b, b);
   packed = nir_pack_32_2x16(&ctx->b, nir_fmul(&ctx->b, ua, ub));
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, packed,
                               insn->line);
}

enum arith_form
ptx_nir_lower_half_forms(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, struct ptx_nir_ty *ty)
{
   if (ty->type == PTX_TYPE_BF16) {
      ptx_nir_fail(ctx, insn->line, "the scalar bf16 form of %s is not "
                            "supported by this compiler: convert the operand "
                            "with cvt to f32 and use the f32 form",
                   insn->opcode);
      return ARITH_FORM_FAILED;
   }
   if (ty->type == PTX_TYPE_F16X2) {
      if (strcmp(insn->opcode, "mul")) {
         ptx_nir_fail(ctx, insn->line, "%s.rn.f16x2 is not supported by this "
                               "compiler: only mul.rn.f16x2 is; use %s.rn.f32 "
                               "if the half rounding is not required",
                      insn->opcode, insn->opcode);
         return ARITH_FORM_FAILED;
      }
      return ptx_nir_lower_mul_f16x2(ctx, insn, ty) ? ARITH_FORM_DONE : ARITH_FORM_FAILED;
   }
   if (ty->type == PTX_TYPE_BF16X2) {
      ptx_nir_fail(ctx, insn->line, "%s.rn.bf16x2 is not supported by this "
                            "compiler: convert the bf16 halves to f32 and use "
                            "%s.rn.f32 if the bf16 rounding is not required",
                   insn->opcode, insn->opcode);
      return ARITH_FORM_FAILED;
   }
   return ARITH_FORM_PLAIN;
}
