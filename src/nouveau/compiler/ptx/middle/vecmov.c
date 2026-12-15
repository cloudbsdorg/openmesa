/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/vecmov.c: the NIR builder of libnvptx (CloudBSD fork): mov between a
 * register and a vector of registers.
 *
 * "mov.b64 {%r1, %r2}, %rd1" splits the register into elements of equal
 * width, the first holding the low bits; "mov.b64 %rd1, {%r1, %r2}" packs
 * the elements into the register, the first in the low bits.
 */

#include "ptx_nir_private.h"

/* The element of a vector as the register it names, or NULL for a sink. */
static bool
element_reg(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_operand *elem, unsigned bits,
            struct ptx_nir_reg **reg)
{
   *reg = NULL;

   if (elem->kind == PTX_OPERAND_SINK)
      return true;

   if (elem->kind != PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line, "an element of the vector of mov is not a "
                   "register: use a register of %u bits", bits);
      return false;
   }

   *reg = ptx_nir_find_reg(ctx, elem->name);
   if (!*reg) {
      ptx_nir_fail(ctx, insn->line, "the register %s is not declared",
                   elem->name);
      return false;
   }

   if ((*reg)->ty.bits != bits) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: an element "
                   "of the vector of %s holds %u bits", elem->name,
                   (*reg)->ty.bits, insn->opcode, bits);
      return false;
   }

   return true;
}

/* The width of an element, or 0 with a diagnostic. */
static unsigned
element_bits(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_operand *vec, unsigned bits)
{
   if (vec->nelems < 2 || bits % vec->nelems != 0 ||
       (bits / vec->nelems != 16 && bits / vec->nelems != 32)) {
      ptx_nir_fail(ctx, insn->line, "mov of %u bits does not split into %u "
                   "elements: a 64-bit register has 2 elements of 32 bits or "
                   "4 of 16 bits, a 32-bit register has 2 of 16 bits",
                   bits, vec->nelems);
      return 0;
   }

   return bits / vec->nelems;
}

/*
 * mov of a register to a vector (a split) or of a vector to a register; vec is
 * the operand that is the vector.
 */
bool
ptx_nir_lower_mov_vector(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                         const struct ptx_operand *vec)
{
   const struct ptx_operand *dst = &insn->operands[0];
   const struct ptx_operand *src = &insn->operands[1];
   struct ptx_nir_ty ty;
   nir_builder *b = &ctx->b;
   struct ptx_nir_reg *regs[PTX_MAX_VECTOR];
   unsigned width, i;
   nir_def *whole;

   if (dst->kind == PTX_OPERAND_VECTOR && src->kind == PTX_OPERAND_VECTOR) {
      ptx_nir_fail(ctx, insn->line, "mov names a vector on both sides: a vector "
                   "is on one side only");
      return false;
   }

   if (!ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   width = element_bits(ctx, insn, vec, ty.bits);
   if (!width)
      return false;

   if (vec == src) {
      struct ptx_nir_ty rty = ty;

      if (dst->kind != PTX_OPERAND_REG) {
         ptx_nir_fail(ctx, insn->line, "the destination of mov is not a "
                      "register: a vector is packed into a register");
         return false;
      }

      whole = nir_imm_intN_t(b, 0, ty.bits);
      for (i = 0; i < vec->nelems; i++) {
         struct ptx_nir_reg *reg;
         nir_def *part;

         if (!element_reg(ctx, insn, &vec->elems[i], width, &reg))
            return false;
         if (!reg) {
            ptx_nir_fail(ctx, insn->line, "a sink cannot be packed into a "
                         "register: name the element");
            return false;
         }

         part = nir_u2uN(b, nir_load_var(b, reg->var), ty.bits);
         whole = nir_ior(b, whole, nir_ishl_imm(b, part, i * width));
      }

      if (!ptx_nir_reg_ty(ctx, dst->name, &rty, insn->line))
         return false;
      if (rty.bits != ty.bits) {
         ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: mov.%s "
                      "moves %u bits", dst->name, rty.bits,
                      ptx_type_name(ty.type), ty.bits);
         return false;
      }

      return ptx_nir_store_to_reg(ctx, dst->name, whole, insn->line);
   }

   whole = ptx_nir_operand_value(ctx, src, &ty, insn);
   if (!whole)
      return false;

   /* Resolve every element before any is written: a half split is a bug. */
   for (i = 0; i < vec->nelems; i++) {
      if (!element_reg(ctx, insn, &vec->elems[i], width, &regs[i]))
         return false;
   }

   for (i = 0; i < vec->nelems; i++) {
      nir_def *part;

      if (!regs[i])
         continue;

      part = nir_u2uN(b, nir_ushr_imm(b, whole, i * width), width);
      if (!ptx_nir_store_to_reg(ctx, vec->elems[i].name, part, insn->line))
         return false;
   }

   return true;
}
