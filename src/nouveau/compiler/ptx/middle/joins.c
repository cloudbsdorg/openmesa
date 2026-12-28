/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/joins.c: the NIR builder of libnvptx (CloudBSD fork): the state
 * space of an address at the joins of the control flow.
 *
 * A generic access takes the space of the address from what the builder knows
 * of the register that holds it (operand.c).  What it knows follows the code
 * in order, so at a label it has to be made true of every way into the label:
 * a jump records the space of every register (or that it has none known),
 * and the label takes the space every way agrees on.  A register that two ways
 * give two different spaces, or on one of which it has no known space (a value
 * loaded from memory may be a pointer of any space), has no space at the label
 * and an access through it is refused.  A jump back to a label already written
 * cannot change what the code after the label took for true, so a register
 * whose space it changes or loses is refused at the jump.  A label that no
 * jump reaches before it (only jumps back to it, after a ret or a bra) keeps
 * the state it was written with, which the jumps back must then keep.
 *
 * Only a register that is live at the label (live.c: some way from the label
 * reads it before it is surely written) keeps a state there.  A register that
 * is not live is forgotten: an access through it before a write is refused,
 * so a liveness that is wrong gives a refusal, never a wrong space.
 */

#include <assert.h>

#include "ptx_nir_private.h"

/* The state of a label: the state of the registers the jumps to it recorded, and its own. */
struct label_state {
   struct hash_table *jumps;  /* register to its state on all the jumps */
   struct hash_table *header; /* the states at the label, once it is written */
   struct ptx_nir_spill_set jump_spills;   /* the spilled spaces on the jumps */
   struct ptx_nir_spill_set header_spills; /* and at the label, once written */
   bool placed;
};

/*
 * The state of a register on a way: the number of its space from 1, the
 * number of "no known space" (PTX_NIR_NSPACES + 1), or that the ways it came
 * from disagree.
 */
#define WAY_DISAGREE ((uintptr_t)UINTPTR_MAX)
#define WAY_UNKNOWN ((uintptr_t)PTX_NIR_NSPACES + 1)

static_assert(PTX_NIR_NSPACES + 1 < UINTPTR_MAX, "a space number must not be "
              "the state of a disagreement");

static uintptr_t
way_state(const struct ptx_nir_reg *reg)
{
   /* A forgotten register (live.c) gives no space to a label it flows into, even when the liveness missed it. */
   if (reg->space_conflict || reg->forgotten)
      return WAY_DISAGREE;

   return (uintptr_t)reg->space + 1;
}

static bool
way_is_space(uintptr_t state)
{
   return state != WAY_DISAGREE && state != WAY_UNKNOWN;
}

static const char *
way_space_name(uintptr_t state)
{
   return ptx_nir_space_names[state - 1];
}

/* What two ways give together: what they agree on, or the disagreement. */
static uintptr_t
way_merge(uintptr_t a, uintptr_t b)
{
   return a == b ? a : WAY_DISAGREE;
}

static struct label_state *
label_state_of(struct ptx_nir_ctx *ctx, const char *name)
{
   struct label_state *st = ptx_nir_hash_find(ctx->label_spaces, name);

   if (!st) {
      st = rzalloc(ctx->mem_ctx, struct label_state);
      st->jumps = _mesa_pointer_hash_table_create(ctx->mem_ctx);
      st->header = _mesa_pointer_hash_table_create(ctx->mem_ctx);
      _mesa_hash_table_insert(ctx->label_spaces, name, st);
   }

   return st;
}

/*
 * The map of the spaces of the values kept in memory (a slot of the stack,
 * the .param object of a call) is joined as the registers are: a slot on
 * which every way agrees on a space keeps it; a slot that two ways give two
 * spaces, or a space and none, holds a conflict, and a pointer loaded from it
 * has no space (mem.c).  A slot that no way knows is not kept.
 */
enum spill_state { SPILL_UNKNOWN, SPILL_KNOWN, SPILL_CONFLICT };

