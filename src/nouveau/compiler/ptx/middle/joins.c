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
 */

#include <assert.h>

#include "ptx_nir_private.h"

/* The state of a label: the state of the registers the jumps to it recorded, and its own. */
struct label_state {
   struct hash_table *jumps;  /* register to its state on all the jumps */
   struct hash_table *header; /* the states at the label, once it is written */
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
   if (reg->space_conflict)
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

/* A jump to a label written already: no register changes or loses the space it had there. */
static bool
check_jump_back(struct ptx_nir_ctx *ctx, const struct label_state *st,
                const char *label, unsigned line)
{
   hash_table_foreach(ctx->regs, e) {
      const struct ptx_nir_reg *reg = e->data;
      struct hash_entry *had = _mesa_hash_table_search(st->header, reg);
      uintptr_t now = way_state(reg);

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

   if (st->placed)
      return check_jump_back(ctx, st, label, line);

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

void
ptx_nir_enter_label(struct ptx_nir_ctx *ctx, const char *label, bool falls_in)
{
   struct label_state *st = label_state_of(ctx, label);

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

   st->placed = true;
   hash_table_foreach(ctx->regs, e) {
      const struct ptx_nir_reg *reg = e->data;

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
