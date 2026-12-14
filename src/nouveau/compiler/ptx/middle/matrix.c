/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/matrix.c: the NIR builder of libnvptx (CloudBSD fork): the
 * warp-level matrix load ldmatrix.
 */

#include "ptx_nir_private.h"

/* What an ldmatrix names: the number of matrices and the transpose. */
struct ptx_nir_ldmatrix {
   unsigned count; /* 1, 2 or 4 */
   bool trans;
};

/* The number of matrices of an .x1, .x2 or .x4 modifier, or zero. */
static unsigned
ldmatrix_count(const char *m)
{
   if (!strcmp(m, "x1"))
      return 1;
   if (!strcmp(m, "x2"))
      return 2;
   if (!strcmp(m, "x4"))
      return 4;
   return 0;
}

/*
 * The modifiers of ldmatrix: .sync, .aligned, the shape .m8n8, the number of
 * matrices (.x1, .x2 or .x4), the type .b16, the state space .shared{.cta}
 * and optionally .trans.  The ISA has no other shape for this instruction.
 */
static bool
ldmatrix_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              struct ptx_nir_ldmatrix *form)
{
   bool sync = false, aligned = false, shape = false, b16 = false;
   unsigned count = 0, i;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "sync")) {
         sync = true;
      } else if (!strcmp(m, "aligned")) {
         aligned = true;
      } else if (!strcmp(m, "m8n8")) {
         shape = true;
      } else if (ldmatrix_count(m)) {
         if (count) {
            ptx_nir_fail(ctx, insn->line, "ldmatrix names the number of "
                                  "matrices twice");
            return false;
         }
         count = ldmatrix_count(m);
      } else if (!strcmp(m, "b16")) {
         b16 = true;
      } else if (!strcmp(m, "trans")) {
         if (form->trans) {
            ptx_nir_fail(ctx, insn->line, "ldmatrix names .trans twice");
            return false;
         }
         form->trans = true;
      } else if (!strcmp(m, "shared") || !strcmp(m, "shared::cta")) {
         /* The state space is checked with the address below. */
      } else {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction "
                               "ldmatrix is not supported: this compiler takes "
                               ".m8n8 with .b16", m);
         return false;
      }
   }

   if (!sync) {
      ptx_nir_fail(ctx, insn->line, "ldmatrix is missing .sync");
      return false;
   }
   if (!aligned) {
      ptx_nir_fail(ctx, insn->line, "ldmatrix is missing .aligned");
      return false;
   }
   if (!shape) {
      ptx_nir_fail(ctx, insn->line, "ldmatrix is missing .m8n8 (the only shape "
                            "this compiler takes)");
      return false;
   }
   if (!b16) {
      ptx_nir_fail(ctx, insn->line, "ldmatrix is missing .b16 (the only type "
                            "this compiler takes)");
      return false;
   }
   if (!count) {
      ptx_nir_fail(ctx, insn->line, "ldmatrix is missing .x1/.x2/.x4 (the "
                            "number of matrices)");
      return false;
   }

   form->count = count;
   return true;
}

/*
 * ldmatrix.sync.aligned.m8n8.x{1,2,4}.b16{.trans} d, [a]: the load of one,
 * two or four 8x8 matrices of 16-bit values from shared memory.  Each thread
 * gives its own address; the matrices go to the registers of the vector d,
 * two 16-bit elements in each 32-bit register.  NAK's LDSM instruction takes
 * a matrix count, a layout (the transposed form) and the per-lane address,
 * and the NIR intrinsic nir_intrinsic_cmat_load_shared_nv lowers to it.
 */
