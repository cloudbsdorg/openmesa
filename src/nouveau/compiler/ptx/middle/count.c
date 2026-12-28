/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/count.c: the NIR builder of libnvptx (CloudBSD fork): the counts of
 * the bits of a value, clz, popc and bfind (PTX ISA, 9.7.1.15 to 9.7.1.17).
 *
 * The source has the type of the instruction and the destination is a 32-bit
 * register, whatever the type of the source is.
 */

#include "nir_builtin_builder.h"
#include "ptx_nir_insns.h"

/*
 * The count of the one bits of a value: the steps of the manual, on the bits
 * of the value (the number of the ones of the halves, of the quarters, of the
 * eighths and of the bytes).
 */
static nir_def *
popcount(nir_builder *b, nir_def *x, unsigned bits)
{
   uint64_t m1 = 0x5555555555555555ULL, m2 = 0x3333333333333333ULL;
   uint64_t m4 = 0x0f0f0f0f0f0f0f0fULL, h01 = 0x0101010101010101ULL;
   nir_def *v = x;

   if (bits == 32) {
      m1 &= 0xffffffff;
      m2 &= 0xffffffff;
      m4 &= 0xffffffff;
      h01 &= 0xffffffff;
   }
   v = nir_isub(b, v,
                nir_iand(b, nir_ushr_imm(b, v, 1), nir_imm_intN_t(b, m1, bits)));
   v = nir_iadd(b, nir_iand(b, v, nir_imm_intN_t(b, m2, bits)),
                nir_iand(b, nir_ushr_imm(b, v, 2), nir_imm_intN_t(b, m2, bits)));
   v = nir_iand(b, nir_iadd(b, v, nir_ushr_imm(b, v, 4)),
                nir_imm_intN_t(b, m4, bits));
   v = nir_ushr_imm(b, nir_imul(b, v, nir_imm_intN_t(b, h01, bits)),
                   bits == 32 ? 24 : 56);
   return nir_u2u32(b, v);
}


/*
 * The modifiers of a count: .shiftamt is a form of bfind alone (PTX ISA,
 * 9.7.1.17).
 */
static bool
count_modifiers_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (!strcmp(insn->opcode, "bfind"))
      return ptx_nir_refuse_foreign_modifiers(ctx, insn,
                                              (const char *const[]){ "shiftamt" }, 1,
                                              false);

   return ptx_nir_refuse_foreign_modifiers(ctx, insn, NULL, 0, false);
}

/*
 * The type of the source of a count: the ISA gives clz and popc the types
 * .b32 and .b64 and bfind the types .u32, .u64, .s32 and .s64 (9.7.1.15 to
 * 9.7.1.17): no other width.
 */
static bool
count_source_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_ty *ty)
{
   const char *op = insn->opcode;

   if (ty->is_float) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not take a float type",
                   op);
      return false;
   }
   if (ty->bits != 32 && ty->bits != 64) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s takes a 32-bit or a "
                    "64-bit source: the type %s is not one of its forms", op,
                    ptx_type_name(ty->type));
      return false;
   }

   return true;
}

/*
 * The register that takes the count: it must be wide enough, and it must be
 * one of an integer type, the count being an integer (the ISA gives the
 * destination of clz, popc and bfind the type .u32).
 */
static bool
count_dest_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const struct ptx_nir_ty *dst_ty)
{
   struct ptx_nir_reg *dst = ptx_nir_find_reg(ctx, insn->operands[0].name);
   struct ptx_nir_ty count_ty = { 32, false, false, PTX_TYPE_U32 };

   if (dst_ty->bits < 32) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                    "instruction %s writes a 32-bit count",
                   insn->operands[0].name, dst_ty->bits, insn->opcode);
      return false;
   }
   if (dst && !ptx_nir_dest_takes_result(ctx, insn, dst, &count_ty))
      return false;

   return true;
}

/*
 * bfind: the most significant non-sign bit, or 0xffffffff when there is
 * none; with .shiftamt, the shift that moves the bit that was found to the
 * top.
 */
static nir_def *
bfind_count(nir_builder *b, nir_def *x, const struct ptx_nir_ty *ty,
             bool shiftamt)
{
   nir_def *v = x, *found, *none;

   if (ty->is_signed) {
      /* a negative value: the most significant zero of a is the most
       * significant one of its complement */
      v = nir_bcsel(b, nir_ilt(b, v, nir_imm_intN_t(b, 0, ty->bits)),
                    nir_inot(b, v), v);
   }
   found = nir_u2u32(b, nir_ufind_msb(b, nir_u2uN(b, v, ty->bits)));
   none = nir_imm_intN_t(b, 0xffffffff, 32);
   if (shiftamt) {
      /* the shift that moves the bit that was found to the top */
      nir_def *shift = nir_isub_imm(b, ty->bits - 1, found);

      return nir_bcsel(b, nir_ieq_imm(b, found, 0xffffffff), none, shift);
   }

   return nir_bcsel(b, nir_ieq_imm(b, found, 0xffffffff), none, found);
}

/*
 * clz, popc and bfind: the count of the leading zeros, the count of the one
 * bits and the position of the most significant non-sign bit (PTX ISA,
 * 9.7.1.15 to 9.7.1.17).  The source has the type of the instruction and the
 * destination is a 32-bit register, whatever the type of the source is.
 */
bool
ptx_nir_lower_count(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *op = insn->opcode;
   struct ptx_nir_ty ty, dst_ty;
   nir_builder *b = &ctx->b;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;
   if (!count_modifiers_ok(ctx, insn) ||
       !count_source_ok(ctx, insn, &ty))
      return false;
   if (!ptx_nir_reg_ty(ctx, insn->operands[0].name, &dst_ty, insn->line))
      return false;
   if (!count_dest_ok(ctx, insn, &dst_ty))
      return false;

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   if (!strcmp(op, "clz")) {
      /* the number of the leading zeros: 32 for a 32-bit zero, 64 for a
       * 64-bit one */
      r = nir_u2u32(b, nir_clz_u(b, x));
   } else if (!strcmp(op, "popc")) {
      r = popcount(b, x, ty.bits);
   } else {
      r = bfind_count(b, x, &ty, ptx_nir_has_modifier(insn, "shiftamt"));
   }

   /* the count is a 32-bit value (PTX ISA, 9.7.1.15 to 9.7.1.17); a register
    * wider than that takes it zero-extended */
   if (dst_ty.bits > 32) {
      struct ptx_nir_ty count_ty = { 32, false, false, PTX_TYPE_B32 };

      r = ptx_nir_widen(ctx, r, &count_ty, dst_ty.bits);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
