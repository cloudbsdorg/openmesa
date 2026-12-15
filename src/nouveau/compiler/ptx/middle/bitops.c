/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/bitops.c: the NIR builder of libnvptx (CloudBSD fork): popc, clz,
 * brev, abs and copysign.
 *
 * All five are exact in the PTX ISA, so each is built from NIR operations
 * that are exact as well.  The 64-bit forms of popc, clz and brev are built
 * from the 32-bit halves, the words NAK's own operations take.
 */

#include "ptx_nir_private.h"

/* The bits of a word of the 32-bit operations. */
#define PTX_WORD_BITS 32

/* The sign bit of a float of the given width. */
static uint64_t
sign_bit(unsigned bits)
{
   return 1ull << (bits - 1);
}

/* Only the type modifier is allowed: say so when the instruction has more. */
static bool
type_only(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (insn->nmodifiers == 1)
      return true;

   ptx_nir_fail(ctx, insn->line, "the instruction %s has no modifier but its "
                         "type", insn->opcode);
   return false;
}

/* The checks of popc, clz and brev: one source of 32 or 64 bits, type b. */
static bool
check_count_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 struct ptx_nir_ty *ty)
{
   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, ty))
      return false;

   if (ty->type != PTX_TYPE_B32 && ty->type != PTX_TYPE_B64) {
      ptx_nir_fail(ctx, insn->line, "%s takes b32 or b64 (the type is %s)",
                   insn->opcode, ptx_type_name(ty->type));
      return false;
   }

   return type_only(ctx, insn);
}

/* The number of leading zeros of a 32-bit word: 32 for zero. */
static nir_def *
clz32(nir_builder *b, nir_def *x)
{
   return nir_isub(b, nir_imm_int(b, PTX_WORD_BITS - 1), nir_ufind_msb(b, x));
}

/* The value of one count form of a source of ty.bits bits. */
static nir_def *
count_result(struct ptx_nir_ctx *ctx, const char *opcode, nir_def *x,
             unsigned bits)
{
   nir_builder *b = &ctx->b;
   bool wide = bits == 2 * PTX_WORD_BITS;
   nir_def *lo = wide ? nir_unpack_64_2x32_split_x(b, x) : x;
   nir_def *hi = wide ? nir_unpack_64_2x32_split_y(b, x) : NULL;

   if (!strcmp(opcode, "popc")) {
      nir_def *n = nir_bit_count(b, lo);

      return wide ? nir_iadd(b, n, nir_bit_count(b, hi)) : n;
   }

   if (!strcmp(opcode, "clz")) {
      nir_def *n = clz32(b, lo);

      if (!wide)
         return n;

      /* The high word decides, unless it is zero: then 32 and the low one. */
      return nir_bcsel(b, nir_ieq_imm(b, hi, 0),
                       nir_iadd_imm(b, n, PTX_WORD_BITS), clz32(b, hi));
   }

   /* brev: the words swap and each reverses. */
   if (!wide)
      return nir_bitfield_reverse(b, lo);

   return nir_pack_64_2x32_split(b, nir_bitfield_reverse(b, hi),
                                 nir_bitfield_reverse(b, lo));
}

/*
 * popc, clz and brev.  popc and clz give a 32-bit count whatever the width of
 * the source; brev gives the width of the source.
 */
bool
ptx_nir_lower_count(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_def *x, *r;

   if (!check_count_form(ctx, insn, &ty))
      return false;

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   r = count_result(ctx, insn->opcode, x, ty.bits);
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* abs of the signed integers and of the floats: the checks. */
static bool
check_abs_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               struct ptx_nir_ty *ty, bool *ftz)
{
   bool ok_type;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, ty))
      return false;

   ok_type = (ty->type == PTX_TYPE_S32 || ty->type == PTX_TYPE_S64 ||
              ty->type == PTX_TYPE_F32 || ty->type == PTX_TYPE_F64);
   if (!ok_type) {
      ptx_nir_fail(ctx, insn->line, "abs takes s32, s64, f32 or f64 (the type "
                            "is %s)", ptx_type_name(ty->type));
      return false;
   }

   *ftz = ptx_nir_has_modifier(insn, "ftz");
   if (*ftz && ty->type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "the modifier ftz of abs is a form of f32 "
                            "only");
      return false;
   }

   if (insn->nmodifiers != (*ftz ? 2u : 1u)) {
      ptx_nir_fail(ctx, insn->line, "the instruction abs has no modifier but "
                            "its type and .ftz");
      return false;
   }

   return true;
}

/*
 * abs: the magnitude.  A float clears the sign bit, so a NaN keeps its
 * payload; .ftz flushes a denormal first.  The integers negate when they are
 * negative, so the most negative value stays itself, as the ISA says.
 */
bool
ptx_nir_lower_abs(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_builder *b = &ctx->b;
   bool ftz;
   nir_def *x, *r;

   if (!check_abs_form(ctx, insn, &ty, &ftz))
      return false;

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   if (ty.is_float) {
      if (ftz)
         x = ptx_nir_flush_denormal(ctx, x);
      r = nir_iand_imm(b, x, ~sign_bit(ty.bits) & BITFIELD64_MASK(ty.bits));
   } else if (ty.bits == PTX_WORD_BITS) {
      r = nir_iabs(b, x);
   } else {
      r = nir_bcsel(b, nir_ilt_imm(b, x, 0), nir_ineg(b, x), x);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/*
 * copysign d, a, b: the sign bit of a on the value of b.  The ISA words it
 * "copy sign bit of a into value of b", so the sign is the first source's.
 * Bit operations keep a NaN payload and the sign of a zero.
 */
bool
ptx_nir_lower_copysign(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_builder *b = &ctx->b;
   uint64_t sign;
   nir_def *a, *v, *r;

   if (!ptx_nir_check_form(ctx, insn, 3, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   if (ty.type != PTX_TYPE_F32 && ty.type != PTX_TYPE_F64) {
      ptx_nir_fail(ctx, insn->line, "copysign takes f32 or f64 (the type is "
                            "%s)", ptx_type_name(ty.type));
      return false;
   }
   if (!type_only(ctx, insn))
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   v = ptx_nir_operand_value(ctx, &insn->operands[2], &ty, insn);
   if (!a || !v)
      return false;

   sign = sign_bit(ty.bits);
   r = nir_ior(b, nir_iand_imm(b, a, sign),
               nir_iand_imm(b, v, ~sign & BITFIELD64_MASK(ty.bits)));
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
