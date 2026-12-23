/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/video.c: the NIR builder of libnvptx (CloudBSD fork): the SIMD video
 * instructions vsub4 and vset4.
 */

#include "ptx_nir_private.h"

/* The operands a, b and c of the video instructions, and the types vsub4 names. */
#define VIDEO_OPERANDS 3
#define VIDEO_SUB_TYPES 3
#define VIDEO_MAX_TYPES VIDEO_SUB_TYPES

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
               nir_def *out[VIDEO_OPERANDS])
{
   unsigned i;

   for (i = 0; i < VIDEO_OPERANDS; i++) {
      const struct ptx_operand *op = &insn->operands[i + 1];
      struct ptx_nir_reg *reg;

      if (op->kind != PTX_OPERAND_REG) {
         const char *how =
            (op->kind == PTX_OPERAND_IMM_INT ||
             op->kind == PTX_OPERAND_IMM_FLOAT) ? "mov" : "ld";

         ptx_nir_fail(ctx, insn->line, "the operand %u of the instruction %s is "
                               "not a register: load it into a register with %s "
                               "first", i + 1, insn->opcode, how);
         return false;
      }
      reg = ptx_nir_find_reg(ctx, op->name);
      if (!reg) {
         ptx_nir_fail(ctx, insn->line, "the register %s is not declared: declare "
                               "it with .reg", op->name);
         return false;
      }
      if (!ptx_nir_reg_is_int32(reg)) {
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
   if (!ptx_nir_reg_is_int32(reg)) {
      ptx_nir_fail(ctx, insn->line, "the destination %s is a %s: the instruction "
                            "%s needs a 32-bit integer destination",
                   insn->operands[0].name, ptx_type_name(reg->type),
                   insn->opcode);
      return false;
   }
   return true;
}

/* Is a modifier one of the ISA's byte masks (.b0 ... .b3210)? */
static bool
video_is_mask(const char *m)
{
   static const char *const masks[] = {
      "b0", "b1", "b10", "b2", "b20", "b21", "b210", "b3", "b30", "b31",
      "b310", "b32", "b320", "b321", "b3210",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(masks); i++) {
      if (!strcmp(m, masks[i]))
         return true;
   }
   return false;
}

/* The type words of a video instruction, with their signedness. */
static bool
video_types(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            unsigned ntypes, bool signed_of[VIDEO_MAX_TYPES])
{
   unsigned types = 0, i;

   for (i = 0; i < insn->nmodifiers; i++) {
      struct ptx_nir_ty ty;

      if (!ptx_nir_ty_of_modifier(insn->modifiers[i], &ty))
         continue;
      if (types >= ntypes) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s takes %u types, as "
                               "in %s.u32.u32%s", insn->opcode, ntypes,
                      insn->opcode, ntypes == VIDEO_SUB_TYPES ? ".u32" : ".ne");
         return false;
      }
      if (ty.bits != 32 || ty.is_float || ty.type == PTX_TYPE_B32) {
         ptx_nir_fail(ctx, insn->line, "the type .%s is not accepted by %s: use "
                               ".u32 or .s32", ptx_type_name(ty.type),
                      insn->opcode);
         return false;
      }
      if (signed_of)
         signed_of[types] = ty.is_signed;
      types++;
   }

   if (types != ntypes) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s takes %u types, as in "
                            "%s.u32.u32%s", insn->opcode, ntypes, insn->opcode,
                   ntypes == VIDEO_SUB_TYPES ? ".u32" : ".ne");
      return false;
   }
   return true;
}

/*
 * The comparison of vset4 (cmp is NULL for vsub4) and the other modifiers of
 * a video instruction, which this compiler does not take: .sat, the byte
 * masks, the operand selectors and .add.
 */
static bool
video_other(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned *cmp)
{
   unsigned cmps = 0, i;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];
      struct ptx_nir_ty ty;

      if (ptx_nir_ty_of_modifier(m, &ty))
         continue;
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
                                  "%s is not supported by this compiler: only "
                                  ".eq and .ne are supported", m,
                         insn->opcode);
            return false;
         }
      }
      if (!strcmp(m, "sat")) {
         ptx_nir_fail(ctx, insn->line, "the modifier sat of the instruction %s "
                               "is not supported by this compiler: drop .sat "
                               "and clamp the result yourself, or use a "
                               "different instruction", insn->opcode);
         return false;
      }
      if (video_is_mask(m)) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s "
                               "is a byte mask: not supported by this "
                               "compiler, drop it to process all four bytes",
                      m, insn->opcode);
         return false;
      }
      if (!strcmp(m, "asel") || !strcmp(m, "bsel")) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s "
                               "is an operand selector: not supported by this "
                               "compiler, drop it", m, insn->opcode);
         return false;
      }
      if (!strcmp(m, "add")) {
         ptx_nir_fail(ctx, insn->line, "the accumulate form (.add) of the "
                               "instruction %s is not supported by this "
                               "compiler", insn->opcode);
         return false;
      }
      ptx_nir_fail(ctx, insn->line, "the modifier %s is not a modifier of the "
                            "instruction %s", m, insn->opcode);
      return false;
   }

   if (cmp && cmps != 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction vset4 takes two types and "
                            "one comparison, as in vset4.u32.u32.ne");
      return false;
   }
   return true;
}

/*
 * The modifiers of a video instruction: its types (three for vsub4, two for
 * vset4), its comparison (for vset4) and the ISA forms this compiler does
 * not take.
 */
static bool
video_modifiers(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                unsigned ntypes, unsigned *cmp, bool signed_of[VIDEO_MAX_TYPES])
{
   return video_types(ctx, insn, ntypes, signed_of) &&
          video_other(ctx, insn, cmp);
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
   nir_def *ops[VIDEO_OPERANDS], *d = nir_imm_int(b, 0);
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 4, true))
      return false;
   if (!video_modifiers(ctx, insn, VIDEO_SUB_TYPES, NULL, NULL))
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
   bool signed_of[VIDEO_MAX_TYPES];
   unsigned cmp = PTX_NIR_VSET_EQ;
   nir_def *ops[VIDEO_OPERANDS], *d = nir_imm_int(b, 0);
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 4, true))
      return false;
   if (!video_modifiers(ctx, insn, 2, &cmp, signed_of))
      return false;

   /*
    * The ISA extends the bytes of a and b by their own types before the
    * comparison, so a .s32 byte and a .u32 byte of the same pattern compare
    * differently (0x80 is -128 and 128).  This lowering compares the raw
    * bytes, which is the same only when the two types agree.
    */
   if (signed_of[0] != signed_of[1]) {
      ptx_nir_fail(ctx, insn->line, "the types of vset4 mix .s32 and .u32: use "
                            "the same type for a and b");
      return false;
   }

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
