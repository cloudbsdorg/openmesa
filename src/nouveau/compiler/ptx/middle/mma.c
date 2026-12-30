/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/mma.c: the NIR builder of libnvptx (CloudBSD fork): the warp-level
 * matrix multiply-accumulate mma.sync, as the cooperative-matrix operation
 * of NAK.
 */

#include "ptx_nir_private.h"

/* The layouts an mma names (a and b), its types (d, a, b, c) and the k of the integer shape. */
#define MMA_LAYOUTS 2
#define MMA_TYPES 4
#define MMA_K_INT 32

/* The 32-bit registers of the fragments: a and b, and c and d as f32 and as f16. */
#define MMA_A_REGS 4
#define MMA_B_REGS 2
#define MMA_C_REGS_F32 4
#define MMA_C_REGS_F16 2

/* The most registers of any fragment, and the operands of the instruction (d, a, b, c). */
#define MMA_MAX_REGS 4
#define MMA_OPERANDS 4

/*
 * The cooperative-matrix types of NAK (the enum order of nak_private.h).
 * The flags are the bitfields cmat_type:3, a_type:5, b_type:5, sat:1 packed
 * by the C compiler, which is the layout NAK reads; the static assertion
 * below pins the size, and the element types come from glsl_types.h itself.
 */
#define PTX_NIR_CMAT_M16N8K16_FLOAT 4
#define PTX_NIR_CMAT_M16N8K32_INT 2

/* The flags of a cooperative-matrix muladd, in NAK's layout. */
struct ptx_nir_cmat_flags {
   unsigned cmat_type:3;
   enum glsl_base_type a_type:5;
   enum glsl_base_type b_type:5;
   bool sat:1;
};

_Static_assert(sizeof(struct ptx_nir_cmat_flags) == sizeof(uint32_t),
               "the cmat flags have to pack into one word");

/* The forms of mma.sync that this compiler takes. */
struct ptx_nir_mma {
   bool k32;  /* m16n8k32, the integer form; otherwise m16n8k16, the float one */
   bool f16;  /* the accumulator and the result are f16 */
   bool a_u8; /* operand a is unsigned 8-bit (otherwise signed) */
   bool b_u8; /* operand b is unsigned 8-bit (otherwise signed) */
};

/* The k of the shape m16n8k16 or m16n8k32, or zero for another shape. */
static unsigned
mma_shape(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const char *m)
{
   if (!strcmp(m, "m16n8k16"))
      return 16;
   if (!strcmp(m, "m16n8k32"))
      return 32;

   ptx_nir_fail(ctx, insn->line, "the shape %s of mma is not supported: this "
                        "compiler takes .m16n8k16 and .m16n8k32", m);
   return 0;
}

/* The four types of mma, against the shape, into the form. */
static bool
mma_types(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          const char *ty[4], struct ptx_nir_mma *form)
{
   if (form->k32) {
      bool a8 = !strcmp(ty[1], "s8") || !strcmp(ty[1], "u8");
      bool b8 = !strcmp(ty[2], "s8") || !strcmp(ty[2], "u8");

      if (!strcmp(ty[0], "s32") && !strcmp(ty[3], "s32") && a8 && b8) {
         form->a_u8 = !strcmp(ty[1], "u8");
         form->b_u8 = !strcmp(ty[2], "u8");
         return true;
      }
      ptx_nir_fail(ctx, insn->line, "the types %s.%s.%s.%s of mma are not "
                            "supported: m16n8k32 takes s32.{s8,u8}.{s8,u8}.s32",
                   ty[0], ty[1], ty[2], ty[3]);
   } else {
      if (!strcmp(ty[0], "f32") && !strcmp(ty[1], "f16") &&
          !strcmp(ty[2], "f16") && !strcmp(ty[3], "f32")) {
         form->f16 = false;
         return true;
      }
      if (!strcmp(ty[0], "f16") && !strcmp(ty[1], "f16") &&
          !strcmp(ty[2], "f16") && !strcmp(ty[3], "f16")) {
         form->f16 = true;
         return true;
      }
      ptx_nir_fail(ctx, insn->line, "the types %s.%s.%s.%s of mma are not "
                            "supported: m16n8k16 takes f32.f16.f16.f32 or "
                            "f16.f16.f16.f16", ty[0], ty[1], ty[2], ty[3]);
   }

   return false;
}

