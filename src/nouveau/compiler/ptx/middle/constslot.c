/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constslot.c: the NIR builder of libnvptx (CloudBSD fork): the kinds
 * the instructions of the carry list give (constmark.c), and the local slots
 * a TABLE, PARAM or MIXED value may be stored to and read back from.
 */

#include "ptx_nir_private.h"

static struct ptx_nir_slot *
slot_find(struct ptx_nir_kstate *ks, const struct ptx_nir_symbol *obj, int64_t off,
          unsigned bytes, bool create)
{
   unsigned i;

   for (i = 0; i < ks->nslots; i++) {
      struct ptx_nir_slot *s = &ks->slots[i];

      if (s->obj == obj && s->offset == off && s->bytes == bytes)
         return s;
   }

   if (!create)
      return NULL;
   if (ks->nslots == ks->cap) {
      ks->cap = ks->cap ? ks->cap * 2 : 16;
      ks->slots = reralloc(ks->ctx->mem_ctx, ks->slots, struct ptx_nir_slot, ks->cap);
   }
   ks->slots[ks->nslots] = (struct ptx_nir_slot){ obj, off, bytes, ptx_nir_kv(PTX_KIND_UNSET, NULL) };
   return &ks->slots[ks->nslots++];
}

/* Raise a flag of the state, once. */
void
ptx_nir_note_flag(struct ptx_nir_kstate *ks, bool *flag)
{
   if (!*flag) {
      *flag = true;
      ks->changed = true;
   }
}

/* What a load of [off, off + bytes) of an object gives: the slot, or MIXED when it overlaps another. */
static struct ptx_nir_kval
slot_load(struct ptx_nir_kstate *ks, const struct ptx_nir_symbol *obj, int64_t off,
          unsigned bytes)
{
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_UNSET, NULL);
   bool partial = false;
   unsigned i;

   for (i = 0; i < ks->nslots; i++) {
      const struct ptx_nir_slot *s = &ks->slots[i];

      if (s->obj != obj || s->offset >= off + (int64_t)bytes ||
          off >= s->offset + (int64_t)s->bytes)
         continue;
      partial |= s->offset != off || s->bytes != bytes;
      if (s->offset == off && s->bytes == bytes)
         r = ptx_nir_kjoin(r, s->value);
      else if (ptx_nir_kind_is_constdata(s->value.kind))
         return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   }

   /* a store of another width overlaps the slot: the bytes are not that value any more */
   if (partial && ptx_nir_kind_is_constdata(r.kind))
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   return r.kind == PTX_KIND_UNSET ? ptx_nir_kv(PTX_KIND_NONE, NULL) : r;
}

/* The bytes one access moves per element; one byte when the type is unknown, which overlaps (and so refuses) every slot it touches. */
static unsigned
element_bytes(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;

   return ptx_nir_ty_of_insn(ctx, insn, &ty) ? (ty.bits + 7) / 8 : 1;
}

/* The load of one element, or of a vector: the join of the slots its elements read. */
static struct ptx_nir_kval
vector_slot_load(struct ptx_nir_kstate *ks, const struct ptx_insn *insn,
                 const struct ptx_nir_symbol *obj, int64_t off)
{
   const struct ptx_operand *d = &insn->operands[0];
   unsigned bytes = element_bytes(ks->ctx, insn), i;
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_UNSET, NULL);

   if (d->kind != PTX_OPERAND_VECTOR)
      return slot_load(ks, obj, off, bytes);
   for (i = 0; i < d->nelems; i++)
      r = ptx_nir_kjoin(r, slot_load(ks, obj, off + (int64_t)i * bytes, bytes));
   return r;
}