static enum spill_state
spill_state_of(const struct ptx_nir_spill *e)
{
   if (!e)
      return SPILL_UNKNOWN;
   if (e->conflict)
      return SPILL_CONFLICT;

   return e->space == PTX_NIR_NSPACES ? SPILL_UNKNOWN : SPILL_KNOWN;
}

static const struct ptx_nir_spill *
spill_find(const struct ptx_nir_spill *v, unsigned n,
           const struct ptx_nir_spill *key)
{
   unsigned i;

   for (i = 0; i < n; i++) {
      if (v[i].base == key->base && v[i].offset == key->offset &&
          v[i].bytes == key->bytes)
         return &v[i];
   }

   return NULL;
}

/* What two ways give one slot: the entry, or nothing when no way knows it. */
static bool
spill_combine(const struct ptx_nir_spill *key, const struct ptx_nir_spill *a,
              const struct ptx_nir_spill *b, struct ptx_nir_spill *out)
{
   enum spill_state sa = spill_state_of(a), sb = spill_state_of(b);

   *out = *key;
   out->conflict = false;
   out->space = PTX_NIR_NSPACES;
   if (sa == SPILL_UNKNOWN && sb == SPILL_UNKNOWN)
      return false;
   if (sa == SPILL_KNOWN && sb == SPILL_KNOWN && a->space == b->space) {
      out->space = a->space;
      return true;
   }
   out->conflict = true;
   return true;
}

static void
spills_copy(struct ptx_nir_ctx *ctx, struct ptx_nir_spill_set *to,
            const struct ptx_nir_spill *v, unsigned n)
{
   to->v = ralloc_array(ctx->mem_ctx, struct ptx_nir_spill, n ? n : 1);
   if (n)
      memcpy(to->v, v, n * sizeof(*v));
   to->n = n;
   to->set = true;
}

/* The join of two maps, into a new array under mem_ctx. */
static unsigned
spills_merge(struct ptx_nir_ctx *ctx, const struct ptx_nir_spill *a,
             unsigned na, const struct ptx_nir_spill *b, unsigned nb,
             struct ptx_nir_spill **out)
{
   struct ptx_nir_spill *r = ralloc_array(ctx->mem_ctx, struct ptx_nir_spill,
                                          na + nb + 1);
   unsigned i, n = 0;

   for (i = 0; i < na; i++) {
      if (spill_combine(&a[i], &a[i], spill_find(b, nb, &a[i]), &r[n]))
         n++;
   }
   for (i = 0; i < nb; i++) {
      if (!spill_find(a, na, &b[i]) && spill_combine(&b[i], NULL, &b[i], &r[n]))
         n++;
   }
   *out = r;
   return n;
}

void
ptx_nir_spills_save(struct ptx_nir_ctx *ctx, struct ptx_nir_spill_set *out)
{
   spills_copy(ctx, out, ctx->spills, ctx->nspills);
}

void
ptx_nir_spills_join(struct ptx_nir_ctx *ctx, struct ptx_nir_spill_set *into)
{
   struct ptx_nir_spill *r;
   unsigned n;

   if (!into->set) {
      ptx_nir_spills_save(ctx, into);
      return;
   }

   n = spills_merge(ctx, into->v, into->n, ctx->spills, ctx->nspills, &r);
   ralloc_free(into->v);
   into->v = r;
   into->n = n;
}

void
ptx_nir_spills_free(struct ptx_nir_spill_set *set)
{
   ralloc_free(set->v);
   *set = (struct ptx_nir_spill_set){ 0 };
}

void
ptx_nir_spills_restore(struct ptx_nir_ctx *ctx,
                       const struct ptx_nir_spill_set *from)
{
   ctx->spills = reralloc(ctx->mem_ctx, ctx->spills, struct ptx_nir_spill,
                          from->n + 1);
   if (from->n)
      memcpy(ctx->spills, from->v, from->n * sizeof(*from->v));
   ctx->nspills = from->n;
}