/* The kinds of the modifiers of mma. */
enum ptx_nir_mma_word {
   PTX_NIR_MMA_SYNC,
   PTX_NIR_MMA_ALIGNED,
   PTX_NIR_MMA_SHAPE,
   PTX_NIR_MMA_LAYOUT,
   PTX_NIR_MMA_SATFINITE,
   PTX_NIR_MMA_TYPE,
   PTX_NIR_MMA_OTHER,
};

/* The kind of a modifier of mma. */
static enum ptx_nir_mma_word
mma_word(const char *m)
{
   if (!strcmp(m, "sync"))
      return PTX_NIR_MMA_SYNC;
   if (!strcmp(m, "aligned"))
      return PTX_NIR_MMA_ALIGNED;
   if (m[0] == 'm' && strchr(m, 'k'))
      return PTX_NIR_MMA_SHAPE;
   if (!strcmp(m, "row") || !strcmp(m, "col"))
      return PTX_NIR_MMA_LAYOUT;
   if (!strcmp(m, "satfinite"))
      return PTX_NIR_MMA_SATFINITE;
   if (!strcmp(m, "f32") || !strcmp(m, "f16") || !strcmp(m, "s32") ||
       !strcmp(m, "s8") || !strcmp(m, "u8"))
      return PTX_NIR_MMA_TYPE;
   return PTX_NIR_MMA_OTHER;
}

/* The required modifiers and the layout pair of mma. */
static bool
mma_check(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          bool sync, bool aligned, bool have_shape, bool sat,
          unsigned nlayout, const char *layout[2], unsigned nty)
{
   if (!sync) {
      ptx_nir_fail(ctx, insn->line, "mma is missing .sync");
      return false;
   }
   if (!aligned) {
      ptx_nir_fail(ctx, insn->line, "mma is missing .aligned");
      return false;
   }
   if (!have_shape) {
      ptx_nir_fail(ctx, insn->line, "mma needs one shape, .m16n8k16 or "
                            ".m16n8k32");
      return false;
   }
   if (nlayout != MMA_LAYOUTS || strcmp(layout[0], "row") || strcmp(layout[1], "col")) {
      ptx_nir_fail(ctx, insn->line, "mma needs the .row.col layouts: this "
                            "compiler takes no other pair");
      return false;
   }
   if (nty != MMA_TYPES) {
      ptx_nir_fail(ctx, insn->line, "mma needs four types (dtype, atype, "
                            "btype, ctype)");
      return false;
   }
   if (sat) {
      ptx_nir_fail(ctx, insn->line, "mma.satfinite is not supported by this "
                            "compiler: it implements only the unsaturated "
                            "mma; remove .satfinite if that is acceptable");
      return false;
   }

   return true;
}

/*
 * The modifiers of mma.sync: .sync, .aligned, the shape (.m16n8k16 or
 * .m16n8k32), the layouts (.row.col), the four types (dtype, atype, btype,
 * ctype) and optionally .satfinite.  The other shapes and layouts are
 * refused: NAK's HMMA and IMMA take the forms this compiler names.
 */
