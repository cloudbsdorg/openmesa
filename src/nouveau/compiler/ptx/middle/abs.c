/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/abs.c: the NIR builder of libnvptx (CloudBSD fork): abs.
 *
 * PTX ISA, abs: d = |a| for .s16, .s32, .s64, .f32, .f64, .f16, .f16x2,
 * .bf16 and .bf16x2.  The absolute value of the most negative integer is
 * itself (the value wraps).  A float abs clears the sign bit and nothing
 * else, so a NaN keeps its payload; .ftz flushes a denormal operand to zero
 * and exists for f32, f16 and f16x2 (not for the others).
 */

#include "ptx_nir_insns.h"

/* The mask that clears the sign bit of every element of a half type. */
static uint64_t
half_magnitude_mask(const struct ptx_nir_ty *ty)
{
   return ty->bits == 32 ? PTX_NIR_F16X2_MAGNITUDES : PTX_NIR_F16_MAGNITUDE;
}

static bool
is_half_type(const struct ptx_nir_ty *ty)
{
   return ty->type == PTX_TYPE_F16 || ty->type == PTX_TYPE_F16X2 ||
          ty->type == PTX_TYPE_BF16 || ty->type == PTX_TYPE_BF16X2;
}

/* The smallest normal f16: a magnitude below it is a denormal. */
#define F16_MIN_NORMAL 0x0400

/* Each f16 lane of the magnitude that is a denormal becomes zero. */
static nir_def *
flush_half_denormals(struct ptx_nir_ctx *ctx, nir_def *mag, unsigned bits)
{
   nir_builder *b = &ctx->b;
   nir_def *lanes[2];
   unsigned n = bits / 16, i;
   nir_def *r = NULL;

   for (i = 0; i < n; i++) {
      nir_def *lane = nir_iand_imm(b, nir_ushr_imm(b, mag, i * 16), 0xffff);

      lanes[i] = nir_bcsel(b, nir_ult_imm(b, lane, F16_MIN_NORMAL),
                           nir_imm_intN_t(b, 0, mag->bit_size), lane);
      if (i)
         lanes[i] = nir_ishl_imm(b, lanes[i], i * 16);
      r = r ? nir_ior(b, r, lanes[i]) : lanes[i];
   }

   return r;
}

bool
ptx_nir_lower_abs(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool ftz;
   nir_def *a, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;

   ftz = ptx_nir_has_modifier(insn, "ftz");
   if (ftz && ty.type != PTX_TYPE_F32 && ty.type != PTX_TYPE_F16 &&
       ty.type != PTX_TYPE_F16X2) {
      ptx_nir_fail(ctx, insn->line, "abs.ftz exists for f32, f16 and f16x2, "
                            "not for .%s: write abs.ftz.f32, or drop .ftz",
                   ptx_type_name(ty.type));
      return false;
   }
   if (!ty.is_float && (!ty.is_signed || ty.bits < 16)) {
      ptx_nir_fail(ctx, insn->line, "abs takes s16, s32 or s64 or a float "
                            "type: write abs.s%u for the integer",
                   ty.bits < 16 ? 16 : ty.bits);
      return false;
   }

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!a)
      return false;

   if (is_half_type(&ty)) {
      /* The halves hold their bits: clear the sign bit of each. */
      r = nir_iand_imm(&ctx->b, a, half_magnitude_mask(&ty));
      if (ftz)
         r = flush_half_denormals(ctx, r, ty.bits);
   } else if (ty.is_float) {
      uint32_t saved = ctx->b.fp_math_ctrl;

      ctx->b.fp_math_ctrl |= nir_fp_exact;
      if (ftz) {
         /* A denormal operand is zero: its magnitude bits are below the
          * smallest normal f32, and the zero keeps no sign here. */
         nir_def *mag = nir_iand_imm(&ctx->b, a, PTX_NIR_F32_MAGNITUDE);

         r = nir_bcsel(&ctx->b,
                       nir_ult_imm(&ctx->b, mag, PTX_NIR_F32_MIN_NORMAL),
                       nir_imm_int(&ctx->b, 0), mag);
      } else {
         r = nir_fabs(&ctx->b, a);
      }
      ctx->b.fp_math_ctrl = saved;
   } else {
      r = nir_iabs(&ctx->b, a);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