bool
ptx_nir_spill_conflicts(struct ptx_nir_ctx *ctx, const void *base,
                        uint64_t offset, unsigned bytes)
{
   const struct ptx_nir_spill key = { .base = base, .offset = offset,
                                      .bytes = bytes };
   const struct ptx_nir_spill *e = base ? spill_find(ctx->spills, ctx->nspills,
                                                     &key) : NULL;

   return e && e->conflict;
}

/* What a slot holds, for the message of a jump back. */
static const char *
spill_describe(const struct ptx_nir_spill *e)
{
   switch (spill_state_of(e)) {
   case SPILL_KNOWN:
      return ptx_nir_space_names[e->space];
   case SPILL_CONFLICT:
      return "two spaces on the ways to it";
   case SPILL_UNKNOWN:
      break;
   }

   return "no known space";
}

/* The slots the code after a label took for a space keep it at a jump back. */
static bool
check_spills_back(struct ptx_nir_ctx *ctx, const struct label_state *st,
                  const char *label, unsigned line)
{
   unsigned i;

   for (i = 0; i < st->header_spills.n; i++) {
      const struct ptx_nir_spill *h = &st->header_spills.v[i];
      const struct ptx_nir_spill *now;

      if (spill_state_of(h) != SPILL_KNOWN)
         continue;
      now = spill_find(ctx->spills, ctx->nspills, h);
      if (spill_state_of(now) == SPILL_KNOWN && now->space == h->space)
         continue;

      ptx_nir_fail(ctx, line, "a pointer kept in memory names the %s space at "
                              "the label %s and %s at the jump back to it: an "
                              "access through it cannot name both; keep one "
                              "space in the slot in the loop",
                   ptx_nir_space_names[h->space], label, spill_describe(now));
      return false;
   }

   return true;
}

/* A jump to a label written already: no register changes or loses the space it had there. */
static bool
check_jump_back(struct ptx_nir_ctx *ctx, const struct label_state *st,
                const char *label, unsigned line)
{
   hash_table_foreach(ctx->regs, e) {
      const struct ptx_nir_reg *reg = e->data;
      struct hash_entry *had = _mesa_hash_table_search(st->header, reg);
      uintptr_t now = way_state(reg);

      /* a register that is never an address has no space to keep (addruse.c) */
      if (!reg->address_used)
         continue;
      if (!had || !way_is_space((uintptr_t)had->data) ||
          now == (uintptr_t)had->data)
         continue;

      if (way_is_space(now)) {
         ptx_nir_fail(ctx, line, "the register %s names the %s space at the "
                               "label %s and the %s space at the jump back to "
                               "it: an access through it cannot name both; "
                               "keep one space in the register in the loop",
                      e->key, way_space_name((uintptr_t)had->data), label,
                      way_space_name(now));
      } else if (now == WAY_DISAGREE) {
         ptx_nir_fail(ctx, line, "the register %s names the %s space at the "
                               "label %s and has two spaces on the ways to "
                               "the jump back to it (a write under a guard "
                               "or two ways that disagree): keep one space in "
                               "the register in the loop", e->key,
                      way_space_name((uintptr_t)had->data), label);
      } else {
         ptx_nir_fail(ctx, line, "the register %s names the %s space at the "
                               "label %s and no known space at the jump back "
                               "to it (it was written with a value of unknown "
                               "space): keep one space in the register in the "
                               "loop, or write .global, .shared or .local on "
                               "the access", e->key,
                      way_space_name((uintptr_t)had->data), label);
      }
      return false;
   }

   return true;
}

bool
ptx_nir_note_jump(struct ptx_nir_ctx *ctx, const char *label, unsigned line)
{
   struct label_state *st = label_state_of(ctx, label);

   if (st->placed) {
      return check_jump_back(ctx, st, label, line) &&
             check_spills_back(ctx, st, label, line);
   }

   ptx_nir_spills_join(ctx, &st->jump_spills);

   hash_table_foreach(ctx->regs, e) {
      const struct ptx_nir_reg *reg = e->data;
      struct hash_entry *had = _mesa_hash_table_search(st->jumps, reg);

      if (!had)
         _mesa_hash_table_insert(st->jumps, reg, (void *)way_state(reg));
      else
         had->data = (void *)way_merge((uintptr_t)had->data, way_state(reg));
   }

   return true;
}

