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

/*
 * The key of the slot that holds what was stored, with an access of one width,
 * through a derived address into an object (or any: NULL).  A store of another
 * width (the half of a stored address) is outside the claim.
 */
enum { WILD_OFFSET = -1 };

/* What a store through an address inside a frame (not a slot named directly) may have put in the object. */
static struct ptx_nir_kval
wild_value(struct ptx_nir_kstate *ks, const struct ptx_nir_symbol *obj, unsigned bytes)
{
   struct ptx_nir_slot *w = slot_find(ks, obj, WILD_OFFSET, bytes, false);
   struct ptx_nir_slot *any = obj ? slot_find(ks, NULL, WILD_OFFSET, bytes, false) : NULL;
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_UNSET, NULL);

   if (w)
      r = ptx_nir_kjoin(r, w->value);
   if (any)
      r = ptx_nir_kjoin(r, any->value);
   return r;
}

/*
 * What a load through an address inside a frame gives: what any slot of the
 * object (or of any object) of the width of the access holds.  Reading part of
 * a stored address with an access of another width is outside the claim.
 */
static struct ptx_nir_kval
frame_load(struct ptx_nir_kstate *ks, const struct ptx_nir_symbol *obj, unsigned bytes)
{
   struct ptx_nir_kval r = wild_value(ks, obj, bytes);
   unsigned i;

   for (i = 0; i < ks->nslots; i++) {
      if ((!obj || ks->slots[i].obj == obj) && ks->slots[i].offset != WILD_OFFSET &&
          ks->slots[i].bytes == bytes)
         r = ptx_nir_kjoin(r, ks->slots[i].value);
   }
   if (!obj) {
      /* wild slots of every object */
      for (i = 0; i < ks->nslots; i++) {
         if (ks->slots[i].offset == WILD_OFFSET && ks->slots[i].bytes == bytes)
            r = ptx_nir_kjoin(r, ks->slots[i].value);
      }
   }
   return r.kind == PTX_KIND_UNSET ? ptx_nir_kv(PTX_KIND_NONE, NULL) : r;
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
   r = ptx_nir_kjoin(r, wild_value(ks, obj, bytes));
   /* nothing stored (yet): the analysis waits for a store until its last pass, then it is data */
   if (r.kind == PTX_KIND_UNSET && ks->empty_is_data)
      return ptx_nir_kv(PTX_KIND_NONE, NULL);
   return r;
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

/* What a load gives: data, but any address may have been stored in memory once one was. */
static struct ptx_nir_kval
memory_kval(const struct ptx_nir_kstate *ks)
{
   return ptx_nir_kv(ks->mem_escape ? PTX_KIND_UNKNOWN : PTX_KIND_NONE, NULL);
}

/*
 * What element i of the vector a load writes gets: its own slot when the load
 * names one directly, else what the load gives all of them.
 */
struct ptx_nir_kval
ptx_nir_load_elem_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn, unsigned i)
{
   const struct ptx_operand *a = &insn->operands[1];
   const struct ptx_nir_symbol *obj;
   unsigned bytes = element_bytes(ks->ctx, insn);
   int64_t off;

   if (!ks->mem_escape && ptx_nir_direct_slot(ks->ctx, a, &off, &obj) &&
       a->base && ptx_nir_operand_kval(ks->ctx, a->base).kind == PTX_KIND_LOCAL)
      return slot_load(ks, obj, off + (int64_t)i * bytes, bytes);
   return ptx_nir_def_kval(ks, insn);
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
   if (b.kind == PTX_KIND_UNSET)
      return b;
   /* an address that is refused as one (MIXED, UNKNOWN) is believed only where the instruction names shared or local */
   if (b.kind == PTX_KIND_MIXED || b.kind == PTX_KIND_UNKNOWN)
      return memory_kval(ks);
   if (b.kind == PTX_KIND_TABLE || b.kind == PTX_KIND_PARAM)
      return ptx_nir_kv(PTX_KIND_NONE, NULL); /* a table and a parameter hold data */

   /* once an address was stored through a pointer, a slot named directly may have been written too */
   if (!ks->mem_escape && ptx_nir_direct_slot(ks->ctx, a, &off, &obj))
      return vector_slot_load(ks, insn, obj, off);

   if (named == PTX_NIR_GLOBAL || named == PTX_NIR_SHARED ||
       named == PTX_NIR_CONST || named == PTX_NIR_PARAM)
      return memory_kval(ks);

   /* an address inside a frame: what any slot of the object holds */
   if (b.kind == PTX_KIND_LOCAL || b.kind == PTX_KIND_LOCALX)
      return ks->mem_escape ? ptx_nir_kv(PTX_KIND_UNKNOWN, NULL) : frame_load(ks, b.obj, element_bytes(ks->ctx, insn));

   /* memory the builder does not follow: any address that was stored there (nothing, unless mem_escape) */
   return memory_kval(ks);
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

/* The address of a table, a parameter, a shared or a local object (or inside one). */
static bool
is_address_kind(enum ptx_nir_kind kind)
{
   return kind == PTX_KIND_TABLE || kind == PTX_KIND_PARAM || kind == PTX_KIND_SHARED ||
          kind == PTX_KIND_LOCAL || kind == PTX_KIND_LOCALX;
}

static bool
same_space_kind(enum ptx_nir_kind a, enum ptx_nir_kind b)
{
   bool al = a == PTX_KIND_LOCAL || a == PTX_KIND_LOCALX;
   bool bl = b == PTX_KIND_LOCAL || b == PTX_KIND_LOCALX;

   return a == b || (al && bl);
}

/* A sum with a value that is MIXED or UNKNOWN: MIXED with an address, else the weaker of the two. */
static struct ptx_nir_kval
lost_sum(struct ptx_nir_kval a, struct ptx_nir_kval b)
{
   if (a.kind == PTX_KIND_MIXED || b.kind == PTX_KIND_MIXED ||
       is_address_kind(a.kind) || is_address_kind(b.kind))
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   return ptx_nir_kv(PTX_KIND_UNKNOWN, NULL);
}

/*
 * add and sub, by the number of addresses a value holds.  A kinded value holds
 * one address and a rest that holds none (every instruction that is not on the
 * carry list gives MIXED, so a plain value holds none): an address plus or
 * minus a plain value keeps the kind, a plain value plus an address too.  The
 * difference of two addresses of one space holds none (1 - 1) and is a number;
 * so a rebase, A - (A - in), is `in`, a plain pointer.  A plain value minus an
 * address (-1), the sum of two addresses (2) and the difference of addresses of
 * two spaces are not an address of anything: MIXED.  A value loaded after an
 * address was stored (UNKNOWN) may hold any: with an address it is MIXED, with
 * data it is UNKNOWN.
 */
static struct ptx_nir_kval
add_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   struct ptx_nir_kval a, b, addr;
   bool sub = ptx_nir_is_op(insn, "sub");

   if (insn->noperands < 3)
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   a = ptx_nir_operand_kval(ks->ctx, &insn->operands[1]);
   b = ptx_nir_operand_kval(ks->ctx, &insn->operands[2]);
   if (a.kind == PTX_KIND_UNSET || b.kind == PTX_KIND_UNSET)
      return ptx_nir_kv(PTX_KIND_UNSET, NULL);
   if (a.kind == PTX_KIND_MIXED || b.kind == PTX_KIND_MIXED ||
       a.kind == PTX_KIND_UNKNOWN || b.kind == PTX_KIND_UNKNOWN)
      return lost_sum(a, b);
   if (sub && is_address_kind(a.kind) && is_address_kind(b.kind) &&
       same_space_kind(a.kind, b.kind))
      return ptx_nir_kv(PTX_KIND_NONE, NULL);
   if (is_address_kind(b.kind) && (sub || is_address_kind(a.kind)))
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);

   addr = is_address_kind(a.kind) ? a : b;
   if (!is_address_kind(addr.kind))
      return ptx_nir_kv(PTX_KIND_NONE, NULL);
   /* an address inside a local object: no longer the start of the object (constmark.c, direct_slot) */
   if (addr.kind == PTX_KIND_LOCAL || addr.kind == PTX_KIND_LOCALX)
      return ptx_nir_kv(PTX_KIND_LOCALX, addr.obj);
   return addr;
}

