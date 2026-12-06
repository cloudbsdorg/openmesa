/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/sync.c: the NIR builder of libnvptx (CloudBSD fork): bar, fence and
 * the warp shuffle.
 */

#include "ptx_nir_private.h"

/*
 * CloudBSD fork: synchronization and shuffles.
 *
 * Everything here is a NIR operation NAK takes.  What PTX asks and NAK does
 * not have is refused with the reason: the barriers of NAK are the one
 * barrier of a block (OpBar), so a barrier number other than 0, a partial
 * barrier and the split arrive/wait of bar.arrive are refused; NIR has no
 * system scope, so a fence at .sys is refused rather than made weaker.
 */

/* The memory a barrier or a fence orders: shared and global. */
#define PTX_NIR_SYNC_MODES (nir_var_mem_shared | nir_var_mem_global)

void
ptx_nir_emit_barrier(struct ptx_nir_ctx *ctx, mesa_scope exec, mesa_scope mem,
                     nir_memory_semantics semantics, nir_variable_mode modes)
{
   nir_barrier(&ctx->b, .execution_scope = exec, .memory_scope = mem,
               .memory_semantics = semantics, .memory_modes = modes);
}

/* The scope a modifier names ("cta", "gpu", "gl"); false when it is no scope. */
bool
ptx_nir_scope_of_modifier(const char *mod, mesa_scope *scope, bool *is_sys)
{
   *is_sys = false;
   if (!strcmp(mod, "cta")) {
      *scope = SCOPE_WORKGROUP;
      return true;
   }
   if (!strcmp(mod, "gpu") || !strcmp(mod, "gl")) {
      *scope = SCOPE_DEVICE;
      return true;
   }
   if (!strcmp(mod, "sys")) {
      *scope = SCOPE_DEVICE;
      *is_sys = true;
      return true;
   }
   return false;
}

/*
 * bar.sync and barrier.sync: every thread of the block waits for the others,
 * and the accesses they made to shared and global memory are ordered (the
 * ISA: the barrier orders the accesses of the threads that take part).
 */
bool
ptx_nir_lower_bar(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool sync = false;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "sync")) {
         sync = true;
      } else if (!strcmp(m, "aligned") || !strcmp(m, "cta")) {
         /* No change: the barrier of NAK waits for every thread. */
      } else if (!strcmp(m, "arrive") || !strcmp(m, "red")) {
         ptx_nir_fail(ctx, insn->line, "%s.%s is not supported: NAK has one barrier "
                               "that arrives and waits together, with no "
                               "barrier that is only arrived at; use "
                               "%s.sync", insn->opcode, m, insn->opcode);
         return false;
      } else if (!strcmp(m, "warp")) {
         ptx_nir_fail(ctx, insn->line, "%s.warp.sync is not supported: NAK has no "
                               "barrier among the threads of a warp",
                      insn->opcode);
         return false;
      } else {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s is not "
                               "supported yet", m, insn->opcode);
         return false;
      }
   }

   if (!sync) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs .sync", insn->opcode);
      return false;
   }

   if (insn->noperands < 1 || insn->noperands > 2) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s.sync takes a barrier number "
                            "and optionally a thread count, not %u operands",
                   insn->opcode, insn->noperands);
      return false;
   }

   if (insn->operands[0].kind != PTX_OPERAND_IMM_INT) {
      ptx_nir_fail(ctx, insn->line, "the barrier number of %s.sync must be a "
                            "constant", insn->opcode);
      return false;
   }
   if (insn->operands[0].imm_bits != 0) {
      ptx_nir_fail(ctx, insn->line, "the barrier %llu of %s.sync is not supported: "
                            "NAK has the barrier 0 only",
                   (unsigned long long)insn->operands[0].imm_bits, insn->opcode);
      return false;
   }

   if (insn->noperands == 2) {
      /* A thread count is the whole block or a partial barrier. */
      struct ptx_nir_wg wg;
      const struct ptx_operand *count = &insn->operands[1];

      if (!ctx->root || !ptx_nir_kernel_workgroup(ctx, ctx->root, &wg))
         return false;

      if (count->kind != PTX_OPERAND_IMM_INT || wg.kind != WG_EXACT ||
          count->imm_bits !=
             (uint64_t)wg.size[0] * wg.size[1] * wg.size[2]) {
         ptx_nir_fail(ctx, insn->line, "the thread count of %s.sync is not supported "
                               "unless it is a constant equal to the .reqntid "
                               "size of the kernel: a partial barrier needs a "
                               "barrier NAK does not have", insn->opcode);
         return false;
      }
   }

   ptx_nir_emit_barrier(ctx, SCOPE_WORKGROUP, SCOPE_WORKGROUP, NIR_MEMORY_ACQ_REL,
                        PTX_NIR_SYNC_MODES);
   return true;
}

