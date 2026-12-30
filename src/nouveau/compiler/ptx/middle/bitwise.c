/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/bitwise.c: the NIR builder of libnvptx (CloudBSD fork): bitwise
 * operations and comparisons (setp).
 */

#include "ptx_nir_insns.h"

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
   /*
    * CloudBSD fork: the unordered comparisons of the floats (PTX ISA,
    * setp): true when an operand is a NaN.  They have a NIR operation of
    * their own, and none for the integers.  leu and gtu are geu and ltu with
    * the operands swapped.  neu is the unordered not-equal, which NIR calls
    * fneu; num and nan test the operands for a NaN.
    */
   { "equ", nir_op_fequ, 0, 0, false, false },
   { "neu", nir_op_fneu, 0, 0, false, false },
   { "ltu", nir_op_fltu, 0, 0, false, false },
   { "leu", nir_op_fgeu, 0, 0, true, false },
   { "gtu", nir_op_fltu, 0, 0, true, false },
   { "geu", nir_op_fgeu, 0, 0, false, false },
   { "num", nir_op_ford, 0, 0, false, false },
   { "nan", nir_op_funord, 0, 0, false, false },
};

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

   if (!alu_op && !ty->is_float && op->float_op) {
      ptx_nir_fail(ctx, line, "the comparison %s is for floats only: an "
                            "integer has no NaN", op->name);
      return NULL;
   }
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

/*
 * The modifiers of an instruction are its type, the ones it lists and, for
 * setp, a comparison; any other is refused, never ignored.
 */
bool
ptx_nir_refuse_foreign_modifiers(struct ptx_nir_ctx *ctx,
                                 const struct ptx_insn *insn,
                                 const char *const *allowed, unsigned nallowed,
                                 bool comparisons)
{
   unsigned i, j;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *mod = insn->modifiers[i];
      struct ptx_nir_ty mod_ty;
      bool known = ptx_nir_ty_of_modifier(mod, &mod_ty) ||
                   (comparisons &&
                    ptx_nir_op_of_name(ptx_nir_cmps, ARRAY_SIZE(ptx_nir_cmps),
                                       mod));

      for (j = 0; j < nallowed && !known; j++)
         known = !strcmp(mod, allowed[j]);
      if (!known) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s is not a form of the "
                               "instruction %s: drop it", mod, insn->opcode);
         return false;
      }
   }

   return true;
}

/* x BoolOp c of setp.CmpOp.BoolOp: .and, .or or .xor. */
static nir_def *
bool_combine(nir_builder *b, const char *op, nir_def *x, nir_def *c)
{
   if (!strcmp(op, "and"))
      return nir_iand(b, x, c);
   if (!strcmp(op, "or"))
      return nir_ior(b, x, c);
   return nir_ixor(b, x, c);
}

/* setp.CmpOp.BoolOp: the word .and, .or or .xor, or NULL; one at most. */
static bool
setp_combine_word(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  const char **combine)
{
   unsigned i;

   *combine = NULL;
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (strcmp(m, "and") && strcmp(m, "or") && strcmp(m, "xor"))
         continue;
      if (*combine) {
         ptx_nir_fail(ctx, insn->line, "the instruction setp names more than "
                               "one boolean operation: write one of .and, .or "
                               "and .xor");
         return false;
      }
      *combine = m;
   }
   return true;
}

/* Stores p = r (combined with c) and q = !r (combined with c) of setp p|q. */
static bool
setp_store_pair(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                nir_def *r, const char *combine, nir_def *c)
{
   nir_def *p = r;

   if (combine)
      p = bool_combine(&ctx->b, combine, p, c);
   if (insn->operands[0].name2) {
      nir_def *q = nir_inot(&ctx->b, r);

      if (combine)
         q = bool_combine(&ctx->b, combine, q, c);
      if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name2, nir_b2i32(&ctx->b, q),
                                insn->line))
         return false;
   }

   /* A predicate is a 32-bit register that holds 0 or 1. */
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, nir_b2i32(&ctx->b, p),
                               insn->line);
}

/* setp: the comparison of two values. */
bool
ptx_nir_lower_setp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   const struct ptx_nir_op *op;
   nir_def *a, *b, *r, *c = NULL;
   const char *combine = NULL;

   if (!setp_combine_word(ctx, insn, &combine))
      return false;

   if (!ptx_nir_check_form(ctx, insn, combine ? 4 : 3, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   op = setp_comparison(ctx, insn);
   if (!op ||
       !ptx_nir_refuse_foreign_modifiers(ctx, insn,
                                         (const char *const[]){ "ftz", "and", "or", "xor" },
                                         4, true))
      return false;

   /* No type but f32 and f16 has the .ftz of setp. */
   if (ptx_nir_has_modifier(insn, "ftz") &&
       (!ptx_nir_has_ftz_form(&ty) || ty.type == PTX_TYPE_F16X2)) {
      ptx_nir_fail(ctx, insn->line, "setp.ftz exists for f32 and f16, not "
                            "for %s: drop .ftz", ptx_type_name(ty.type));
      return false;
   }

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   b = ptx_nir_operand_value(ctx, &insn->operands[2], &ty, insn);
   if (!a || !b)
      return false;

   /* setp.ftz of f32 and of f16 flushes both operands. */
   if (ptx_nir_has_modifier(insn, "ftz")) {
      a = ptx_nir_flush_denormal(ctx, a, &ty);
      b = ptx_nir_flush_denormal(ctx, b, &ty);
   }

   /*
    * CloudBSD fork: a bf16 is the high half of an f32, so it is compared as
    * the f32 it is (exact), and not as the bits of an IEEE half.
    */
   if (ty.type == PTX_TYPE_BF16) {
      const struct ptx_nir_ty f32 = { 32, true, true, PTX_TYPE_F32 };

      a = ptx_nir_bf16_to_f32(&ctx->b, a);
      b = ptx_nir_bf16_to_f32(&ctx->b, b);
      ty = f32;
   }

   r = compare_result(ctx, op, &ty, a, b, insn->line);
   if (!r)
      return false;

   if (combine) {
      c = ptx_nir_predicate_value(ctx, &insn->operands[3], insn);
      if (!c)
         return false;
   }

   /*
    * CloudBSD fork: setp p|q gives p the result and q its complement (PTX
    * ISA, setp: q = !(a cmp b), a NaN making p false and q true).
    */
   if (!ptx_nir_check_pair(ctx, insn))
      return false;
   /* The boolean combine, with c, applies to the result and to its complement. */
   return setp_store_pair(ctx, insn, r, combine, c);
}