/* A value split into elements or put together from them: the kind is kept as data, or as a local address. */
static struct ptx_nir_kval
vector_kval(struct ptx_nir_kval s)
{
   if (is_address_kind(s.kind) || ptx_nir_kind_is_constdata(s.kind))
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   if (s.kind == PTX_KIND_UNKNOWN)
      return s;
   return ptx_nir_kv(PTX_KIND_NONE, NULL);
}

/*
 * cvta: the program says where an address points.  A cvta to or from the
 * param, shared or local space gives that kind to a none value (a kernel
 * argument, an offset) and keeps it on a value that has it; a table address
 * converted to global or const stays a table address; any other conversion of
 * an address is not followed.
 */
static struct ptx_nir_kval
cvta_kval(const struct ptx_insn *insn, struct ptx_nir_kval s)
{
   static const struct { enum ptx_nir_space space; enum ptx_nir_kind kind; } named[] = {
      { PTX_NIR_PARAM, PTX_KIND_PARAM }, { PTX_NIR_SHARED, PTX_KIND_SHARED },
      { PTX_NIR_LOCAL, PTX_KIND_LOCAL },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(named); i++) {
      if (!ptx_nir_insn_names_space(insn, named[i].space))
         continue;
      if (s.kind == PTX_KIND_NONE)
         return ptx_nir_kv(named[i].kind, NULL);
      if (s.kind == named[i].kind ||
          (named[i].kind == PTX_KIND_LOCAL && s.kind == PTX_KIND_LOCALX))
         return s;
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   }
   if (s.kind == PTX_KIND_TABLE)
      return ptx_nir_insn_names_space(insn, PTX_NIR_GLOBAL) ||
             ptx_nir_insn_names_space(insn, PTX_NIR_CONST)
                ? s : ptx_nir_kv(PTX_KIND_MIXED, NULL);
   if (s.kind == PTX_KIND_PARAM || s.kind == PTX_KIND_SHARED)
      return ptx_nir_kv(PTX_KIND_MIXED, NULL);
   return s;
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

   return cvta_kval(insn, s);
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
   if (ptx_nir_is_op(insn, "setp"))
      return r; /* a truth value */
   if (ptx_nir_is_op(insn, "atom") || ptx_nir_is_op(insn, "ldmatrix"))
      return memory_kval(ks); /* what memory holds */

   /* every other instruction: an input that is an address of constant data makes the result MIXED */
   for (i = 1; i < insn->noperands; i++) {
      struct ptx_nir_kval s = ptx_nir_operand_kval(ks->ctx, &insn->operands[i]);

      if (s.kind == PTX_KIND_UNSET)
         return s;
      if (is_address_kind(s.kind) || ptx_nir_kind_is_constdata(s.kind))
         r = ptx_nir_kv(PTX_KIND_MIXED, NULL);
      else if (s.kind == PTX_KIND_UNKNOWN && r.kind != PTX_KIND_MIXED)
         r = ptx_nir_kv(PTX_KIND_UNKNOWN, NULL);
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
      /* a pointer to a local object stored is still a pointer into it, but no longer the start of the object */
      if (val.kind == PTX_KIND_LOCAL)
         val = ptx_nir_kv(PTX_KIND_LOCALX, val.obj);

      if (!ptx_nir_direct_slot(ks->ctx, a, &off, &obj)) {
         struct ptx_nir_kval base = a->base ? ptx_nir_operand_kval(ks->ctx, a->base)
                                            : ptx_nir_kv(PTX_KIND_NONE, NULL);

         if (base.kind == PTX_KIND_LOCAL || base.kind == PTX_KIND_LOCALX) {
            /* an address inside a frame: it may be any slot of the object, now or later */
            s = slot_find(ks, base.obj, WILD_OFFSET, bytes, true);
            j = ptx_nir_kjoin(s->value, val);
            if (j.kind != s->value.kind || j.obj != s->value.obj) {
               s->value = j;
               changed = true;
            }
         } else if (is_address_kind(val.kind) || val.kind == PTX_KIND_MIXED) {
            ptx_nir_note_flag(ks, &ks->mem_escape);
         }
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

