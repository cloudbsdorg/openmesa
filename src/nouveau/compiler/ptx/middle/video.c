/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/video.c: the NIR builder of libnvptx (CloudBSD fork): the SIMD video
 * instructions vsub4 and vset4.
 */

#include "ptx_nir_private.h"

/*
 * The video instructions work on the four bytes of a 32-bit word.  This
 * lowering takes the ISA's default form: the mask .b3210 (every byte), the
 * default .asel and .bsel (the bytes of a and b in order) and no .sat or
 * .add; the other forms are refused with the modifier named.
 */
#define PTX_NIR_VIDEO_BYTES 4
#define PTX_NIR_VIDEO_BYTE_BITS 8
#define PTX_NIR_VIDEO_BYTE_MASK 0xffu

/* The comparisons of vset4 that this lowering takes. */
enum ptx_nir_vset_cmp { PTX_NIR_VSET_EQ, PTX_NIR_VSET_NE };

/* One byte of a 32-bit value. */
static nir_def *
video_byte(struct ptx_nir_ctx *ctx, nir_def *value, unsigned byte)
{
   nir_builder *b = &ctx->b;

   return nir_iand(b, nir_ushr(b, value,
                               nir_imm_int(b, byte * PTX_NIR_VIDEO_BYTE_BITS)),
                   nir_imm_int(b, PTX_NIR_VIDEO_BYTE_MASK));
}

/* A byte of the result, at its place in the destination word. */
static nir_def *
video_place(struct ptx_nir_ctx *ctx, nir_def *d, nir_def *byte, unsigned place)
{
   nir_builder *b = &ctx->b;

   return nir_ior(b, d, nir_ishl(b, byte,
                                 nir_imm_int(b, place * PTX_NIR_VIDEO_BYTE_BITS)));
}

/*
 * The operands of a video instruction: a, b and the merge source c.  They
 * must be 32-bit integer registers, not predicates or floats.  The merge
 * source is checked and not used, because the default mask copies every byte
 * of the result into the destination.
 */
static bool
video_operands(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               nir_def *out[3])
{
   unsigned i;

   for (i = 0; i < 3; i++) {
      const struct ptx_operand *op = &insn->operands[i + 1];
      struct ptx_nir_reg *reg;

      if (op->kind != PTX_OPERAND_REG) {
         ptx_nir_fail(ctx, insn->line, "the operand %u of the instruction %s is "
                               "not a register", i + 1, insn->opcode);
         return false;
      }
      reg = ptx_nir_find_reg(ctx, op->name);
      if (!reg) {
         ptx_nir_fail(ctx, insn->line, "the register %s is not declared",
                      op->name);
         return false;
      }
      if (reg->ty.bits != 32 || reg->type == PTX_TYPE_PRED ||
          reg->ty.is_float) {
         ptx_nir_fail(ctx, insn->line, "the operand %s is a %s: the instruction "
                               "%s needs a 32-bit integer operand", op->name,
                      ptx_type_name(reg->type), insn->opcode);
         return false;
      }
      out[i] = nir_load_var(&ctx->b, reg->var);
   }
   return true;
}

/*
 * The destination must be a 32-bit register that is not a predicate or a
 * float: the video instructions write a 32-bit word.
 */
static bool
video_dest(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_reg *reg = ptx_nir_dest_reg(ctx, insn);

   if (!reg)
      return false;
   if (reg->ty.bits != 32 || reg->type == PTX_TYPE_PRED || reg->ty.is_float) {
      ptx_nir_fail(ctx, insn->line, "the destination %s is a %s: the instruction "
                            "%s needs a 32-bit integer destination",
                   insn->operands[0].name, ptx_type_name(reg->type),
                   insn->opcode);
      return false;
   }
   return true;
}

/*
 * The modifiers of a video instruction: its 32-bit integer types (three for
 * vsub4, two for vset4) and, for vset4, its comparison (cmp is NULL for
 * vsub4).  The mask, .asel, .bsel, .sat and .add are refused: this lowering
 * takes the default form.
 */
