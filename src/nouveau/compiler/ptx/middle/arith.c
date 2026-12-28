/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/arith.c: the NIR builder of libnvptx (CloudBSD fork): mov and the
 * arithmetic of PTX (add, mad, div and the rest).
 */

#include "ptx_nir_insns.h"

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
   bool conflict;
   unsigned i;

   /* CloudBSD fork: a vector on one side packs or unpacks (vecmov.c). */
   if (insn->noperands == 2 &&
       (insn->operands[0].kind == PTX_OPERAND_VECTOR ||
        insn->operands[1].kind == PTX_OPERAND_VECTOR))
      return ptx_nir_lower_mov_vector(ctx, insn);

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   value = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!value)
      return false;

   /*
    * The space is read before the store: "mov %rd2, %rd2" and "add %rd2,
    * %rd2, 4" write the register they read, and the store makes its space
    * unknown.
    */
   if (ty.bits == 64) {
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
   }

   conflict = ty.bits == 64 && strcmp(insn->opcode, "cvta") &&
              ptx_nir_operand_conflicts(ctx, &insn->operands[1]);
   if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name, value, insn->line))
      return false;

   if (space != PTX_NIR_NSPACES)
      ptx_nir_set_reg_space(ctx, insn->operands[0].name, space);
   else if (conflict)
      ptx_nir_set_reg_conflict(ctx, insn->operands[0].name);

   return true;
}

/* The result of an arithmetic operation of the module. */
nir_def *
ptx_nir_arith_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
                     const struct ptx_nir_ty *ty, bool hi, nir_def *a,
                     nir_def *b, nir_def *c)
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

/*
 * Does the instruction ask for a form the operation has?  The .hi and .lo
 * halves exist for the integer mul and mad only, and a float has no rem.
 */
/* The widths of the operands of a .wide form: the 32-bit one and the 16-bit one. */
enum { WIDE_NARROW_BITS = 16, WIDE_FULL_BITS = 32 };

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

   /* The .ftz is a form of the floats: an integer add or mul names none. */
   if (!ty->is_float && ptx_nir_has_modifier(insn, "ftz")) {
      ptx_nir_fail(ctx, insn->line, "the modifier ftz of the instruction %s "
                            "exists for the floats, not for %s: drop .ftz",
                   insn->opcode, ptx_type_name(ty->type));
      return false;
   }

   /* The .ftz of the ISA is a form of the f32 (and of the halves, which have their own flush). */
   if (ty->is_float && ty->bits == 64 && !op->is_mad &&
       ptx_nir_has_modifier(insn, "ftz")) {
      ptx_nir_fail(ctx, insn->line, "the modifier ftz of the instruction %s "
                            "exists for f32, not for .f64: drop .ftz",
                   insn->opcode);
      return false;
   }

   return ptx_nir_check_minmax_form(ctx, insn, ty);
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
          (!op->is_mad || ptx_nir_check_fmad_form(ctx, insn, ty));
}

/*
 * CloudBSD fork: an address plus or minus an offset is still an address of
 * the same state space, so an add or a sub of a 64-bit integer keeps the
 * space of an operand that names one.  Any other arithmetic makes it
 * unknown.
 */
static enum ptx_nir_space
address_space_of_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                        const struct ptx_nir_ty *dst_ty, bool *conflict)
{
   bool is_add = !strcmp(insn->opcode, "add");
   bool is_sub = !strcmp(insn->opcode, "sub");
   enum ptx_nir_space space;

   *conflict = false;
   if (dst_ty->is_float || dst_ty->bits != 64 || (!is_add && !is_sub))
      return PTX_NIR_NSPACES;

   /* An address that has two spaces on the ways into the code has none to give. */
   if (ptx_nir_operand_conflicts(ctx, &insn->operands[1]) ||
       (is_add && ptx_nir_operand_conflicts(ctx, &insn->operands[2]))) {
      *conflict = true;
      return PTX_NIR_NSPACES;
   }

   space = ptx_nir_operand_space(ctx, &insn->operands[1]);
   if (is_add) {
      enum ptx_nir_space other = ptx_nir_operand_space(ctx, &insn->operands[2]);

      /* Two addresses of two spaces have no space as a sum. */
      if (space != PTX_NIR_NSPACES && other != PTX_NIR_NSPACES &&
          space != other) {
         *conflict = true;
         return PTX_NIR_NSPACES;
      }
      if (space == PTX_NIR_NSPACES)
         space = other;
   }

   return space;
}