/* What an instruction that reads memory gives the register it writes. */
static struct ptx_nir_kval
load_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   const struct ptx_operand *a = &insn->operands[1];
   struct ptx_nir_kval b;
   enum ptx_nir_space named = ptx_nir_named_space(insn);
   const struct ptx_nir_symbol *obj;
   int64_t off;

   if (a->kind != PTX_OPERAND_ADDRESS || !a->base)
      return ptx_nir_kv(PTX_KIND_NONE, NULL);
   b = ptx_nir_operand_kval(ks->ctx, a->base);
   if (b.kind == PTX_KIND_UNSET || b.kind == PTX_KIND_MIXED)
      return b;
   if (b.kind == PTX_KIND_TABLE || b.kind == PTX_KIND_PARAM)
      return ptx_nir_kv(PTX_KIND_NONE, NULL); /* a table and a parameter hold data */

   if (named == PTX_NIR_GLOBAL || named == PTX_NIR_SHARED ||
       named == PTX_NIR_CONST || named == PTX_NIR_PARAM)
      return ptx_nir_kv(PTX_KIND_NONE, NULL);

   if (ptx_nir_direct_slot(ks->ctx, a, &off, &obj))
      return vector_slot_load(ks, insn, obj, off);

   /* a pointer the builder does not follow: no pointer into a local object exists unless the function is refused (constaddr.c) */
   return ptx_nir_kv(PTX_KIND_NONE, NULL);
}

/* The kind of the sources the data operands of selp, min and max give. */
static struct ptx_nir_kval
select_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_UNSET, NULL);
   unsigned i;

   for (i = 1; i < 3 && i < insn->noperands; i++) {
      struct ptx_nir_kval k = ptx_nir_operand_kval(ks->ctx, &insn->operands[i]);

      /* a data operand with no definition (yet) leaves the result open: it is not the identity of the join */
      if (k.kind == PTX_KIND_UNSET)
         return k;
      r = ptx_nir_kjoin(r, k);
   }
   return r;
}

static bool
is_local_kind(enum ptx_nir_kind kind)
{
   return kind == PTX_KIND_LOCAL || kind == PTX_KIND_LOCALX;
}

/* add and sub where no operand is constant data: an address inside a local object, or data. */
static struct ptx_nir_kval
local_sum_kval(struct ptx_nir_kval a, struct ptx_nir_kval b, bool sub)
{
   /* (an address inside a local object is a use of the object's address: an escape, constmark.c) */
   if (a.kind == PTX_KIND_LOCAL || a.kind == PTX_KIND_LOCALX)
      return ptx_nir_kv(PTX_KIND_LOCALX, a.obj);
   if ((b.kind == PTX_KIND_LOCAL || b.kind == PTX_KIND_LOCALX) && !sub)
      return ptx_nir_kv(PTX_KIND_LOCALX, b.obj);
   return ptx_nir_kv(PTX_KIND_NONE, NULL);
}

/* The difference of two addresses of one kind, or of two addresses inside one local object. */
static bool
difference_is_offset(struct ptx_nir_kval a, struct ptx_nir_kval b)
{
   if (a.kind == b.kind && a.kind != PTX_KIND_NONE && a.obj == b.obj)
      return true;
   return a.obj && a.obj == b.obj && is_local_kind(a.kind) && is_local_kind(b.kind);
}

/* add and sub: an address plus an offset keeps the kind; the difference of two is data. */
static struct ptx_nir_kval
add_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   struct ptx_nir_kval a, b;
   bool sub = ptx_nir_is_op(insn, "sub");

   if (insn->noperands < 3)
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   a = ptx_nir_operand_kval(ks->ctx, &insn->operands[1]);
   b = ptx_nir_operand_kval(ks->ctx, &insn->operands[2]);
   if (a.kind == PTX_KIND_UNSET || b.kind == PTX_KIND_UNSET)
      return ptx_nir_kv(PTX_KIND_UNSET, NULL);
   if (a.kind == PTX_KIND_MIXED || b.kind == PTX_KIND_MIXED)
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);

   if (sub && difference_is_offset(a, b))
      return ptx_nir_kv(PTX_KIND_NONE, NULL);
   if (ptx_nir_kind_is_constdata(a.kind) && b.kind == PTX_KIND_NONE)
      return a;
   if (ptx_nir_kind_is_constdata(b.kind) && a.kind == PTX_KIND_NONE && !sub)
      return b;
   if (ptx_nir_kind_is_constdata(a.kind) || ptx_nir_kind_is_constdata(b.kind))
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   return local_sum_kval(a, b, sub);
}

/* A value split into elements or put together from them: the kind is kept as data, or as a local address. */
static struct ptx_nir_kval
vector_kval(struct ptx_nir_kval s)
{
   if (ptx_nir_kind_is_constdata(s.kind))
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   return ptx_nir_kv(PTX_KIND_NONE, NULL);
}

