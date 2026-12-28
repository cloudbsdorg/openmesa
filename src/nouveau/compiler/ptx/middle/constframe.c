/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constframe.c: the NIR builder of libnvptx (CloudBSD fork): the frame
 * rule and the escapes of the analysis of the kinds (constunit.c).  A frame
 * whose address is used as a value that nothing follows, while one of its slots
 * holds the address of something else, is refused; an address stored through an
 * atomic is stored to memory.
 */

#include "ptx_nir_private.h"

/* Is an operand, or an element of a vector operand, the address of a local object (or inside one)? */
static bool
holds_local_address(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   struct ptx_nir_kval k;
   unsigned i;

   if (op->kind == PTX_OPERAND_VECTOR) {
      for (i = 0; i < op->nelems; i++) {
         if (holds_local_address(ctx, &op->elems[i]))
            return true;
      }
      return false;
   }
   k = ptx_nir_operand_kval(ctx, op);
   return k.kind == PTX_KIND_LOCAL || k.kind == PTX_KIND_LOCALX;
}

/* A copy into or out of a vector does not keep the kind of an address. */
static bool
vector_copy(const struct ptx_insn *insn)
{
   return insn->noperands >= 2 && (insn->operands[0].kind == PTX_OPERAND_VECTOR ||
                                   insn->operands[1].kind == PTX_OPERAND_VECTOR);
}

/* Note that the address of a frame (an object, or NULL for some) is used as a value nothing follows. */
static void
note_escape(struct ptx_nir_kstate *ks, const struct ptx_insn *insn,
            const struct ptx_nir_symbol *obj)
{
   unsigned i;

   if (!obj) {
      if (!ks->esc_any) {
         ks->esc_any = true;
         ks->esc_any_line = insn->line;
      }
      return;
   }
   for (i = 0; i < ks->nesc; i++) {
      if (ks->esc[i].obj == obj)
         return;
   }
   if (ks->nesc == ks->esc_cap) {
      ks->esc_cap = ks->esc_cap ? ks->esc_cap * 2 : 8;
      ks->esc = reralloc(ks->ctx->mem_ctx, ks->esc, __typeof__(ks->esc[0]), ks->esc_cap);
   }
   ks->esc[ks->nesc].obj = obj;
   ks->esc[ks->nesc++].line = insn->line;
}

/* The frame of an operand that holds the address of a local object, or an element of a vector: NULL for none. */
static bool
local_operand(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
              const struct ptx_nir_symbol **obj)
{
   struct ptx_nir_kval k;
   unsigned i;

   if (op->kind == PTX_OPERAND_VECTOR) {
      for (i = 0; i < op->nelems; i++) {
         if (local_operand(ctx, &op->elems[i], obj))
            return true;
      }
      return false;
   }
   k = ptx_nir_operand_kval(ctx, op);
   *obj = k.obj;
   return k.kind == PTX_KIND_LOCAL || k.kind == PTX_KIND_LOCALX;
}

/* Is the address of a frame in operand i used where the kinds follow it: stored in a slot, or carried? */
static bool
followed_use(struct ptx_nir_kstate *ks, const struct ptx_insn *insn, unsigned i, bool carried)
{
   const struct ptx_nir_symbol *slot_obj;
   int64_t off;

   /* a spill, or a call's argument: a frame address stored in a slot named directly */
   if (ptx_nir_is_op(insn, "st") && i == 1 &&
       ptx_nir_direct_slot(ks->ctx, &insn->operands[0], &off, &slot_obj))
      return true;
   return carried && !(vector_copy(insn) && i == 1);
}

/*
 * The frame rule.  The address of a frame (a local object) may be the base of
 * a ld or a st, go through mov, cvta, add, sub, selp, min and max (the carry
 * list: the kind stays), be compared, or be stored in a slot named directly
 * (a spill, a call's parameter): the pointer is then followed by the kinds.
 * Any other occurrence, in any operand of any instruction (a vector element
 * and the base of an access that is not a ld or a st included), is an escape of
 * that frame, which is refused when a slot of the frame holds the address of
 * something else (the end of find_kinds): a pointer made from it could read or
 * write the slot and nothing follows it.
 */
void
ptx_nir_note_local_escape(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   bool base_use = ptx_nir_is_op(insn, "ld") || ptx_nir_is_op(insn, "st");
   bool carried = ptx_nir_is_op(insn, "mov") || ptx_nir_is_op(insn, "cvta") ||
                  ptx_nir_is_op(insn, "add") || ptx_nir_is_op(insn, "sub") ||
                  ptx_nir_is_op(insn, "selp") || ptx_nir_is_op(insn, "min") ||
                  ptx_nir_is_op(insn, "max") || ptx_nir_is_op(insn, "setp");
   const struct ptx_nir_symbol *obj = NULL;
   unsigned i;

   for (i = 0; i < insn->noperands; i++) {
      const struct ptx_operand *op = &insn->operands[i];

      if (op->kind == PTX_OPERAND_SINK)
         continue;
      if (op->kind == PTX_OPERAND_ADDRESS) {
         if (base_use || !op->base)
            continue;
         op = op->base;
      }
      if (local_operand(ks->ctx, op, &obj) && !followed_use(ks, insn, i, carried))
         note_escape(ks, insn, obj);
   }
}

/* An atomic or a red that takes an address (or a lost value) as its operand writes it to memory: an escape. */
void
ptx_nir_note_atomic_escape(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   unsigned i;

   if (!ptx_nir_is_op(insn, "atom") && !ptx_nir_is_op(insn, "red"))
      return;
   /* the first operand of an atom is the register that gets the old value: nothing is stored from it */
   for (i = ptx_nir_is_op(insn, "atom") ? 1 : 0; i < insn->noperands; i++) {
      struct ptx_nir_kval k;

      if (insn->operands[i].kind == PTX_OPERAND_ADDRESS)
         continue;
      k = ptx_nir_operand_kval(ks->ctx, &insn->operands[i]);
      if (k.kind == PTX_KIND_PARAM || k.kind == PTX_KIND_SHARED || k.kind == PTX_KIND_LOCAL ||
          k.kind == PTX_KIND_LOCALX || k.kind == PTX_KIND_MIXED)
         ptx_nir_note_flag(ks, &ks->mem_escape);
   }
}

/*
 * The frame rule's refusal: the line of an escape of a frame one of whose
 * slots holds the address of something else (or any frame, when the frame of
 * an escape is not known); 0 when there is none.
 */
unsigned
ptx_nir_frame_refusal(const struct ptx_nir_kstate *ks)
{
   unsigned i, j;

   for (i = 0; i < ks->nslots; i++) {
      const struct ptx_nir_slot *s = &ks->slots[i];

      if (!ptx_nir_kind_is_constdata(s->value.kind))
         continue;
      if (ks->esc_any)
         return ks->esc_any_line;
      for (j = 0; j < ks->nesc; j++) {
         if (ks->esc[j].obj == s->obj)
            return ks->esc[j].line;
      }
   }
   return 0;
}

