/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/vecmov.c: the NIR builder of libnvptx (CloudBSD fork): the vector
 * forms of mov.
 *
 * PTX ISA, mov: "mov.type d, a" with a vector on one side packs or unpacks
 * a register.  With the vector on the right, the elements are packed into
 * the register, the first element in the low bits.  With the vector on the
 * left, the register is unpacked into the elements, the first element taking
 * the low bits.  An element of the destination vector may be the sink "_",
 * which discards that part (the ISA, "Sink symbol": it may stand where a
 * destination is not needed).  The width of the elements times their number is
 * the width of the type of the instruction: mov.b32 takes two 16-bit
 * elements (or four 8-bit ones) and mov.b64 two 32-bit elements (or four
 * 16-bit ones).
 */

#include "ptx_nir_insns.h"

/* The width of the type of a vector mov that has elements: 32 and 64 bits. */
#define PTX_NIR_MOV_B32 32
#define PTX_NIR_MOV_B64 64
#define PTX_NIR_MOV_PAIR 2
#define PTX_NIR_MOV_QUAD 4

/*
 * The width of one element of the vector, or 0 with a diagnostic.  The forms
 * are mov.b32 with two 16-bit elements, and mov.b64 with two 32-bit
 * elements or four 16-bit ones.
 */
static unsigned
vector_elem_bits(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 const struct ptx_operand *vec, const struct ptx_nir_ty *ty)
{
   bool quad_ok = ty->bits == PTX_NIR_MOV_B64;

   if (ty->bits != PTX_NIR_MOV_B32 && ty->bits != PTX_NIR_MOV_B64) {
      ptx_nir_fail(ctx, insn->line, "the vector form of %s takes .b32 or "
                            ".b64, not %u bits", insn->opcode, ty->bits);
      return 0;
   }
   if (vec->nelems != PTX_NIR_MOV_PAIR &&
       !(quad_ok && vec->nelems == PTX_NIR_MOV_QUAD)) {
      ptx_nir_fail(ctx, insn->line,
                   "a vector of %u elements: mov.b%u takes %s",
                   vec->nelems, ty->bits,
                   quad_ok ? "2 elements of 32 bits or 4 of 16 bits"
                           : "2 elements of 16 bits");
      return 0;
   }

   return ty->bits / vec->nelems;
}

/* The register of an element, checked against the width of the element. */
static bool
elem_reg_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_operand *elem, unsigned bits, bool is_dest)
{
   struct ptx_nir_ty ety;

   if (elem->kind == PTX_OPERAND_SINK && !is_dest) {
      ptx_nir_fail(ctx, insn->line, "the sink _ is only for the destination "
                            "vector of an unpack: a pack reads registers");
      return false;
   }
   if (elem->kind != PTX_OPERAND_REG || !ptx_nir_find_reg(ctx, elem->name)) {
      ptx_nir_fail(ctx, insn->line, "an element of the vector operand of %s "
                            "is not a declared register: write a register, "
                            "or _ in an unpack", insn->opcode);
      return false;
   }
   if (!ptx_nir_reg_ty(ctx, elem->name, &ety, insn->line))
      return false;
   if (ety.bits != bits) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                            "elements of this vector operand of %s are %u "
                            "bits wide; use a register of %u bits", elem->name,
                   ety.bits, insn->opcode, bits, bits);
      return false;
   }

   return true;
}

/* The scalar side of the mov is a register of the width of the type. */
static bool
scalar_reg_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const struct ptx_operand *op, const struct ptx_nir_ty *ty)
{
   struct ptx_nir_ty rty;

   if (op->kind != PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line, "mov with a vector needs a register on the "
                            "other side; load the value into a register first");
      return false;
   }
   if (!ptx_nir_reg_ty(ctx, op->name, &rty, insn->line))
      return false;
   if (rty.bits != ty->bits) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: mov.b%u "
                            "moves %u bits", op->name, rty.bits, ty->bits,
                   ty->bits);
      return false;
   }

   return true;
}

/* mov of a register into a vector: the unpack, with "_" for a discarded part. */
static bool
unpack_to_vector(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 const struct ptx_nir_ty *ty)
{
   const struct ptx_operand *vec = &insn->operands[0];
   unsigned ebits = vector_elem_bits(ctx, insn, vec, ty), i;
   nir_def *value;

   if (!ebits)
      return false;

   for (i = 0; i < vec->nelems; i++) {
      if (vec->elems[i].kind == PTX_OPERAND_SINK)
         continue;
      if (!elem_reg_ok(ctx, insn, &vec->elems[i], ebits, true))
         return false;
   }

   value = ptx_nir_operand_value(ctx, &insn->operands[1], ty, insn);
   if (!value)
      return false;

   for (i = 0; i < vec->nelems; i++) {
      nir_def *part;

      if (vec->elems[i].kind == PTX_OPERAND_SINK)
         continue;
      part = nir_u2uN(&ctx->b, nir_ushr_imm(&ctx->b, value, i * ebits), ebits);
      if (!ptx_nir_store_to_reg(ctx, vec->elems[i].name, part, insn->line))
         return false;
   }

   return true;
}

/* mov of a vector into a register: the pack, the first element lowest. */
static bool
pack_from_vector(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 const struct ptx_nir_ty *ty)
{
   const struct ptx_operand *vec = &insn->operands[1];
   unsigned ebits = vector_elem_bits(ctx, insn, vec, ty), i;
   nir_def *packed = NULL;

   if (!ebits)
      return false;

   for (i = 0; i < vec->nelems; i++) {
      struct ptx_nir_reg *reg;
      nir_def *part;

      if (!elem_reg_ok(ctx, insn, &vec->elems[i], ebits, false))
         return false;
      reg = ptx_nir_find_reg(ctx, vec->elems[i].name);
      part = nir_u2uN(&ctx->b, nir_load_var(&ctx->b, reg->var), ty->bits);
      if (i)
         part = nir_ishl_imm(&ctx->b, part, i * ebits);
      packed = packed ? nir_ior(&ctx->b, packed, part) : part;
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, packed, insn->line);
}

/* The mov with a vector on one side. */
bool
ptx_nir_lower_mov_vector(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   unsigned i;

   /*
    * mov.v2.b32 and mov.v4.b32 name vectors of elements of the type, which
    * is not the pack of a register of this file: they are refused.
    */
   for (i = 0; i < insn->nmodifiers; i++) {
      if (!strcmp(insn->modifiers[i], "v2") || !strcmp(insn->modifiers[i], "v4")) {
         ptx_nir_fail(ctx, insn->line, "the vector-qualified %s.%s is not "
                               "supported; split it into scalar moves, or "
                               "write mov.b32 {a, b}, r to unpack and "
                               "mov.b32 r, {a, b} to pack", insn->opcode,
                      insn->modifiers[i]);
         return false;
      }
   }

   if (!ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   if (insn->operands[0].kind == PTX_OPERAND_VECTOR) {
      return scalar_reg_ok(ctx, insn, &insn->operands[1], &ty) &&
             unpack_to_vector(ctx, insn, &ty);
   }

   return scalar_reg_ok(ctx, insn, &insn->operands[0], &ty) &&
          pack_from_vector(ctx, insn, &ty);
}
