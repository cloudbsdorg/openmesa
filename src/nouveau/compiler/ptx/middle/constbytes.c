/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constbytes.c: the NIR builder of libnvptx (CloudBSD fork): the bytes
 * of a frame (constslot.c), what an access may have done to them, and what a
 * load of them may read.
 *
 * The rules of the frame memory.  They are the whole of it: what is below is
 * them, nothing beside.
 *
 * a. A frame has exact slots (offset, width, value) and two marks: something
 *    was stored at an unknown offset; an address, a MIXED or an UNKNOWN value
 *    was stored at an unknown offset.
 * b. An exact load gives the slot's value only if no other slot overlaps it,
 *    neither mark is set in a way that could touch it, and the slot was
 *    written with exactly this offset and width.  If a slot it overlaps may
 *    hold an address, or the second mark is set: MIXED.  Else plain data.
 * c. A load at an unknown offset: MIXED if the frame may hold an address
 *    anywhere, else plain data.
 * d. A store at an unknown offset turns every slot that may hold an address
 *    into MIXED.
 * e. A store through a lost address counts as d for every frame, and sets
 *    mem_escape when the value may hold an address.
 * f. Every function that changes a value says so in its result; there is one
 *    place that writes a slot.
 *
 * Two cases of the oracle belong to the rules above.  A store through a lost
 * address (the oracle writes it "@!") is rule e.  And an address is eight
 * bytes wide: a load that reads fewer of them reads a part of an address, and
 * a part of an address is no address: MIXED.  That is the one rule the six
 * above do not say, and the oracle needs it: it is rule (b) with "the slot's
 * value" read as "the value of the whole address".
 */

#include "ptx_nir_private.h"

/* Does the kind hold the address of an object, or may it hold one? */
bool
ptx_nir_kind_may_hold_address(enum ptx_nir_kind kind)
{
   return kind == PTX_KIND_TABLE || kind == PTX_KIND_PARAM ||
          kind == PTX_KIND_SHARED || kind == PTX_KIND_LOCAL ||
          kind == PTX_KIND_LOCALX || kind == PTX_KIND_MIXED ||
          kind == PTX_KIND_UNKNOWN;
}

/* Does the value hold the address of an object, or may it hold one? */
static bool
may_hold_address(const struct ptx_nir_kval *v)
{
   return ptx_nir_kind_may_hold_address(v->kind);
}

/* Does any slot of the unit hold an address? */
bool
ptx_nir_unit_holds_address(const struct ptx_nir_kstate *ks)
{
   unsigned i;

   for (i = 0; i < ks->nslots; i++)
      if (may_hold_address(&ks->slots[i].value))
         return true;
   return false;
}

/*
 * Rule d: a store at an unknown offset of a frame.  The offset is not known,
 * so the store may have touched any slot of the frame, whatever the width of
 * that slot: every slot that may hold an address becomes MIXED.  The marks of
 * the frame are set by the store itself (constslot.c): the wildcard slot of
 * the frame (the slot whose offset is not known) holds what was stored at an
 * unknown offset of the frame.
 */
bool
ptx_nir_note_unknown_store(struct ptx_nir_kstate *ks, const struct ptx_nir_symbol *obj)
{
   bool changed = false;
   unsigned i;

   for (i = 0; i < ks->nslots; i++) {
      const struct ptx_nir_slot *s = &ks->slots[i];

      if (s->offset == WILD_OFFSET || s->obj != obj ||
          !may_hold_address(&s->value) || s->value.kind == PTX_KIND_MIXED)
         continue;
      changed |= ptx_nir_slot_write(ks, s->obj, s->offset, s->bytes,
                                    ptx_nir_kv(PTX_KIND_MIXED, NULL));
   }
   return changed;
}

/*
 * Rule e: a store through a lost address.  The analysis does not know where
 * the value went: it may have gone to any frame, at any offset.  The store
 * counts as rule d for every frame: every slot that may hold an address
 * becomes MIXED, and the marks of every frame are set.  mem_escape is set
 * when the value may hold an address.
 */
bool
ptx_nir_note_lost_store(struct ptx_nir_kstate *ks, struct ptx_nir_kval val)
{
   bool changed;
   unsigned i;

   /* the mark of every frame: the wildcard slot of no frame holds what was
    * stored through a lost address */
   changed = ptx_nir_slot_write(ks, NULL, WILD_OFFSET, ADDR_BYTES, val);
   /* mem_escape when the value may hold an address */
   if (may_hold_address(&val))
      changed |= ptx_nir_note_flag(ks, &ks->mem_escape);
   /* rule d for every frame: every slot that may hold an address becomes MIXED */
   for (i = 0; i < ks->nslots; i++) {
      const struct ptx_nir_slot *s = &ks->slots[i];

      if (s->offset == WILD_OFFSET || !may_hold_address(&s->value) ||
          s->value.kind == PTX_KIND_MIXED)
         continue;
      changed |= ptx_nir_slot_write(ks, s->obj, s->offset, s->bytes,
                                    ptx_nir_kv(PTX_KIND_MIXED, NULL));
   }
   return changed;
}
