/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/bitwise.c: the NIR builder of libnvptx (CloudBSD fork): bitwise
 * operations, comparisons (setp) and conversions (cvt).
 */

#include "ptx_nir_private.h"

/* The comparisons of the module. */
static const struct ptx_nir_op ptx_nir_cmps[] = {
   { "eq", nir_op_feq, nir_op_ieq, nir_op_ieq, false, false },
   { "ne", nir_op_fneo, nir_op_ine, nir_op_ine, false, false },
   { "lt", nir_op_flt, nir_op_ilt, nir_op_ult, false, false },
   { "le", nir_op_fge, nir_op_ige, nir_op_uge, true, false },
   { "gt", nir_op_flt, nir_op_ilt, nir_op_ult, true, false },
   { "ge", nir_op_fge, nir_op_ige, nir_op_uge, false, false },
   { "lo", 0, 0, nir_op_ult, false, false },
   { "ls", 0, 0, nir_op_uge, true, false },
   { "hi", 0, 0, nir_op_ult, true, false },
   { "hs", 0, 0, nir_op_uge, false, false },
};

/*
 * The unordered comparisons of PTX, which are true when an operand is NaN
 * (num and nan test for NaN).  NIR has an unordered form of each.
 */
struct ptx_nir_unordered {
   const char *name;
   nir_op op; /* the NIR operation, or 0 for num and nan */
   bool swap; /* the operands are exchanged */
   bool test_nan; /* num and nan: the test is for a NaN operand */
   bool want_nan; /* nan holds when an operand is NaN, num when neither is */
};

static const struct ptx_nir_unordered ptx_nir_unordered_cmps[] = {
   { "equ", nir_op_fequ, false, false, false },
   { "neu", nir_op_fneu, false, false, false },
   { "ltu", nir_op_fltu, false, false, false },
   { "leu", nir_op_fgeu, true, false, false },
   { "gtu", nir_op_fltu, true, false, false },
   { "geu", nir_op_fgeu, false, false, false },
   { "num", 0, false, true, false },
   { "nan", 0, false, true, true },
};

/* The unordered comparison a setp names, or NULL. */
static const struct ptx_nir_unordered *
setp_unordered(const struct ptx_insn *insn)
{
   unsigned i, j;

   for (i = 0; i < insn->nmodifiers; i++) {
      for (j = 0; j < ARRAY_SIZE(ptx_nir_unordered_cmps); j++) {
         if (!strcmp(insn->modifiers[i], ptx_nir_unordered_cmps[j].name))
            return &ptx_nir_unordered_cmps[j];
      }
   }

   return NULL;
}

/* Does a setp name an unordered comparison and one more, ordered or not? */
static bool
names_two_comparisons(const struct ptx_insn *insn)
{
   unsigned i, j, n = 0;

   for (i = 0; i < insn->nmodifiers; i++) {
      bool cmp = ptx_nir_op_of_name(ptx_nir_cmps, ARRAY_SIZE(ptx_nir_cmps),
                                    insn->modifiers[i]) != NULL;

      for (j = 0; j < ARRAY_SIZE(ptx_nir_unordered_cmps); j++)
         cmp |= !strcmp(insn->modifiers[i], ptx_nir_unordered_cmps[j].name);
      n += cmp;
   }

   return n > 1;
}

/*
 * The first modifier of a setp that is no comparison and no type, or NULL:
 * next to an unordered comparison it is the comparison that does not exist.
 */
static const char *
setp_stray_modifier(const struct ptx_insn *insn)
{
   unsigned i, j;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *mod = insn->modifiers[i];
      struct ptx_nir_ty ty;
      bool known = ptx_nir_ty_of_modifier(mod, &ty) ||
                   ptx_nir_op_of_name(ptx_nir_cmps, ARRAY_SIZE(ptx_nir_cmps),
                                      mod) != NULL;

      for (j = 0; j < ARRAY_SIZE(ptx_nir_unordered_cmps); j++)
         known |= !strcmp(mod, ptx_nir_unordered_cmps[j].name);
      if (!known)
         return mod;
   }

   return NULL;
}