/* membar.{cta,gl,sys} and fence.{sc,acq_rel}.{cta,gpu,sys}: a memory fence. */
bool
ptx_nir_lower_fence(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool membar = !strcmp(insn->opcode, "membar");
   mesa_scope scope = SCOPE_NONE;
   bool have_sem = membar, have_scope = false, is_sys;
   unsigned i;

   if (insn->noperands != 0) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s takes no operand",
                   insn->opcode);
      return false;
   }

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!membar && (!strcmp(m, "sc") || !strcmp(m, "acq_rel"))) {
         have_sem = true;
      } else if (ptx_nir_scope_of_modifier(m, &scope, &is_sys)) {
         if (is_sys) {
            ptx_nir_fail(ctx, insn->line, "the scope .sys of %s is not supported: "
                                  "NIR has no system scope, and a fence at "
                                  "the scope of the device would be weaker "
                                  "than the one asked for", insn->opcode);
            return false;
         }
         have_scope = true;
      } else {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s is not "
                               "supported yet", m, insn->opcode);
         return false;
      }
   }

   if (!have_sem || !have_scope) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs %s a scope (.cta, "
                            ".gpu%s)", insn->opcode,
                   membar ? "" : "a semantic (.sc or .acq_rel) and", membar ? ".gl" : "");
      return false;
   }

   /*
    * NIR has no sequentially consistent semantic: .sc is built as acq_rel.
    * NAK makes both the one MEMBAR of the scope (OpMemBar has no other
    * form), which is the fence the hardware gives for membar and fence.sc.
    */
   ptx_nir_emit_barrier(ctx, SCOPE_NONE, scope, NIR_MEMORY_ACQ_REL,
                        PTX_NIR_SYNC_MODES);
   return true;
}

/* The lane of the thread in its warp. */
static nir_def *
lane_id(struct ptx_nir_ctx *ctx)
{
   return nir_load_subgroup_invocation(&ctx->b);
}

/*
 * shfl.sync.{up,down,bfly,idx}.b32 d, a, b, c, membermask: d is the value of
 * a in another lane of the warp.  The ISA: c holds the clamp in bits 0 to 4
 * and the segment mask in bits 8 to 12; maxLane = (lane & segmask) | (clamp &
 * ~segmask) and minLane = lane & segmask; the source lane j is lane + b
 * (down), lane - b (up), lane ^ b (bfly) or (b & ~segmask) | minLane (idx),
 * and the source is used when it is in range (j <= maxLane, or j >= minLane
 * for up), otherwise the lane keeps its own value.  The member mask is
 * assumed to name the threads that run the instruction.
 */
bool
ptx_nir_lower_shfl(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const modes[] = { "up", "down", "bfly", "idx" };
   struct ptx_nir_ty ty32 = { 32, false, false };
   nir_builder *bld = &ctx->b;
   nir_def *a, *delta, *c, *lane, *clamp, *seg, *maxl, *minl, *j, *ok;
   unsigned mode = ARRAY_SIZE(modes), i, k;
   bool sync = false, have_b32 = false;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "sync")) {
         sync = true;
         continue;
      }
      if (!strcmp(m, "b32")) {
         have_b32 = true;
         continue;
      }
      for (k = 0; k < ARRAY_SIZE(modes); k++) {
         if (!strcmp(m, modes[k]) && mode == ARRAY_SIZE(modes))
            mode = k;
      }
      if (mode == ARRAY_SIZE(modes) || strcmp(m, modes[mode])) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction shfl is "
                               "not supported", m);
         return false;
      }
   }

   if (!sync || !have_b32 || mode == ARRAY_SIZE(modes)) {
      ptx_nir_fail(ctx, insn->line, "the instruction shfl needs .sync and a mode "
                            "(.up, .down, .bfly or .idx) and the type .b32");
      return false;
   }

   if (!ptx_nir_check_form(ctx, insn, 5, true))
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty32, insn);
   delta = ptx_nir_operand_value(ctx, &insn->operands[2], &ty32, insn);
   c = ptx_nir_operand_value(ctx, &insn->operands[3], &ty32, insn);
   /* The member mask is read and not used. */
   if (!a || !delta || !c ||
       !ptx_nir_operand_value(ctx, &insn->operands[4], &ty32, insn))
      return false;

   lane = lane_id(ctx);
   clamp = nir_iand_imm(bld, c, 31);
   seg = nir_iand_imm(bld, nir_ushr_imm(bld, c, 8), 31);
   maxl = nir_ior(bld, nir_iand(bld, lane, seg),
                  nir_iand(bld, clamp, nir_inot(bld, seg)));
   minl = nir_iand(bld, lane, seg);

   switch (mode) {
   case 0: /* up */
      j = nir_isub(bld, lane, nir_umin(bld, delta, nir_imm_int(bld, 32)));
      ok = nir_ige(bld, j, minl);
      break;
   case 1: /* down */
      j = nir_iadd(bld, lane, nir_umin(bld, delta, nir_imm_int(bld, 32)));
      ok = nir_uge(bld, maxl, j);
      break;
   case 2: /* bfly */
      j = nir_ixor(bld, lane, delta);
      ok = nir_uge(bld, maxl, j);
      break;
   default: /* idx */
      j = nir_ior(bld, nir_iand(bld, delta, nir_inot(bld, seg)), minl);
      ok = nir_uge(bld, maxl, j);
      break;
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_shuffle(bld, a, nir_bcsel(bld, ok, j, lane)),
                               insn->line);
}
