/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/match.c: the NIR builder of libnvptx (CloudBSD fork): match.sync.
 *
 * PTX ISA, match.sync: every thread of the member mask gives a value.
 *
 *   match.any.sync.type d, a, membermask   d is the mask of the threads of the
 *                                          member mask whose value is a's
 *   match.all.sync.type d|p, a, membermask p is true when every thread of the
 *                                          member mask gave the same value, and
 *                                          then d is the member mask, else 0
 *
 * NAK's match_any_nv is the mask of the active threads that hold the same
 * value (MATCH.ANY).  As for the other .sync instructions of this builder the
 * threads that run the instruction are the ones the member mask names, so the
 * mask is intersected with it, and match.all is the test that the match of
 * the thread is every thread of the mask.
 */

#include "ptx_nir_insns.h"

/* The type of a match: .b32 or .b64. */
static bool
match_type(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           struct ptx_nir_ty *ty, bool *all)
{
   bool any = false, sync = false, have_ty = false;
   unsigned i;

   *all = false;
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "any")) {
         any = true;
      } else if (!strcmp(m, "all")) {
         *all = true;
      } else if (!strcmp(m, "sync")) {
         sync = true;
      } else if (ptx_nir_ty_of_modifier(m, ty)) {
         have_ty = true;
      } else {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction "
                               "match is not supported", m);
         return false;
      }
   }

   if (!sync || any == *all) {
      ptx_nir_fail(ctx, insn->line, "the instruction match needs .sync and one "
                            "of .any and .all");
      return false;
   }
   if (!have_ty || (ty->type != PTX_TYPE_B32 && ty->type != PTX_TYPE_B64)) {
      ptx_nir_fail(ctx, insn->line, "the instruction match takes the type .b32 "
                            "or .b64");
      return false;
   }

   return true;
}

bool
ptx_nir_lower_match(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const struct ptx_nir_ty b32 = { 32, false, false, PTX_TYPE_B32 };
   nir_builder *b = &ctx->b;
   struct ptx_nir_ty ty;
   nir_def *value, *membermask, *mine, *active, *all_same, *d;
   bool all;

   if (!ptx_nir_require_isa_form(ctx, insn->line, PTX_NIR_ISA_FORM_MATCH_SYNC))
      return false;
   if (!match_type(ctx, insn, &ty, &all) ||
       !ptx_nir_check_form(ctx, insn, 3, true))
      return false;

   if (!ptx_nir_check_pair(ctx, insn))
      return false;
   if (!all && insn->operands[0].name2) {
      ptx_nir_fail(ctx, insn->line, "match.any.sync has one destination, not "
                            "the pair %s|%s", insn->operands[0].name,
                   insn->operands[0].name2);
      return false;
   }
   if (all && !insn->operands[0].name2) {
      ptx_nir_fail(ctx, insn->line, "match.all.sync has two destinations: "
                            "write d|p");
      return false;
   }

   value = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   membermask = ptx_nir_operand_value(ctx, &insn->operands[2], &b32, insn);
   if (!value || !membermask)
      return false;

   mine = nir_iand(b, nir_match_any_nv(b, 32, value), membermask);
   if (!all)
      return ptx_nir_store_to_reg(ctx, insn->operands[0].name, mine,
                                  insn->line);

   /* Every thread of the member mask matches this one's value. */
   active = nir_iand(b, nir_ballot(b, 1, 32, nir_imm_true(b)), membermask);
   all_same = nir_ieq(b, mine, active);
   d = nir_bcsel(b, all_same, membermask, nir_imm_int(b, 0));

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name2,
                               nir_b2i32(b, all_same), insn->line) &&
          ptx_nir_store_to_reg(ctx, insn->operands[0].name, d, insn->line);
}
