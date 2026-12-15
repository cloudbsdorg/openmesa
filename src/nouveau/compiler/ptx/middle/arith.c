/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/arith.c: the NIR builder of libnvptx (CloudBSD fork): mov and the
 * arithmetic of PTX (add, mad, div and the rest).
 */

#include "ptx_nir_private.h"
#include "ptx_nir_facts.h"

/*
 * The arithmetic operations of the module.  The PTX ISA says div and rem
 * of the integers truncate toward zero, so a signed rem is irem, not imod.
 */
static const struct ptx_nir_op ptx_nir_ariths[] = {
   { "add", nir_op_fadd, nir_op_iadd, nir_op_iadd, false, false, false, false },
   { "sub", nir_op_fsub, nir_op_isub, nir_op_isub, false, false, false, false },
   { "mul", nir_op_fmul, nir_op_imul, nir_op_imul, false, false, true, false },
   { "mad", nir_op_ffma, 0, 0, false, true, true, true },
   { "fma", nir_op_ffma, 0, 0, false, true, false, true },
   { "div", nir_op_fdiv, nir_op_idiv, nir_op_udiv, false, false, false, true },
   { "rem", 0, nir_op_irem, nir_op_umod, false, false, false, false },
   { "min", nir_op_fmin, nir_op_imin, nir_op_umin, false, false, false, false },
   { "max", nir_op_fmax, nir_op_imax, nir_op_umax, false, false, false, false },
};

/* The arithmetic operation a PTX opcode names, or NULL when it names none. */
const struct ptx_nir_op *
ptx_nir_arith_of_name(const char *name)
{
   return ptx_nir_op_of_name(ptx_nir_ariths, ARRAY_SIZE(ptx_nir_ariths), name);
}

/*
 * mov: the copy of a value.  cvta, the conversion of an address to the
 * address of a state space, is the same copy: an address is a byte offset
 * into the variable of its space, so the conversion does not change the
 * value, and the space of an address is named by the instruction that reads
 * or writes it.
 *
 * CloudBSD fork: the builder remembers the state space an address names.  A
 * cvta names it in its modifier; a mov copies it from the address it copies;
 * the value of an object is the space the object lives in.
 */
bool
ptx_nir_lower_mov(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_def *value;
   enum ptx_nir_space space = PTX_NIR_NSPACES;
   uint64_t known_value = 0;
   bool known;
   unsigned i;

   /* CloudBSD fork: a vector of registers on one side splits or packs. */
   if (insn->noperands == 2 && insn->operands[0].kind == PTX_OPERAND_VECTOR)
      return ptx_nir_lower_mov_vector(ctx, insn, &insn->operands[0]);
   if (insn->noperands == 2 && insn->operands[1].kind == PTX_OPERAND_VECTOR)
      return ptx_nir_lower_mov_vector(ctx, insn, &insn->operands[1]);

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   value = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!value)
      return false;

   /* CloudBSD fork: read the fact of the source before the write clears it. */
   known = ty.bits == 64 && !ty.is_float &&
           ptx_nir_known_value(ctx, &insn->operands[1], &known_value);

   if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name, value, insn->line))
      return false;

   /* Only a 64-bit value is an address. */
   if (ty.bits != 64)
      return true;

   if (known)
      ptx_nir_set_reg_known(ctx, insn->operands[0].name, known_value);

   if (!strcmp(insn->opcode, "cvta")) {
      for (i = 0; i < insn->nmodifiers; i++) {
         if (ptx_nir_space_of_modifier(insn->modifiers[i], &space))
            break;
      }
      /*
       * CloudBSD fork: an initialized .global object is constant data, and
       * the address of it stays the address of the constant data.
       */
      if (space == PTX_NIR_GLOBAL &&
          ptx_nir_operand_space(ctx, &insn->operands[1]) == PTX_NIR_CONST)
         space = PTX_NIR_CONST;
   } else {
      space = ptx_nir_operand_space(ctx, &insn->operands[1]);
   }

   if (space != PTX_NIR_NSPACES)
      ptx_nir_set_reg_space(ctx, insn->operands[0].name, space);

   return true;
}

