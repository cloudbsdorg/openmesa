/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/memvec.c: the NIR builder of libnvptx (CloudBSD fork): the .v2 and
 * .v4 forms of ld and st.  PTX ISA, ld and st: the vector forms access 2 or 4
 * consecutive elements of the type with one instruction, the first element
 * at the address; the whole access is at most 128 bits.
 */

#include "ptx_nir_insns.h"

/* The widest vector access, in bits. */
#define PTX_NIR_MEM_MAX_VEC_BITS 128

/* The elements of a vector access: 1 for the scalar form, 2 or 4. */
unsigned
ptx_nir_vector_width(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, bool *ok)
{
   unsigned n = 1, i;

   *ok = true;
   for (i = 0; i < insn->nmodifiers; i++) {
      unsigned m = !strcmp(insn->modifiers[i], "v2") ? 2 :
                   !strcmp(insn->modifiers[i], "v4") ? 4 : 0;

      if (!m)
         continue;
      if (n != 1) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s names two vector "
                               "widths", insn->opcode);
         *ok = false;
      }
      n = m;
   }
   return n;
}

/*
 * The form of a vector access: the operand is a vector of as many elements
 * as the modifier names, and the whole access is at most 128 bits (the ISA:
 * .v4 does not exist for 64-bit types).
 */
bool
ptx_nir_check_vector_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  const struct ptx_operand *vec, const struct ptx_nir_ty *ty,
                  unsigned n)
{
   if (insn->noperands != 2) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s takes 2 operands, not "
                            "%u", insn->opcode, insn->noperands);
      return false;
   }
   if (vec->kind != PTX_OPERAND_VECTOR || vec->nelems != n) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s with .v%u needs a "
                            "vector of %u elements", insn->opcode, n, n);
      return false;
   }
   if (ty->bits * n > PTX_NIR_MEM_MAX_VEC_BITS) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s with .v%u of %u-bit "
                            "elements is wider than %u bits", insn->opcode, n,
                   ty->bits, PTX_NIR_MEM_MAX_VEC_BITS);
      return false;
   }
   return true;
}

/* ld.vN: one load of the vector, then the elements into their registers. */
bool
ptx_nir_lower_load_vec(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               enum ptx_nir_space space, nir_def *addr, const void *base,
               uint64_t offset, const struct ptx_nir_ty *ty, unsigned n)
{
   const struct ptx_operand *vec = &insn->operands[0];
   unsigned bytes = (ty->bits + 7) / 8, i;
   enum ptx_nir_space prov[4];
   unsigned dst_bits[4] = { 0 };
   nir_def *value;

   for (i = 0; i < n; i++) {
      struct ptx_nir_ty dst_ty;

      prov[i] = PTX_NIR_NSPACES;
      if (vec->elems[i].kind == PTX_OPERAND_SINK)
         continue;
      if (vec->elems[i].kind != PTX_OPERAND_REG) {
         ptx_nir_fail(ctx, insn->line, "an element of the vector of %s is "
                               "not a register", insn->opcode);
         return false;
      }
      if (!ptx_nir_reg_ty(ctx, vec->elems[i].name, &dst_ty, insn->line))
         return false;
      dst_bits[i] = dst_ty.bits;
      if (dst_ty.bits < ty->bits) {
         ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                               "instruction %s loads %u bits; declare the "
                               "register wider or load a narrower type",
                      vec->elems[i].name, dst_ty.bits, insn->opcode, ty->bits);
         return false;
      }
      /* CloudBSD fork: each element of the vector is a read of its own, with
       * the space a single read of the parameter space gives: a 64-bit value
       * loaded from the parameters of an entry kernel is a global address (the
       * launch passes global pointers).  A value spilled to the local memory
       * keeps the space it was stored with, and the elements are at their own
       * offsets. */
      if (space == PTX_NIR_PARAM) {
         if (ty->bits == 64)
            prov[i] = PTX_NIR_GLOBAL;
      } else if (space == PTX_NIR_LOCAL) {
         prov[i] = ptx_nir_spill_lookup(ctx, base, offset + i * bytes, bytes);
      }
   }

   value = nir_load_deref(&ctx->b,
                          ptx_nir_deref_of_address_vec(ctx, space, addr, ty, n));
   for (i = 0; i < n; i++) {
      nir_def *elem;

      if (vec->elems[i].kind == PTX_OPERAND_SINK)
         continue;
      elem = nir_channel(&ctx->b, value, i);
      if (dst_bits[i] > ty->bits)
         elem = ptx_nir_widen(ctx, elem, ty, dst_bits[i]);
      if (!ptx_nir_store_to_reg(ctx, vec->elems[i].name, elem, insn->line))
         return false;
      ptx_nir_set_reg_space(ctx, vec->elems[i].name, prov[i]);
      if (space == PTX_NIR_LOCAL &&
          ptx_nir_spill_conflicts(ctx, base, offset + i * bytes, bytes))
         ptx_nir_set_reg_conflict(ctx, vec->elems[i].name);
   }
   return true;
}

/* st.vN: the elements gathered into one vector and one store. */
bool
ptx_nir_lower_store_vec(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                enum ptx_nir_space space, nir_def *addr, const void *base,
                uint64_t offset, const struct ptx_nir_ty *ty, unsigned n)
{
   const struct ptx_operand *vec = &insn->operands[1];
   unsigned bytes = (ty->bits + 7) / 8, i;
   nir_def *elems[4];

   if (space == PTX_NIR_PARAM || space == PTX_NIR_CONST) {
      ptx_nir_fail(ctx, insn->line, "a store to the %s space is not "
                            "supported", space == PTX_NIR_PARAM ?
                            "parameter" : "constant data");
      return false;
   }

   for (i = 0; i < n; i++) {
      elems[i] = ptx_nir_store_value(ctx, insn, &vec->elems[i], ty);
      if (!elems[i])
         return false;
   }

   nir_store_deref(&ctx->b,
                   ptx_nir_deref_of_address_vec(ctx, space, addr, ty, n),
                   nir_vec(&ctx->b, elems, n), (1u << n) - 1);

   if (space == PTX_NIR_LOCAL) {
      for (i = 0; i < n; i++) {
         if (ptx_nir_operand_conflicts(ctx, &vec->elems[i]))
            ptx_nir_spill_record_conflict(ctx, base, offset + i * bytes, bytes);
         else
            ptx_nir_spill_record(ctx, base, offset + i * bytes, bytes,
                         ptx_nir_operand_space(ctx, &vec->elems[i]));
      }
   }
   return true;
}