bool
ptx_nir_lower_ldmatrix(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ldmatrix form = { 0, false };
   const struct ptx_operand *addr_op;
   enum ptx_nir_space space;
   nir_builder *b = &ctx->b;
   nir_def *addr, *off, *zero, *r;
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 2, false))
      return false;
   if (!ldmatrix_form(ctx, insn, &form))
      return false;

   if (insn->operands[0].kind != PTX_OPERAND_VECTOR) {
      ptx_nir_fail(ctx, insn->line, "ldmatrix .x%u needs a destination vector of "
                            "%u registers, and the destination is not a vector",
                   form.count, form.count);
      return false;
   }
   if (insn->operands[0].nelems != form.count) {
      ptx_nir_fail(ctx, insn->line, "ldmatrix .x%u needs a destination vector of "
                            "%u registers, and the destination has %u",
                   form.count, form.count, insn->operands[0].nelems);
      return false;
   }

   for (i = 0; i < form.count; i++) {
      const struct ptx_operand *op = &insn->operands[0].elems[i];
      struct ptx_nir_reg *reg;

      if (op->kind != PTX_OPERAND_REG) {
         ptx_nir_fail(ctx, insn->line, "the destination element %u of ldmatrix "
                               "is not a register (the elements count from 1)",
                      i + 1);
         return false;
      }
      reg = ptx_nir_find_reg(ctx, op->name);
      if (!reg) {
         ptx_nir_fail(ctx, insn->line, "the register %s is not declared: declare "
                               "it with .reg", op->name);
         return false;
      }
      if (!ptx_nir_reg_is_int32(reg)) {
         ptx_nir_fail(ctx, insn->line, "the destination %s is a %s: ldmatrix "
                               "needs 32-bit integer registers", op->name,
                      ptx_type_name(reg->type));
         return false;
      }
   }

   addr_op = &insn->operands[1];
   if (addr_op->kind != PTX_OPERAND_ADDRESS) {
      ptx_nir_fail(ctx, insn->line, "the instruction ldmatrix does not read an "
                            "address: write the source as [address]");
      return false;
   }
   if (!ptx_nir_access_space(ctx, insn, addr_op, "reads", &space))
      return false;
   if (space != PTX_NIR_SHARED) {
      ptx_nir_fail(ctx, insn->line, "the instruction ldmatrix reads shared "
                            "memory, and the address names %s: use a .shared "
                            "address, or convert with cvta.to.shared",
                   ptx_nir_space_names[space]);
      return false;
   }

   addr = ptx_nir_address_value(ctx, addr_op, insn);
   if (!addr)
      return false;

   off = nir_u2u32(b, addr);
   /*
    * LDSM takes the per-lane address alone; the uniform base of the
    * intrinsic is zero, and the offset is the one in the address.
    */
   zero = nir_imm_zero(b, 1, 32);
   /*
    * The layout: NAK's from_nir.rs maps a column-major matrix to the
    * transposed LDSM (LdsmSize::MT8N8), so .trans is column-major here and
    * the plain load is row-major.
    */
   r = nir_cmat_load_shared_nv(b, form.count, 32, off, zero,
                               .num_matrices = form.count,
                               .matrix_layout = form.trans
                                  ? GLSL_MATRIX_LAYOUT_COLUMN_MAJOR
                                  : GLSL_MATRIX_LAYOUT_ROW_MAJOR,
                               .base = 0);

   for (i = 0; i < form.count; i++) {
      if (!ptx_nir_store_to_reg(ctx, insn->operands[0].elems[i].name,
                                nir_channel(b, r, i), insn->line))
         return false;
   }

   return true;
}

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

/* Do the four types of mma equal the expected four? */
static bool
mma_types_match(const char *ty[4], const char *const want[4])
{
   unsigned i;

   for (i = 0; i < 4; i++) {
      if (strcmp(ty[i], want[i]))
         return false;
   }
   return true;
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
   if (nlayout != 2 || strcmp(layout[0], "row") || strcmp(layout[1], "col")) {
      ptx_nir_fail(ctx, insn->line, "mma needs the .row.col layouts: this "
                            "compiler takes no other pair");
      return false;
   }
   if (nty != 4) {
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
         form->k32 = k == 32;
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
           unsigned operand, unsigned len, const char *what)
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
      if (!ptx_nir_reg_is_int32(reg)) {
         ptx_nir_fail(ctx, insn->line, "the %s element %s is a %s: mma needs "
                               "32-bit integer registers; declare it with "
                               ".reg .b32", what, elem->name,
                      ptx_type_name(reg->type));
         return false;
      }
   }

   return true;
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
   nir_def *a, *bb, *c, *r, *regs[4];
   unsigned a_len = 4, b_len = 2, c_len, d_len, i;
   uint32_t packed;

   if (!ptx_nir_check_form(ctx, insn, 4, false))
      return false;
   if (!mma_form(ctx, insn, &form))
      return false;

   c_len = form.f16 ? 2 : 4;
   d_len = c_len;

   if (!mma_vector(ctx, insn, 0, d_len, "destination") ||
       !mma_vector(ctx, insn, 1, a_len, "operand a") ||
       !mma_vector(ctx, insn, 2, b_len, "operand b") ||
       !mma_vector(ctx, insn, 3, c_len, "operand c"))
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