static bool
mma_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
         struct ptx_nir_mma *form)
{
   bool sync = false, aligned = false, sat = false, have_shape = false;
   const char *ty[4];
   const char *layout[2];
   unsigned nty = 0, nlayout = 0, i;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      switch (mma_word(m)) {
      case PTX_NIR_MMA_SYNC:
         if (sync) {
            ptx_nir_fail(ctx, insn->line, "mma names .sync twice: remove the "
                                  "duplicate");
            return false;
         }
         sync = true;
         break;
      case PTX_NIR_MMA_ALIGNED:
         if (aligned) {
            ptx_nir_fail(ctx, insn->line, "mma names .aligned twice: remove the "
                                  "duplicate");
            return false;
         }
         aligned = true;
         break;
      case PTX_NIR_MMA_SHAPE: {
         unsigned k = mma_shape(ctx, insn, m);

         if (!k)
            return false;
         if (have_shape) {
            ptx_nir_fail(ctx, insn->line, "mma names more than one shape");
            return false;
         }
         have_shape = true;
         form->k32 = k == MMA_K_INT;
         break;
      }
      case PTX_NIR_MMA_LAYOUT:
         if (nlayout >= 2) {
            ptx_nir_fail(ctx, insn->line, "mma names more than two layouts");
            return false;
         }
         layout[nlayout++] = m;
         break;
      case PTX_NIR_MMA_SATFINITE:
         sat = true;
         break;
      case PTX_NIR_MMA_TYPE:
         if (nty >= 4) {
            ptx_nir_fail(ctx, insn->line, "the instruction mma names more "
                                  "than four types");
            return false;
         }
         ty[nty++] = m;
         break;
      default:
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction "
                               "mma is not supported: remove it, or use "
                               ".sync, .aligned, .m16n8k16, .m16n8k32, .row, "
                               ".col, .satfinite or a type (f32, f16, s32, "
                               "s8, u8)", m);
         return false;
      }
   }

   if (!mma_check(ctx, insn, sync, aligned, have_shape, sat, nlayout, layout,
                  nty))
      return false;

   return mma_types(ctx, insn, ty, form);
}

/* One register of a vector operand of mma. */
static nir_def *
mma_reg(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, op->name);

   return nir_load_var(&ctx->b, reg->var);
}

/* A vector operand of mma: len 32-bit integer registers. */
static bool
mma_vector(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           unsigned operand, unsigned len, const char *what, bool allow_f32)
{
   const struct ptx_operand *op = &insn->operands[operand];
   unsigned i;

   if (op->kind != PTX_OPERAND_VECTOR) {
      ptx_nir_fail(ctx, insn->line, "the %s of mma is not a vector", what);
      return false;
   }
   if (op->nelems != len) {
      ptx_nir_fail(ctx, insn->line, "the %s of mma needs %u registers, and it "
                            "has %u", what, len, op->nelems);
      return false;
   }

   for (i = 0; i < len; i++) {
      const struct ptx_operand *elem = &op->elems[i];
      struct ptx_nir_reg *reg;

      if (elem->kind != PTX_OPERAND_REG) {
         ptx_nir_fail(ctx, insn->line, "the %s element %u of mma is not a "
                               "register (the elements count from 1)", what,
                      i + 1);
         return false;
      }
      reg = ptx_nir_find_reg(ctx, elem->name);
      if (!reg) {
         ptx_nir_fail(ctx, insn->line, "the register %s is not declared: declare "
                               "it with .reg", elem->name);
         return false;
      }
      /*
       * The accumulators of the f32 forms are declared .f32 by a CUDA
       * compiler; the fragments of a and b and the packed f16 and integer
       * accumulators are untyped 32-bit registers.
       */
      if (!ptx_nir_reg_is_int32(reg) &&
          !(allow_f32 && reg->ty.bits == 32 && reg->ty.is_float)) {
         ptx_nir_fail(ctx, insn->line, "the %s element %s is a %s: mma needs "
                               "32-bit integer registers; declare it with "
                               ".reg .b32", what, elem->name,
                      ptx_type_name(reg->type));
         return false;
      }
   }

   return true;
}

/* The form of the instruction, and the first target of that form (middle/forms.c). */
static bool
mma_form_for_target(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    struct ptx_nir_mma *form)
{
   if (!mma_form(ctx, insn, form))
      return false;
   return ptx_nir_require_isa_form(ctx, insn->line,
                                   form->k32 ? PTX_NIR_ISA_FORM_MMA_S8_K32
                                             : PTX_NIR_ISA_FORM_MMA_F16_K16);
}

/*
 * mma.sync.aligned.{m16n8k16,m16n8k32}.row.col.{dtype}.{atype}.{btype}.{ctype}
 * d, a, b, c: the warp-level matrix multiply-add.  The four operands are the
 * fragments of the instruction, in the register order the ISA documents, and
 * NAK's HMMA and IMMA take exactly those fragments (the cooperative-matrix
 * muladd intrinsic, with the flags that name the shape and the element
 * types); the result is the channels of its definition, packed back into the
 * registers of d.
 */