/* mov and cvta: the kind of the source. */
static struct ptx_nir_kval
copy_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   struct ptx_nir_kval s;
   bool vector = insn->operands[0].kind == PTX_OPERAND_VECTOR ||
                 insn->operands[1].kind == PTX_OPERAND_VECTOR;

   s = ptx_nir_operand_kval(ks->ctx, &insn->operands[1]);
   if (s.kind == PTX_KIND_UNSET)
      return s;
   if (vector)
      return vector_kval(s);
   if (!ptx_nir_is_op(insn, "cvta"))
      return s;

   if (ptx_nir_insn_names_space(insn, PTX_NIR_PARAM))
      return s.kind == PTX_KIND_NONE || s.kind == PTX_KIND_PARAM
                ? ptx_nir_kv(PTX_KIND_PARAM, NULL) : ptx_nir_kv(PTX_KIND_MIXED, NULL);
   if (s.kind == PTX_KIND_TABLE)
      return ptx_nir_insn_names_space(insn, PTX_NIR_GLOBAL) ||
             ptx_nir_insn_names_space(insn, PTX_NIR_CONST)
                ? s : ptx_nir_kv(PTX_KIND_MIXED, NULL);
   if (s.kind == PTX_KIND_PARAM)
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   return s;
}

/* The kind an instruction gives the registers it writes; UNSET when it waits for a source. */
struct ptx_nir_kval
ptx_nir_def_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_NONE, NULL);
   unsigned i;

   if (ptx_nir_is_op(insn, "mov") || ptx_nir_is_op(insn, "cvta"))
      return insn->noperands >= 2 ? copy_kval(ks, insn) : r;
   if (ptx_nir_is_op(insn, "add") || ptx_nir_is_op(insn, "sub"))
      return add_kval(ks, insn);
   if (ptx_nir_is_op(insn, "selp") || ptx_nir_is_op(insn, "min") || ptx_nir_is_op(insn, "max"))
      return select_kval(ks, insn);
   if (ptx_nir_is_op(insn, "ld"))
      return insn->noperands >= 2 ? load_kval(ks, insn) : r;
   if (ptx_nir_is_op(insn, "atom") || ptx_nir_is_op(insn, "ldmatrix") || ptx_nir_is_op(insn, "setp"))
      return r; /* what memory holds, or a truth value: data */

   /* every other instruction: an input that is an address of constant data makes the result MIXED */
   for (i = 1; i < insn->noperands; i++) {
      struct ptx_nir_kval s = ptx_nir_operand_kval(ks->ctx, &insn->operands[i]);

      if (s.kind == PTX_KIND_UNSET)
         return s;
      if (ptx_nir_kind_is_constdata(s.kind))
         r = ptx_nir_kv(PTX_KIND_MIXED, NULL);
   }
   return r;
}

/* Record a store in the slot it names; true when the slot changed. */
bool
ptx_nir_store_slot(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   const struct ptx_operand *a = &insn->operands[0], *v = &insn->operands[1];
   const struct ptx_nir_symbol *obj;
   struct ptx_nir_kval val, j;
   struct ptx_nir_slot *s;
   int64_t off;
   unsigned bytes = element_bytes(ks->ctx, insn), i, n;
   bool changed = false;

   if (insn->noperands < 2)
      return false;
   n = v->kind == PTX_OPERAND_VECTOR ? v->nelems : 1;

   for (i = 0; i < n; i++) {
      val = ptx_nir_operand_kval(ks->ctx, v->kind == PTX_OPERAND_VECTOR ? &v->elems[i] : v);
      if (val.kind == PTX_KIND_UNSET)
         continue;
      /* a pointer to a local object stored is an escape (constmark.c): it is data here */
      if (val.kind == PTX_KIND_LOCAL || val.kind == PTX_KIND_LOCALX)
         val = ptx_nir_kv(PTX_KIND_NONE, NULL);

      if (!ptx_nir_direct_slot(ks->ctx, a, &off, &obj)) {
         continue;
      }
      s = slot_find(ks, obj, off + (int64_t)i * bytes, bytes, true);
      j = ptx_nir_kjoin(s->value, val);
      if (j.kind != s->value.kind || j.obj != s->value.obj) {
         s->value = j;
         changed = true;
      }
      if (ptx_nir_kind_is_constdata(j.kind))
         ptx_nir_note_flag(ks, &ks->kinded_slot);
   }
   return changed;
}