static bool
video_modifiers(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                unsigned ntypes, unsigned *cmp)
{
   unsigned types = 0, cmps = 0, i;
   struct ptx_nir_ty ty;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (ptx_nir_ty_of_modifier(m, &ty)) {
         if (ty.bits != 32 || ty.is_float || ty.type == PTX_TYPE_B32) {
            ptx_nir_fail(ctx, insn->line, "the type .%s of the instruction %s is "
                                  "not a type of it: .u32 or .s32",
                         ptx_type_name(ty.type), insn->opcode);
            return false;
         }
         types++;
         continue;
      }
      if (cmp) {
         if (!strcmp(m, "eq")) {
            *cmp = PTX_NIR_VSET_EQ;
            cmps++;
            continue;
         }
         if (!strcmp(m, "ne")) {
            *cmp = PTX_NIR_VSET_NE;
            cmps++;
            continue;
         }
         if (!strcmp(m, "lt") || !strcmp(m, "le") || !strcmp(m, "gt") ||
             !strcmp(m, "ge")) {
            ptx_nir_fail(ctx, insn->line, "the comparison %s of the instruction "
                                  "%s is not supported: use .eq or .ne instead",
                         m, insn->opcode);
            return false;
         }
      }
      ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s is "
                            "not supported: omit it to take the default form "
                            "(every byte, no .sat and no .add)", m,
                   insn->opcode);
      return false;
   }

   if (types != ntypes) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs %u 32-bit integer "
                            "types", insn->opcode, ntypes);
      return false;
   }
   if (cmp && cmps != 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction vset4 needs one comparison "
                            "(.eq or .ne)");
      return false;
   }

   return true;
}

/*
 * vsub4.dtype.atype.btype d, a, b, c: the four byte differences of a and b,
 * byte by byte and without a borrow between them.  The ISA's default mask
 * copies every byte of the result into d, so c is not used; the bytes of the
 * result are the low byte of each difference.
 */
bool
ptx_nir_lower_vsub4(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_builder *b = &ctx->b;
   nir_def *ops[3], *d = nir_imm_int(b, 0);
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 4, true))
      return false;
   if (!video_modifiers(ctx, insn, 3, NULL))
      return false;
   if (!video_dest(ctx, insn))
      return false;
   if (!video_operands(ctx, insn, ops))
      return false;

   for (i = 0; i < PTX_NIR_VIDEO_BYTES; i++) {
      nir_def *t = nir_iand(b, nir_isub(b, video_byte(ctx, ops[0], i),
                                        video_byte(ctx, ops[1], i)),
                            nir_imm_int(b, PTX_NIR_VIDEO_BYTE_MASK));

      d = video_place(ctx, d, t, i);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, d, insn->line);
}

/*
 * vset4.atype.btype.cmp d, a, b, c: the four byte comparisons of a and b,
 * byte by byte, each byte of d one or zero.  The ISA's default mask copies
 * every byte of the result into d, so c is not used.
 */
bool
ptx_nir_lower_vset4(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_builder *b = &ctx->b;
   unsigned cmp = PTX_NIR_VSET_EQ;
   nir_def *ops[3], *d = nir_imm_int(b, 0);
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 4, true))
      return false;
   if (!video_modifiers(ctx, insn, 2, &cmp))
      return false;
   if (!video_dest(ctx, insn))
      return false;
   if (!video_operands(ctx, insn, ops))
      return false;

   for (i = 0; i < PTX_NIR_VIDEO_BYTES; i++) {
      nir_def *av = video_byte(ctx, ops[0], i);
      nir_def *bv = video_byte(ctx, ops[1], i);
      nir_def *cond = cmp == PTX_NIR_VSET_NE ? nir_ine(b, av, bv)
                                             : nir_ieq(b, av, bv);
      nir_def *t = nir_b2i32(b, cond);

      d = video_place(ctx, d, t, i);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, d, insn->line);
}
