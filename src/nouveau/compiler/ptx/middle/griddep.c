/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/griddep.c: the NIR builder of libnvptx (CloudBSD fork): griddepcontrol.
 *
 * PTX ISA, griddepcontrol.launch_dependents and griddepcontrol.wait (sm_90):
 * the programmatic dependent launch.  .launch_dependents tells the runtime
 * that the dependent grids may be scheduled before this grid completes; the
 * ISA gives no guarantee that they are, so a grid that never lets them start
 * early is correct.  .wait makes the thread wait until the prerequisite grids
 * have completed and their memory operations are visible; a grid that is
 * launched after its prerequisite has completed (the launch contract in
 * ptx_launch.h: no overlap of grids) has nothing to wait for.
 *
 * NAK has no instruction for either (the hardware ones, ACQBULK and PREEXIT,
 * are not modelled), so both build to nothing, and the contract of the launch
 * is what makes that right.  A launch that overlaps the grids of a stream
 * must not run a module that has them: see ptx_launch.h.
 */

#include "ptx_nir_insns.h"

/* The two actions of the instruction. */
static const char *const griddep_actions[] = { "launch_dependents", "wait" };

bool
ptx_nir_lower_griddepcontrol(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned i, found = 0;

   if (!ptx_nir_require_isa_form(ctx, insn->line, PTX_NIR_ISA_FORM_GRIDDEPCONTROL))
      return false;

   for (i = 0; i < ARRAY_SIZE(griddep_actions); i++) {
      if (ptx_nir_has_modifier(insn, griddep_actions[i]))
         found++;
   }
   if (found != 1 || insn->nmodifiers != 1) {
      ptx_nir_fail(ctx, insn->line, "griddepcontrol needs the one action "
                            ".launch_dependents or .wait, not %u modifiers",
                   insn->nmodifiers);
      return false;
   }
   if (insn->noperands != 0) {
      ptx_nir_fail(ctx, insn->line, "the instruction griddepcontrol takes 0 "
                            "operands, not %u", insn->noperands);
      return false;
   }

   return true;
}