/* The result of an arithmetic instruction goes to its register, with the space of the address. */
static bool
store_arith_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   nir_def *r, const struct ptx_nir_ty *dst_ty)
{
   bool conflict;
   /* The space is read before the store: the result may go to a source. */
   enum ptx_nir_space space = address_space_of_result(ctx, insn, dst_ty,
                                                      &conflict);

   if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line))
      return false;

   if (conflict)
      ptx_nir_set_reg_conflict(ctx, insn->operands[0].name);
   else if (space != PTX_NIR_NSPACES)
      ptx_nir_set_reg_space(ctx, insn->operands[0].name, space);

   return true;
}

/*
 * PTX ISA 9.7.1.4 (mul) and 9.7.1.5 (mad), the .wide form: the operands are 16
 * or 32 bits and the result is a register of twice their width.  The form of
 * 32 bits has always been taken with any type of 32 bits, as it is here.
 */
static bool
wide_operands(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              struct ptx_nir_ty *src_ty, const struct ptx_nir_ty *dst_ty)
{
   if (src_ty->bits != WIDE_NARROW_BITS) {
      src_ty->bits = WIDE_FULL_BITS;
      return true;
   }

   if (dst_ty->bits == 2 * WIDE_NARROW_BITS)
      return true;
   ptx_nir_fail(ctx, insn->line, "the instruction %s.wide of a 16-bit type "
                         "writes a 32-bit register, and %s is %u bits",
                insn->opcode, insn->operands[0].name, dst_ty->bits);
   return false;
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
      return ptx_nir_lower_mul_f16x2(ctx, insn, &ty);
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

   /* A widening operation takes the operands of its type and gives twice the width. */
   src_ty = ty;
   if (wide && !wide_operands(ctx, insn, &src_ty, &dst_ty))
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &src_ty, insn);
   b = ptx_nir_operand_value(ctx, &insn->operands[2], &src_ty, insn);
   if (!a || !b)
      return false;

   /* The addend of mad.wide has the width of the result (PTX ISA 9.7.1.5). */
   if (op->is_mad) {
      c = ptx_nir_operand_value(ctx, &insn->operands[3], wide ? &dst_ty : &src_ty, insn);
      if (!c)
         return false;
   }

   if (wide) {
      a = ptx_nir_widen(ctx, a, &src_ty, dst_ty.bits);
      b = ptx_nir_widen(ctx, b, &src_ty, dst_ty.bits);
   }

   if (!strcmp(insn->opcode, "div") && ty.is_float && ty.bits == 32) {
      r = ptx_nir_div_f32(ctx, insn, a, b);
      if (!r)
         return false;
   } else {
      r = ptx_nir_mad_result(ctx, insn, op, &ty, &dst_ty, a, b, c);
   }

   return store_arith_result(ctx, insn, r, &dst_ty);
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
   if (ftz && !ptx_nir_has_ftz_form(&ty)) {
      ptx_nir_fail(ctx, insn->line, "neg.ftz exists for f32, f16 and f16x2, "
                            "not for .%s: drop .ftz", ptx_type_name(ty.type));
      return false;
   }

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!a)
      return false;

   if (ftz)
      a = ptx_nir_flush_denormal(ctx, a, &ty);
   if (ty.type == PTX_TYPE_F16X2 || ty.type == PTX_TYPE_BF16X2)
      r = nir_ixor(&ctx->b, a, nir_imm_int(&ctx->b, PTX_NIR_F16X2_SIGNS));
   else
      r = nir_build_alu1(&ctx->b, ty.is_float ? nir_op_fneg : nir_op_ineg, a);
   if (ftz)
      r = ptx_nir_flush_denormal(ctx, r, &ty);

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

   if (ty.is_float && ty.bits == 64)
      return ptx_nir_lower_rcp_f64(ctx, insn, &ty);
   if (ty.type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "the instruction rcp is supported for f32 and f64 only");
      return false;
   }

   approx = ptx_nir_has_modifier(insn, "approx");
   ftz = ptx_nir_has_modifier(insn, "ftz");

   if (!approx && !ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "rcp.f32 needs a form: .rn (the reciprocal "
                            "rounded to nearest even) or .approx");
      return false;
   }
   if (approx && ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "rcp.f32 names both .rn and .approx: write "
                            "one of them");
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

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