/*
 * What a register keeps at a label: when it is live there, the state the ways
 * into the label gave it (a label with no way in yet keeps the state of the
 * code above it, which the jumps back check); when it is not live, nothing is
 * known of it.  The builder takes "no known space" for a plain pointer, so a
 * forgotten register is marked, and the instruction that reads it before a
 * write is refused (ptx_nir_lower_insn): a read the liveness missed gives a
 * refusal and never a wrong space.  The state it had is put aside for a label
 * with no way in that it is live at again.
 */
static void
settle_register(struct ptx_nir_ctx *ctx, const char *label,
                struct ptx_nir_reg *reg, bool ways)
{
   if (ptx_nir_live_at(ctx, label, reg)) {
      if (!ways && reg->forgotten) {
         reg->space = reg->carry_space;
         reg->space_conflict = reg->carry_conflict;
      }
      reg->forgotten = false;
      return;
   }

   if (!reg->forgotten) {
      reg->carry_space = reg->space;
      reg->carry_conflict = reg->space_conflict;
      reg->forgotten = true;
   }
   reg->space = PTX_NIR_NSPACES;
   reg->space_conflict = false;
}

void
ptx_nir_enter_label(struct ptx_nir_ctx *ctx, const char *label, bool falls_in)
{
   struct label_state *st = label_state_of(ctx, label);
   bool ways = falls_in || _mesa_hash_table_num_entries(st->jumps) > 0;

   ptx_nir_split_forget(ctx);

   /*
    * Without a way in from the code above, what it knew is not true here:
    * the jumps that went to the label are the ways in.  A label that only a
    * jump back reaches (after a ret or a bra, with no jump to it yet) has
    * nothing else to take its state from: it keeps the state it was written
    * with, and every jump back is checked against it (check_jump_back).
    */
   if (!falls_in && _mesa_hash_table_num_entries(st->jumps) > 0) {
      hash_table_foreach(ctx->regs, e) {
         struct ptx_nir_reg *reg = e->data;

         reg->space = PTX_NIR_NSPACES;
         reg->space_conflict = false;
      }
   }

   hash_table_foreach(st->jumps, e) {
      struct ptx_nir_reg *reg = (struct ptx_nir_reg *)e->key;
      uintptr_t state = (uintptr_t)e->data;

      if (falls_in)
         state = way_merge(state, way_state(reg));
      reg->space_conflict = state == WAY_DISAGREE;
      reg->space = way_is_space(state) ? (enum ptx_nir_space)(state - 1)
                                       : PTX_NIR_NSPACES;
   }

   /* The slots: the ways that jumped here, and the way that falls in. */
   if (st->jump_spills.set) {
      if (falls_in)
         ptx_nir_spills_join(ctx, &st->jump_spills);
      ptx_nir_spills_restore(ctx, &st->jump_spills);
   }
   ptx_nir_spills_free(&st->header_spills);
   ptx_nir_spills_save(ctx, &st->header_spills);

   st->placed = true;
   hash_table_foreach(ctx->regs, e) {
      struct ptx_nir_reg *reg = e->data;

      settle_register(ctx, label, reg, ways);
      _mesa_hash_table_insert(st->header, reg, (void *)way_state(reg));
   }
}

/* Does the operand name a register whose space is in conflict at this point? */
bool
ptx_nir_operand_conflicts(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   const struct ptx_nir_reg *reg;

   if (!op || op->kind != PTX_OPERAND_REG)
      return false;
   reg = ptx_nir_find_reg(ctx, op->name);

   return reg && reg->space_conflict;
}

/* A register that holds a copy of an address in conflict is in conflict. */
void
ptx_nir_set_reg_conflict(struct ptx_nir_ctx *ctx, const char *name)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, name);

   if (reg) {
      reg->space = PTX_NIR_NSPACES;
      reg->space_conflict = true;
   }
}