/* The result of an arithmetic operation of the module. */
static nir_def *
arith_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
             const struct ptx_nir_ty *ty, bool hi, nir_def *a, nir_def *b,
             nir_def *c)
{
   nir_def *r;

   if (hi) {
      /* The high half of the product, and mad adds to it. */
      r = nir_build_alu2(&ctx->b,
                         ty->is_signed ? nir_op_imul_high : nir_op_umul_high,
                         a, b);
      return op->is_mad ? nir_iadd(&ctx->b, r, c) : r;
   }

   if (op->is_mad) {
      /* mad multiplies and adds: it is not one operation. */
      if (ty->is_float)
         return nir_build_alu3(&ctx->b, op->float_op, a, b, c);

      return nir_iadd(&ctx->b, nir_imul(&ctx->b, a, b), c);
   }

   if (ty->is_float)
      return nir_build_alu2(&ctx->b, op->float_op, a, b);
   if (ty->is_signed)
      return nir_build_alu2(&ctx->b, op->signed_op, a, b);

   return nir_build_alu2(&ctx->b, op->unsigned_op, a, b);
}

/* The forms of min and max: the widths and the modifiers. */
static bool
check_minmax_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  const struct ptx_nir_ty *ty);

/*
 * Does the instruction ask for a form the operation has?  The .hi and .lo
 * halves exist for the integer mul and mad only, and a float has no rem.
 */
static bool
check_arith_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 const struct ptx_nir_op *op, const struct ptx_nir_ty *ty)
{
   static const char *const halves[] = { "hi", "lo" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(halves); i++) {
      if (ptx_nir_has_modifier(insn, halves[i]) && !op->has_hi) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s has no .%s form",
                      insn->opcode, halves[i]);
         return false;
      }
   }

   if (ptx_nir_has_modifier(insn, "hi") && ptx_nir_has_modifier(insn, "wide")) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s names both .hi and .wide",
                   insn->opcode);
      return false;
   }

   for (i = 0; i < ARRAY_SIZE(halves); i++) {
      if (ty->is_float && ptx_nir_has_modifier(insn, halves[i])) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s with .%s needs an integer "
                               "type", insn->opcode, halves[i]);
         return false;
      }
   }

   if (ty->is_float && !op->float_op) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s has no form for floats",
                   insn->opcode);
      return false;
   }

   /*
    * The flush to zero of the denormals is modelled by div.rn and by the
    * fused mad only; the other float operations would drop it, which changes
    * the result of a denormal operand.
    */
   if (ty->is_float && !op->models_ftz && ptx_nir_has_modifier(insn, "ftz")) {
      ptx_nir_fail(ctx, insn->line, "the modifier ftz of the instruction %s is "
                            "not supported by this compiler: only div.rn and "
                            "the fused mad flush the denormals; remove .ftz to "
                            "compile with the denormals kept", insn->opcode);
      return false;
   }

   return check_minmax_form(ctx, insn, ty);
}

/* The forms of min and max: the widths and the modifiers. */
static bool
check_minmax_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  const struct ptx_nir_ty *ty)
{
   /*
    * The integers are 32 bits and the floats 32 or 64 (NAK's IMNMX takes
    * 32-bit integers and its FMNMX and DMNMX the floats).
    */
   if (!strcmp(insn->opcode, "min") || !strcmp(insn->opcode, "max")) {
      if (ty->is_float && ty->bits != 32 && ty->bits != 64) {
         ptx_nir_fail(ctx, insn->line, "%s of f%u is not supported by this "
                               "compiler: f32 and f64 are", insn->opcode,
                      ty->bits);
         return false;
      }
      if (!ty->is_float && ty->bits != 32) {
         ptx_nir_fail(ctx, insn->line, "%s of %u-bit integers is not supported "
                               "by this compiler: s32 and u32 are",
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
   }

   return true;
}

/* Flush a denormal float (given as bits) to the zero of its sign. */
static nir_def *
flush_denormal(struct ptx_nir_ctx *ctx, nir_def *x)
{
   nir_builder *b = &ctx->b;
   nir_def *mag = nir_iand_imm(b, x, 0x7fffffff);

   return nir_bcsel(b, nir_ult(b, mag, nir_imm_int(b, 0x00800000)),
                    nir_iand_imm(b, x, 0x80000000), x);
}

/*
 * div.f32.  The ISA (div) has three forms: .rn is IEEE division, correctly
 * rounded to nearest even; .approx and .full may use the reciprocal, which
 * is what NAK makes of a plain fdiv.  A div.f32 with none of them is
 * refused: the ISA requires one of the three.  .ftz flushes the denormals
 * of the operands and of the result of the .rn form to zero.
 */
static nir_def *
div_f32(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, nir_def *a,
        nir_def *b)
{
   bool ftz = ptx_nir_has_modifier(insn, "ftz");
   nir_def *r;

   if (ptx_nir_has_modifier(insn, "approx") || ptx_nir_has_modifier(insn, "full"))
      return nir_fdiv(&ctx->b, a, b);

   if (!ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "div.f32 needs a form: .rn (IEEE), .approx or "
                            ".full; write div.rn.f32 for IEEE division");
      return NULL;
   }

   if (ftz) {
      a = flush_denormal(ctx, a);
      b = flush_denormal(ctx, b);
   }
   r = ptx_nir_div_rn_f32(&ctx->b, a, b, NULL, NULL);
   return ftz ? flush_denormal(ctx, r) : r;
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
static bool
check_fmad_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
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
static nir_def *
mad_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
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
      a = flush_denormal(ctx, a);
      b = flush_denormal(ctx, b);
      c = flush_denormal(ctx, c);
   }
   r = arith_result(ctx, op, dst_ty, ptx_nir_has_modifier(insn, "hi"), a, b, c);
   ctx->b.fp_math_ctrl = saved;
   if (ftz)
      r = flush_denormal(ctx, r);
   if (fp_mad && ptx_nir_has_modifier(insn, "sat"))
      r = nir_fsat(&ctx->b, r);

   return r;
}

