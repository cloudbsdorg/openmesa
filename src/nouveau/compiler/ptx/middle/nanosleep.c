/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/nanosleep.c: the NIR builder of libnvptx (CloudBSD fork): nanosleep.
 *
 * PTX ISA, nanosleep.u32 t: suspend the thread for a duration of about t
 * nanoseconds, in [0, 2 * t] (the hardware picks the time).  The time is a
 * 32-bit register or an immediate.  NIR has no operation that sleeps, so the
 * nanosleep_nv intrinsic carries the time to NAK's OpNanosleep (NANOSLEEP,
 * from sm_70 on); the instruction is refused for a target below sm_70.
 */

#include "ptx_nir_insns.h"

bool
ptx_nir_lower_nanosleep(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_def *time;
   unsigned i;

   if (!ptx_nir_require_sm(ctx, insn->line, PTX_NIR_SM_NANOSLEEP, "nanosleep"))
      return false;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (!ptx_nir_ty_of_modifier(insn->modifiers[i], &ty) ||
          ty.type != PTX_TYPE_U32) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of nanosleep is not "
                               "supported: it takes .u32", insn->modifiers[i]);
         return false;
      }
   }
   if (insn->nmodifiers != 1) {
      ptx_nir_fail(ctx, insn->line, "nanosleep needs the one type .u32, not "
                            "%u modifiers", insn->nmodifiers);
      return false;
   }
   if (insn->noperands != 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction nanosleep takes 1 "
                            "operand, not %u", insn->noperands);
      return false;
   }

   time = ptx_nir_operand_value(ctx, &insn->operands[0], &ty, insn);
   if (!time)
      return false;

   nir_nanosleep_nv(&ctx->b, time);
   return true;
}