/* The result of an unordered comparison of two floats. */
static nir_def *
unordered_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_unordered *cmp,
                 nir_def *a, nir_def *b)
{
   nir_builder *bld = &ctx->b;
   uint32_t saved = bld->fp_math_ctrl;
   nir_def *r;

   /* The value of a comparison with NaN must not change under a pass of NIR. */
   bld->fp_math_ctrl |= nir_fp_exact;
   if (cmp->test_nan) {
      nir_def *a_nan = nir_fneu(bld, a, a);
      nir_def *b_nan = nir_fneu(bld, b, b);

      r = nir_ior(bld, a_nan, b_nan);
      if (!cmp->want_nan)
         r = nir_inot(bld, r);
   } else {
      r = nir_build_alu2(bld, cmp->op, cmp->swap ? b : a, cmp->swap ? a : b);
   }
   bld->fp_math_ctrl = saved;

   return r;
}

/*
 * and, or, xor, not, shl and shr.  The shifts follow the ISA: a shift count
 * of the width of the type or more gives zero (a signed shr gives the sign
 * bits), where NIR leaves the count modulo the width.
 */
bool
ptx_nir_lower_bitwise(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *op = insn->opcode;
   bool is_shift = !strcmp(op, "shl") || !strcmp(op, "shr");
   bool is_not = !strcmp(op, "not");
   nir_builder *b = &ctx->b;
   struct ptx_nir_ty ty, cnt_ty = { 32, false, false };
   nir_def *x, *y = NULL, *r;

   if (!ptx_nir_check_form(ctx, insn, is_not ? 2 : 3, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   if (ty.is_float) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not take a float type",
                   op);
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!is_not)
      y = ptx_nir_operand_value(ctx, &insn->operands[2], is_shift ? &cnt_ty : &ty,
                                insn);
   if (!x || (!is_not && !y))
      return false;

   if (is_not && insn->nmodifiers && ptx_nir_has_modifier(insn, "pred")) {
      /* A predicate holds 0 or 1: its complement is 1 or 0, not all ones. */
      r = nir_b2i32(b, nir_ieq_imm(b, x, 0));
   } else if (is_not) {
      r = nir_inot(b, x);
   } else if (!strcmp(op, "and")) {
      r = nir_iand(b, x, y);
   } else if (!strcmp(op, "or")) {
      r = nir_ior(b, x, y);
   } else if (!strcmp(op, "xor")) {
      r = nir_ixor(b, x, y);
   } else {
      nir_def *over = nir_uge_imm(b, y, ty.bits);
      nir_def *count = nir_u2u32(b, nir_iand_imm(b, y, ty.bits - 1));

      if (!strcmp(op, "shl")) {
         r = nir_bcsel(b, over, nir_imm_intN_t(b, 0, ty.bits),
                       nir_ishl(b, x, count));
      } else if (ty.is_signed) {
         r = nir_bcsel(b, over, nir_ishr_imm(b, x, ty.bits - 1),
                       nir_ishr(b, x, count));
      } else {
         r = nir_bcsel(b, over, nir_imm_intN_t(b, 0, ty.bits),
                       nir_ushr(b, x, count));
      }
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* The result of a comparison of the module. */
static nir_def *
compare_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
               const struct ptx_nir_ty *ty, nir_def *a, nir_def *b, unsigned line)
{
   nir_op alu_op;
   nir_def *x = a;
   nir_def *y = b;

   if (ty->is_float)
      alu_op = op->float_op;
   else if (ty->is_signed && op->signed_op)
      alu_op = op->signed_op;
   else
      alu_op = op->unsigned_op;

   if (!alu_op) {
      ptx_nir_fail(ctx, line, "the comparison %s does not exist for floats", op->name);
      return NULL;
   }

   if (op->swap) {
      x = b;
      y = a;
   }

   return nir_build_alu2(&ctx->b, alu_op, x, y);
}

/*
 * The comparison a setp names.  One of the modifiers names the comparison
 * and another one names the type.  A modifier that names neither is a name
 * the builder does not know: it is the comparison the instruction should
 * have named, and it does not exist.
 */
static const struct ptx_nir_op *
setp_comparison(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *unknown = NULL;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *mod = insn->modifiers[i];
      struct ptx_nir_ty mod_ty;
      const struct ptx_nir_op *op =
         ptx_nir_op_of_name(ptx_nir_cmps, ARRAY_SIZE(ptx_nir_cmps), mod);

      if (op)
         return op;

      if (!unknown && !ptx_nir_ty_of_modifier(mod, &mod_ty))
         unknown = mod;
   }

   if (!unknown) {
      ptx_nir_fail(ctx, insn->line, "the instruction setp does not name its "
                            "comparison");
      return NULL;
   }

   ptx_nir_fail(ctx, insn->line, "the comparison %s does not exist", unknown);
   return NULL;
}