/* The checks of an arithmetic instruction; its type goes to ty. */
static bool
check_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_nir_op *op, struct ptx_nir_ty *ty)
{
   bool float_mad = op->is_mad && (ptx_nir_has_modifier(insn, "f32") ||
                                   ptx_nir_has_modifier(insn, "f64"));

   return ptx_nir_check_form(ctx, insn, op->is_mad ? 4 : 3, true) &&
          ptx_nir_refuse_modifiers(ctx, insn, float_mad) &&
          ptx_nir_ty_of_insn(ctx, insn, ty) && check_arith_form(ctx, insn, op, ty) &&
          (!op->is_mad || check_fmad_form(ctx, insn, ty));
}

/*
 * CloudBSD fork: the sum or the difference of two facts is a fact.  It is
 * read before the destination is written: the write clears the fact of the
 * register, and the destination may be one of the sources.
 */
static bool
sum_fact(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
         const struct ptx_nir_ty *dst_ty, uint64_t *value)
{
   bool is_add = !strcmp(insn->opcode, "add");
   bool is_sub = !strcmp(insn->opcode, "sub");
   uint64_t a, b;

   if (dst_ty->is_float || dst_ty->bits != 64 || (!is_add && !is_sub) ||
       ptx_nir_has_modifier(insn, "wide"))
      return false;

   if (!ptx_nir_known_value(ctx, &insn->operands[1], &a) ||
       !ptx_nir_known_value(ctx, &insn->operands[2], &b))
      return false;

   *value = is_add ? a + b : a - b;
   return true;
}

/*
 * CloudBSD fork: an address plus or minus an offset is still an address of
 * the same state space, so an add or a sub of a 64-bit integer keeps the
 * space of an operand that names one.  Any other arithmetic makes it
 * unknown.  The space is read before the destination is written, which
 * clears it: the destination may be one of the sources.
 */
static enum ptx_nir_space
sum_space(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          const struct ptx_nir_ty *dst_ty)
{
   bool is_add = !strcmp(insn->opcode, "add");
   bool is_sub = !strcmp(insn->opcode, "sub");
   enum ptx_nir_space space;

   if (dst_ty->is_float || dst_ty->bits != 64 || (!is_add && !is_sub))
      return PTX_NIR_NSPACES;

   space = ptx_nir_operand_space(ctx, &insn->operands[1]);
   if (space == PTX_NIR_NSPACES && is_add)
      space = ptx_nir_operand_space(ctx, &insn->operands[2]);

   return space;
}

/* Write the result into its register; a sum of addresses keeps what it knew. */
static bool
store_sum(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          const struct ptx_nir_ty *dst_ty, nir_def *r)
{
   enum ptx_nir_space space = sum_space(ctx, insn, dst_ty);
   uint64_t value = 0;
   bool known = sum_fact(ctx, insn, dst_ty, &value);

   if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line))
      return false;

   if (space != PTX_NIR_NSPACES)
      ptx_nir_set_reg_space(ctx, insn->operands[0].name, space);
   if (known)
      ptx_nir_set_reg_known(ctx, insn->operands[0].name, value);
   return true;
}

/*
 * mul.rn.f16x2: the two halves of each operand multiply as the two halves of
 * the result (NAK's HMUL2).  The ISA's rounding mode is .rn, the only one
 * this compiler builds.
 */
