/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/cvtpack.c: the NIR builder of libnvptx (CloudBSD fork): cvt of two
 * f32 into the two halves of a 32-bit register.
 *
 * PTX ISA, cvt.rn.f16x2.f32 d, a, b and cvt.rn.bf16x2.f32 d, a, b: a is
 * converted to the upper half of d and b to the lower half, each rounded to
 * nearest even.  The rounding .rz, the modifiers .relu, .satfinite and
 * .pzo, and the 8-bit and smaller float types (e4m3x2, e5m2x2, ...) are not
 * built and are refused by name.
 */

#include "ptx_nir_insns.h"

/*
 * The first target of the packed cvt of two f32.  PTX ISA 9.7.10.24, Target ISA Notes: ".relu modifier and
 * {.f16x2, .bf16, .bf16x2, .tf32} destination formats require sm_80 or higher."
 */
#define PTX_NIR_SM_CVT_PACK 80

/* The width of a half. */
#define HALF_BITS 16

/* One f32 converted to a half of the type, as the 16 low bits of a 32-bit value. */
static nir_def *
half_of(struct ptx_nir_ctx *ctx, nir_def *x, enum ptx_type type)
{
   nir_builder *b = &ctx->b;
   uint32_t saved = b->fp_math_ctrl;
   nir_def *h;

   b->fp_math_ctrl |= nir_fp_exact;
   h = type == PTX_TYPE_BF16X2 ? ptx_nir_f32_to_bf16(b, x) : nir_f2fN(b, x, HALF_BITS);
   h = h->bit_size == 32 ? h : nir_u2u32(b, h);
   b->fp_math_ctrl = saved;
   return nir_iand_imm(b, h, 0xffff);
}

/* The two types of the instruction, or false with the refusal of the one that is not built. */
static bool
pack_types(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, struct ptx_nir_ty *dst)
{
   struct ptx_nir_ty ty, src = { 0 };
   unsigned found = 0;
   bool saw_rn = false;

   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      if (!ptx_nir_ty_of_modifier(insn->modifiers[i], &ty)) {
         if (strcmp(insn->modifiers[i], "rn")) {
            ptx_nir_fail(ctx, insn->line, "the modifier %s of the packed cvt is not "
                                  "supported yet: only .rn", insn->modifiers[i]);
            return false;
         }
         saw_rn = true;
         continue;
      }
      if (found++ == 0)
         *dst = ty;
      else
         src = ty;
   }
   if (found != 2 || src.type != PTX_TYPE_F32 ||
       (dst->type != PTX_TYPE_F16X2 && dst->type != PTX_TYPE_BF16X2)) {
      ptx_nir_fail(ctx, insn->line, "the packed cvt of three operands is cvt.rn.f16x2.f32 or "
                            "cvt.rn.bf16x2.f32; the 8-bit float types are not supported yet");
      return false;
   }
   if (!saw_rn) {
      ptx_nir_fail(ctx, insn->line, "the packed cvt needs .rn: only cvt.rn.%s.f32 is built",
                   dst->type == PTX_TYPE_BF16X2 ? "bf16x2" : "f16x2");
      return false;
   }
   return true;
}

bool
ptx_nir_lower_cvt_pack(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty dst, f32 = { 32, true, true, PTX_TYPE_F32 };
   nir_def *hi, *lo;

   if (!ptx_nir_require_sm(ctx, insn->line, PTX_NIR_SM_CVT_PACK, "cvt.rn.f16x2.f32 and cvt.rn.bf16x2.f32") ||
       !ptx_nir_check_form(ctx, insn, 3, true) || !ptx_nir_refuse_modifiers(ctx, insn, false) ||
       !pack_types(ctx, insn, &dst))
      return false;
   hi = ptx_nir_operand_value(ctx, &insn->operands[1], &f32, insn);
   lo = ptx_nir_operand_value(ctx, &insn->operands[2], &f32, insn);
   if (!hi || !lo)
      return false;
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_ior(&ctx->b, nir_ishl_imm(&ctx->b, half_of(ctx, hi, dst.type), HALF_BITS),
                                       half_of(ctx, lo, dst.type)), insn->line);
}