/* setp: the comparison of two values. */
bool
ptx_nir_lower_setp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   const struct ptx_nir_op *op;
   const struct ptx_nir_unordered *unordered;
   nir_def *a, *b, *r;

   if (!ptx_nir_check_form(ctx, insn, 3, true) || !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   unordered = setp_unordered(insn);
   if (unordered && !ty.is_float) {
      ptx_nir_fail(ctx, insn->line, "the comparison %s needs a float type: an "
                   "integer is never NaN, use the ordered comparison",
                   unordered->name);
      return false;
   }

   if (unordered && setp_stray_modifier(insn)) {
      ptx_nir_fail(ctx, insn->line, "the comparison %s does not exist",
                   setp_stray_modifier(insn));
      return false;
   }

   if (unordered && names_two_comparisons(insn)) {
      ptx_nir_fail(ctx, insn->line, "the instruction setp names two comparisons "
                   "(%s and another one): it names one", unordered->name);
      return false;
   }

   op = unordered ? NULL : setp_comparison(ctx, insn);
   if (!unordered && !op)
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   b = ptx_nir_operand_value(ctx, &insn->operands[2], &ty, insn);
   if (!a || !b)
      return false;

   if (unordered)
      r = unordered_result(ctx, unordered, a, b);
   else
      r = compare_result(ctx, op, &ty, a, b, insn->line);
   if (!r)
      return false;

   /* A predicate is a 32-bit register that holds 0 or 1. */
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, nir_b2i32(&ctx->b, r),
                        insn->line);
}

/* The value converted from the type of the source to the one of the result. */
static nir_def *
convert_value(struct ptx_nir_ctx *ctx, nir_def *value,
              const struct ptx_nir_ty *src, const struct ptx_nir_ty *dst)
{
   /*
    * A bf16 is a float whose NIR value is its bits.  Every conversion that
    * touches one goes through f32: bf2f reads it, f2bf writes it (both round
    * to nearest even), and the other endpoint converts as usual.
    */
   if (src->type == PTX_TYPE_BF16 || dst->type == PTX_TYPE_BF16) {
      const struct ptx_nir_ty f32 = { 32, true, true, PTX_TYPE_F32 };

      if (src->type == PTX_TYPE_BF16)
         value = nir_bf2f(&ctx->b, value);
      else
         value = convert_value(ctx, value, src, &f32);

      if (dst->type == PTX_TYPE_BF16)
         return nir_f2bf(&ctx->b, value);

      return convert_value(ctx, value, &f32, dst);
   }

   if (src->is_float && dst->is_float)
      return nir_f2fN(&ctx->b, value, dst->bits);
   if (src->is_float && dst->is_signed)
      return nir_f2iN(&ctx->b, value, dst->bits);
   if (src->is_float)
      return nir_f2uN(&ctx->b, value, dst->bits);
   if (dst->is_float && src->is_signed)
      return nir_i2fN(&ctx->b, value, dst->bits);
   if (dst->is_float)
      return nir_u2fN(&ctx->b, value, dst->bits);
   if (src->is_signed)
      return nir_i2iN(&ctx->b, value, dst->bits);

   return nir_u2uN(&ctx->b, value, dst->bits);
}