static bool
lower_mul_f16x2(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_ty *ty)
{
   nir_def *a, *b, *ua, *ub, *packed;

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

/* The arithmetic of the module: add, sub, mul, mad, fma, div and rem. */
bool
ptx_nir_lower_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    const struct ptx_nir_op *op)
{
   struct ptx_nir_ty ty;
   struct ptx_nir_ty dst_ty;
   struct ptx_nir_ty src_ty;
   bool wide = ptx_nir_has_modifier(insn, "wide");
   nir_def *a, *b, *c = NULL, *r;

   if (!check_arith(ctx, insn, op, &ty))
      return false;

   if (ty.type == PTX_TYPE_BF16) {
      ptx_nir_fail(ctx, insn->line, "the scalar bf16 form of %s is not "
                            "supported by this compiler: convert the operand "
                            "with cvt to f32 and use the f32 form",
                   insn->opcode);
      return false;
   }
   if (ty.type == PTX_TYPE_F16X2) {
      if (strcmp(insn->opcode, "mul")) {
         ptx_nir_fail(ctx, insn->line, "%s.rn.f16x2 is not supported by this "
                               "compiler: only mul.rn.f16x2 is; use %s.rn.f32 "
                               "if the half rounding is not required",
                      insn->opcode, insn->opcode);
         return false;
      }
      return lower_mul_f16x2(ctx, insn, &ty);
   }
   if (ty.type == PTX_TYPE_BF16X2) {
      ptx_nir_fail(ctx, insn->line, "%s.rn.bf16x2 is not supported by this "
                            "compiler: convert the bf16 halves to f32 and use "
                            "%s.rn.f32 if the bf16 rounding is not required",
                   insn->opcode, insn->opcode);
      return false;
   }

   /*
    * The result has the width of the register it goes into: a widening
    * operation names 32-bit operands and writes 64 bits.  Its sign and its
    * kind come from the type of the instruction.
    */
   if (!ptx_nir_reg_ty(ctx, insn->operands[0].name, &dst_ty, insn->line))
      return false;
   dst_ty.is_float = ty.is_float;
   dst_ty.is_signed = ty.is_signed;

   /* A widening operation takes 32-bit operands and gives a 64-bit result. */
   src_ty = ty;
   if (wide)
      src_ty.bits = 32;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &src_ty, insn);
   b = ptx_nir_operand_value(ctx, &insn->operands[2], &src_ty, insn);
   if (!a || !b)
      return false;

   if (op->is_mad) {
      c = ptx_nir_operand_value(ctx, &insn->operands[3], &src_ty, insn);
      if (!c)
         return false;
   }

   if (wide) {
      a = ptx_nir_widen(ctx, a, &src_ty, dst_ty.bits);
      b = ptx_nir_widen(ctx, b, &src_ty, dst_ty.bits);
      if (c)
         c = ptx_nir_widen(ctx, c, &src_ty, dst_ty.bits);
   }

   if (!strcmp(insn->opcode, "div") && ty.is_float && ty.bits == 32) {
      r = div_f32(ctx, insn, a, b);
      if (!r)
         return false;
   } else {
      r = mad_result(ctx, insn, op, &ty, &dst_ty, a, b, c);
   }

   return store_sum(ctx, insn, &dst_ty, r);
}

/*
 * neg: the negation of a value.  A float is a sign flip, which is what fneg
 * is, so a NaN keeps its payload and a zero its sign; an integer is the two's
 * complement negation, which wraps as the ISA says.  .ftz flushes a denormal
 * operand and result to the zero of their sign, and is a form of the floats
 * alone.
 */
bool
ptx_nir_lower_neg(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool ftz;
   nir_def *a, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;

   ftz = ptx_nir_has_modifier(insn, "ftz");
   if (ftz && !ty.is_float) {
      ptx_nir_fail(ctx, insn->line, "the modifier .ftz is a form of the floats of "
                            "neg only");
      return false;
   }

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!a)
      return false;

   if (ftz)
      a = flush_denormal(ctx, a);
   r = nir_build_alu1(&ctx->b, ty.is_float ? nir_op_fneg : nir_op_ineg, a);
   if (ftz)
      r = flush_denormal(ctx, r);

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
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
   bool approx, ftz;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;

   if (!ty.is_float || ty.bits != 32) {
      ptx_nir_fail(ctx, insn->line, "the instruction rcp is supported for f32 only");
      return false;
   }

   approx = ptx_nir_has_modifier(insn, "approx");
   ftz = ptx_nir_has_modifier(insn, "ftz");

   if (!approx && !ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "rcp.f32 needs a form: .rn (the reciprocal "
                            "rounded to nearest even) or .approx");
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   if (ftz)
      x = flush_denormal(ctx, x);

   if (approx)
      r = nir_frcp(&ctx->b, x);
   else
      r = ptx_nir_div_rn_f32(&ctx->b, nir_imm_float(&ctx->b, 1.0f), x, NULL,
                             NULL);

   if (ftz)
      r = flush_denormal(ctx, r);

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