bool
ptx_nir_lower_mma(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_mma form = { 0 };
   nir_builder *b = &ctx->b;
   struct ptx_nir_cmat_flags flags = { 0 };
   nir_def *a, *bb, *c, *r, *regs[MMA_MAX_REGS];
   unsigned a_len = MMA_A_REGS, b_len = MMA_B_REGS, c_len, d_len, i;
   uint32_t packed;
   bool f32_acc;

   if (!ptx_nir_check_form(ctx, insn, MMA_OPERANDS, false))
      return false;
   if (!mma_form_for_target(ctx, insn, &form))
      return false;

   c_len = form.f16 ? MMA_C_REGS_F16 : MMA_C_REGS_F32;
   d_len = c_len;

   f32_acc = !form.f16 && !form.k32;
   if (!mma_vector(ctx, insn, 0, d_len, "destination", f32_acc) ||
       !mma_vector(ctx, insn, 1, a_len, "operand a", false) ||
       !mma_vector(ctx, insn, 2, b_len, "operand b", false) ||
       !mma_vector(ctx, insn, 3, c_len, "operand c", f32_acc))
      return false;

   for (i = 0; i < a_len; i++)
      regs[i] = mma_reg(ctx, &insn->operands[1].elems[i]);
   a = nir_vec4(b, regs[0], regs[1], regs[2], regs[3]);

   regs[0] = mma_reg(ctx, &insn->operands[2].elems[0]);
   regs[1] = mma_reg(ctx, &insn->operands[2].elems[1]);
   bb = nir_vec2(b, regs[0], regs[1]);

   if (form.f16) {
      nir_def *lo = nir_unpack_32_2x16(b,
         mma_reg(ctx, &insn->operands[3].elems[0]));
      nir_def *hi = nir_unpack_32_2x16(b,
         mma_reg(ctx, &insn->operands[3].elems[1]));

      c = nir_vec4(b, nir_channel(b, lo, 0), nir_channel(b, lo, 1),
                   nir_channel(b, hi, 0), nir_channel(b, hi, 1));
   } else {
      for (i = 0; i < 4; i++)
         regs[i] = mma_reg(ctx, &insn->operands[3].elems[i]);
      c = nir_vec4(b, regs[0], regs[1], regs[2], regs[3]);
   }

   if (form.k32) {
      flags.cmat_type = PTX_NIR_CMAT_M16N8K32_INT;
      flags.a_type = form.a_u8 ? GLSL_TYPE_UINT8 : GLSL_TYPE_INT8;
      flags.b_type = form.b_u8 ? GLSL_TYPE_UINT8 : GLSL_TYPE_INT8;
   } else {
      flags.cmat_type = PTX_NIR_CMAT_M16N8K16_FLOAT;
      flags.a_type = flags.b_type = GLSL_TYPE_FLOAT16;
   }
   flags.sat = false;
   memcpy(&packed, &flags, sizeof(packed));

   r = nir_cmat_muladd_nv(b, 4, a, bb, c, .flags = packed);

   if (form.f16) {
      nir_def *d0 = nir_pack_32_2x16(b,
         nir_vec2(b, nir_channel(b, r, 0), nir_channel(b, r, 1)));
      nir_def *d1 = nir_pack_32_2x16(b,
         nir_vec2(b, nir_channel(b, r, 2), nir_channel(b, r, 3)));

      if (!ptx_nir_store_to_reg(ctx, insn->operands[0].elems[0].name, d0,
                                insn->line) ||
          !ptx_nir_store_to_reg(ctx, insn->operands[0].elems[1].name, d1,
                                insn->line))
         return false;
   } else {
      for (i = 0; i < 4; i++) {
         if (!ptx_nir_store_to_reg(ctx, insn->operands[0].elems[i].name,
                                   nir_channel(b, r, i), insn->line))
            return false;
      }
   }

   return true;
}
