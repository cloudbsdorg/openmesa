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
 * CloudBSD fork: the per-lane address of ldmatrix as the 32-bit shared offset NAK's LDSM takes.  The ISA lets the address of a shared
 * access be a 32-bit register (the program takes the low 32 bits of a pointer converted with cvta.to.shared, which is what clang writes
 * for an address given through inline assembly), and a 64-bit one is the same offset in its low 32 bits.
 */
static nir_def *
ldmatrix_offset(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr_op, const struct ptx_insn *insn)
{
   nir_builder *b = &ctx->b;
   struct ptx_nir_reg *reg = addr_op->base && addr_op->base->kind == PTX_OPERAND_REG ? ptx_nir_find_reg(ctx, addr_op->base->name) : NULL;
   nir_def *value;

   if (reg && reg->ty.bits == 32) {
      struct ptx_nir_ty ty = reg->ty;

      value = ptx_nir_operand_value(ctx, addr_op->base, &ty, insn);
      if (!value)
         return NULL;
      return addr_op->offset ? nir_iadd_imm(b, value, addr_op->offset) : value;
   }
   value = ptx_nir_address_value(ctx, addr_op, insn);
   return value ? nir_u2u32(b, value) : NULL;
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
   nir_def *off, *zero, *r;
   unsigned i;

   if (!ptx_nir_require_isa_form(ctx, insn->line, PTX_NIR_ISA_FORM_LDMATRIX))
      return false;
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

   off = ldmatrix_offset(ctx, addr_op, insn);
   if (!off)
      return false;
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
