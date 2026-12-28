/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/selpbfe.c: the NIR builder of libnvptx (CloudBSD fork): selp and bfe.
 */

#include "ptx_nir_insns.h"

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
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_foreign_modifiers(ctx, insn, NULL, 0, false))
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
   if (!ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line))
      return false;
   ptx_nir_split_note(ctx, insn);
   return true;
}

/*
 * The field of a 64-bit value, at a constant position and of a constant length
 * inside the width: NIR's field operation takes a 32-bit value, so the field
 * is moved to the top with a shift left and back with a shift right (an
 * arithmetic one for a signed type, which copies the top bit of the field).
 * A field of length zero is zero for both.
 */
static nir_def *
bfe_64(struct ptx_nir_ctx *ctx, nir_def *base, unsigned pos, unsigned len,
       bool is_signed)
{
   nir_builder *b = &ctx->b;

   if (!len)
      return nir_imm_int64(b, 0);
   if (is_signed)
      return nir_ishr_imm(b, nir_ishl_imm(b, base, 64 - pos - len), 64 - len);

   base = nir_ushr_imm(b, base, pos);
   return len == 64 ? base : nir_iand_imm(b, base, (1ull << len) - 1);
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
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_foreign_modifiers(ctx, insn, NULL, 0, false))
      return false;

   if (ty.is_float || (ty.bits != 32 && ty.bits != 64)) {
      ptx_nir_fail(ctx, insn->line, "the instruction bfe takes a 32-bit or a "
                            "64-bit integer: the type %s is not supported yet",
                   ptx_type_name(ty.type));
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

   if (ty.bits == 64)
      r = bfe_64(ctx, base, pos, len, ty.is_signed);
   else
      r = nir_build_alu3(&ctx->b,
                         ty.is_signed ? nir_op_ibitfield_extract
                                      : nir_op_ubitfield_extract,
                         base, nir_imm_int(&ctx->b, (int32_t)pos),
                         nir_imm_int(&ctx->b, (int32_t)len));

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