/* cvt: the conversion of a value. */
bool
ptx_nir_lower_cvt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty dst, src;
   bool have_dst = false, have_src = false;
   nir_def *value, *r;
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;

   /* The type modifiers name the destination and then the source. */
   for (i = 0; i < insn->nmodifiers; i++) {
      struct ptx_nir_ty ty;

      if (!ptx_nir_ty_of_modifier(insn->modifiers[i], &ty))
         continue;

      if (!have_dst) {
         dst = ty;
         have_dst = true;
      } else if (!have_src) {
         src = ty;
         have_src = true;
      }
   }

   if (!have_dst) {
      ptx_nir_fail(ctx, insn->line, "the instruction cvt does not name the type of "
                            "its result");
      return false;
   }

   if (!have_src)
      src = dst;

   if (dst.type == PTX_TYPE_F16X2 || dst.type == PTX_TYPE_BF16X2 ||
       src.type == PTX_TYPE_F16X2 || src.type == PTX_TYPE_BF16X2) {
      ptx_nir_fail(ctx, insn->line, "the packed half conversion of cvt is not "
                            "supported yet: convert the halves one by one");
      return false;
   }

   /* rzi rounds to an integer: for an integer result f2i does it, no more. */
   if (dst.is_float && ptx_nir_has_modifier(insn, "rzi")) {
      ptx_nir_fail(ctx, insn->line, "the modifier rzi of the instruction cvt is not "
                            "supported yet for a float result");
      return false;
   }

   value = ptx_nir_operand_value(ctx, &insn->operands[1], &src, insn);
   if (!value)
      return false;

   /*
    * CloudBSD fork: a conversion that touches a float is exact too: the
    * value of a float must not change under a pass of NIR.
    */
   if (src.is_float || dst.is_float) {
      uint32_t saved = ctx->b.fp_math_ctrl;

      ctx->b.fp_math_ctrl |= nir_fp_exact;
      r = convert_value(ctx, value, &src, &dst);
      ctx->b.fp_math_ctrl = saved;
   } else {
      r = convert_value(ctx, value, &src, &dst);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/*
 * selp: the value a when the predicate holds and b when it does not.  A
 * predicate is a .pred register, which the builder keeps as a 32-bit value of
 * 0 or 1: the guard of an instruction reads it the same way.  The operand may
 * carry a '!' (the ISA's negated predicate), which selects the other way.
 */
bool
ptx_nir_lower_selp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_def *a, *b, *p, *r;

   if (!ptx_nir_check_form(ctx, insn, 4, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   /* The predicate operand is a .pred register, with the ISA's '!'. */
   p = ptx_nir_predicate_value(ctx, &insn->operands[3], insn);
   if (!p)
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   b = ptx_nir_operand_value(ctx, &insn->operands[2], &ty, insn);
   if (!a || !b)
      return false;

   r = nir_build_alu3(&ctx->b, nir_op_bcsel, p, a, b);
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/*
 * bfe: the bit field of a, at a position and of a length.  The ISA lets the
 * field run past the width of the register; NIR's field takes only the ones
 * that fit, so the builder lowers the form whose position and length are
 * constants inside the width and refuses the others, rather than build a
 * value the ISA does not give.
 */
bool
ptx_nir_lower_bfe(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   int64_t pos, len;
   nir_def *base, *r;

   if (!ptx_nir_check_form(ctx, insn, 4, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   if (ty.is_float || ty.bits != 32) {
      ptx_nir_fail(ctx, insn->line, "the instruction bfe takes a 32-bit integer: "
                            "the type %s is not supported yet", ptx_type_name(ty.type));
      return false;
   }

   if (insn->operands[2].kind != PTX_OPERAND_IMM_INT ||
       insn->operands[3].kind != PTX_OPERAND_IMM_INT) {
      ptx_nir_fail(ctx, insn->line, "the bit field of bfe is not constant");
      return false;
   }

   pos = insn->operands[2].imm;
   len = insn->operands[3].imm;
   /* Compare without adding: pos + len overflows for a hostile position. */
   if (pos < 0 || len < 0 || pos > (int64_t)ty.bits ||
       len > (int64_t)ty.bits - pos) {
      ptx_nir_fail(ctx, insn->line, "the bit field of bfe is not supported yet: "
                            "its position %lld and length %lld run past the %u "
                            "bits of the register", (long long)pos,
                   (long long)len, ty.bits);
      return false;
   }

   base = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!base)
      return false;

   r = nir_build_alu3(&ctx->b,
                      ty.is_signed ? nir_op_ibitfield_extract
                                   : nir_op_ubitfield_extract,
                      base, nir_imm_int(&ctx->b, (int32_t)pos),
                      nir_imm_int(&ctx->b, (int32_t)len));

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
