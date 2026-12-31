/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/sync.c: the NIR builder of libnvptx (CloudBSD fork): bar, membar and
 * fence (the warp instructions are in warp.c).
 */

#include "ptx_nir_insns.h"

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
 * CloudBSD fork: bar.warp.sync membermask.  The ISA: the executing thread waits until all the threads of the member mask have executed a
 * bar.warp.sync with the same mask, and the barrier orders the memory accesses of the threads that take part (the CUDA guide, __syncwarp:
 * "memory ordering among the participating threads").  It is lowered as the three things the sentence says: the release of the accesses of
 * this thread (the barrier of NIR with the memory scope of the subgroup, which NAK makes a MEMBAR of the block: more than the threads
 * that take part need), the wait of the hardware instruction WARPSYNC by the member mask (the NIR intrinsic warp_sync_nv; NAK emits it
 * from sm_70, and the threads of an older warp run in step), and the acquire of the accesses of the others.
 *
 * The form is NOT PROVEN ON A CARD (the encoding of WARPSYNC with a register mask is from the encoder of NAK and no test of ours has run
 * it), so it is refused unless CUDA_NATIVE_PTX_UNVERIFIED names warp-sync; the device row tests/cuda-native/warp_sync_device.cu of the
 * driver is the test that can show it wrong.
 */
static bool
ptx_nir_lower_bar_warp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const struct ptx_operand *mask = insn->noperands == 1 ? &insn->operands[0] : NULL;
   struct ptx_nir_ty ty = { 32, false, false, PTX_TYPE_B32 };
   nir_def *value;

   if (strcmp(insn->opcode, "bar") || insn->nmodifiers != 2 || !ptx_nir_has_modifier(insn, "sync")) {
      ptx_nir_fail(ctx, insn->line, "only bar.warp.sync is a barrier of the warp: %s with .warp and these modifiers is not supported",
                   insn->opcode);
      return false;
   }
   if (!mask || (mask->kind != PTX_OPERAND_IMM_INT && mask->kind != PTX_OPERAND_REG)) {
      ptx_nir_fail(ctx, insn->line, "bar.warp.sync takes one operand, the member mask: a constant or a 32-bit register");
      return false;
   }
   if (!ptx_nir_unverified("warp-sync")) {
      ptx_nir_fail(ctx, insn->line, "bar.warp.sync is not proven on a card (it is lowered to WARPSYNC): switch it on with "
                            "CUDA_NATIVE_PTX_UNVERIFIED=warp-sync");
      return false;
   }
   if (mask->kind == PTX_OPERAND_IMM_INT && ((int64_t)mask->imm_bits >= 0 ? mask->imm_bits > UINT32_MAX : (int64_t)mask->imm_bits < INT32_MIN)) {
      ptx_nir_fail(ctx, insn->line, "the member mask 0x%llx of bar.warp.sync does not fit 32 bits", (unsigned long long)mask->imm_bits);
      return false;
   }
   value = ptx_nir_operand_value(ctx, mask, &ty, insn);
   if (!value)
      return false;
   ptx_nir_emit_barrier(ctx, SCOPE_NONE, SCOPE_SUBGROUP, NIR_MEMORY_RELEASE, PTX_NIR_SYNC_MODES);
   nir_warp_sync_nv(&ctx->b, value);
   ptx_nir_emit_barrier(ctx, SCOPE_NONE, SCOPE_SUBGROUP, NIR_MEMORY_ACQUIRE, PTX_NIR_SYNC_MODES);
   return true;
}

/*
 * bar.sync and barrier.sync: every thread of the block waits for the others,
 * and the accesses they made to shared and global memory are ordered (the
 * ISA: the barrier orders the accesses of the threads that take part).
 */
static bool
lower_bar_block(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool sync = false;
   unsigned i;

   /* CloudBSD fork: the cluster of one block (cluster.c). */
   if (ptx_nir_has_modifier(insn, "cluster"))
      return ptx_nir_lower_barrier_cluster(ctx, insn);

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

/* bar.sync and barrier.sync (the block), or bar.warp.sync (the warp, when it is switched on). */
bool
ptx_nir_lower_bar(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (ptx_nir_has_modifier(insn, "warp"))
      return ptx_nir_lower_bar_warp(ctx, insn);
   return lower_bar_block(ctx, insn);
}

/* What the modifiers of a fence name so far. */
struct fence_form {
   mesa_scope scope;
   nir_memory_semantics semantics;
   bool have_sem, have_scope;
};

/* A semantic of fence: .sc and .acq_rel, or one side only. */
static bool
is_fence_semantic(const char *m)
{
   return !strcmp(m, "sc") || !strcmp(m, "acq_rel") || !strcmp(m, "acquire") ||
          !strcmp(m, "release");
}

/* One modifier of a fence or a membar into the form; false and a diagnostic. */
static bool
fence_modifier(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               const char *m, struct fence_form *f)
{
   bool membar = !strcmp(insn->opcode, "membar"), is_sys;

   if (!membar && is_fence_semantic(m)) {
      if (f->have_sem) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s names more than "
                               "one semantic: write one of .sc, .acq_rel, "
                               ".acquire and .release", insn->opcode);
         return false;
      }
      f->have_sem = true;
      /* CloudBSD fork: a one-sided fence orders one side only. */
      if (!strcmp(m, "acquire"))
         f->semantics = NIR_MEMORY_ACQUIRE;
      else if (!strcmp(m, "release"))
         f->semantics = NIR_MEMORY_RELEASE;
      return true;
   }

   if (ptx_nir_scope_of_modifier(m, &f->scope, &is_sys)) {
      if (f->have_scope) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s names more than "
                               "one scope: write one of .cta, .gpu and .sys",
                      insn->opcode);
         return false;
      }
      /*
       * CloudBSD fork: .sys is the scope of the whole system, which NIR
       * calls the cross-device scope; NAK makes it MEMBAR.SYS.  A fence
       * at the scope of the device would be weaker than the one asked for.
       */
      if (is_sys)
         f->scope = SCOPE_CROSS_DEVICE;
      f->have_scope = true;
      return true;
   }

   ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s is not "
                         "supported yet", m, insn->opcode);
   return false;
}

/* membar.{cta,gl,sys} and fence.{sc,acq_rel,acquire,release}.{cta,gpu,sys}. */
bool
ptx_nir_lower_fence(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool membar = !strcmp(insn->opcode, "membar");
   struct fence_form f = { SCOPE_NONE, NIR_MEMORY_ACQ_REL, membar, false };
   unsigned i;

   if (!membar &&
       !ptx_nir_require_isa_form(ctx, insn->line, PTX_NIR_ISA_FORM_FENCE))
      return false;
   if (insn->noperands != 0) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s takes no operand",
                   insn->opcode);
      return false;
   }

   for (i = 0; i < insn->nmodifiers; i++) {
      if (!fence_modifier(ctx, insn, insn->modifiers[i], &f))
         return false;
   }

   if (!f.have_sem || !f.have_scope) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s needs %s a scope (%s "
                            "or .sys)", insn->opcode,
                   membar ? "" : "a semantic (.sc, .acq_rel, .acquire or "
                                 ".release) and",
                   membar ? ".cta, .gl" : ".cta, .gpu");
      return false;
   }

   /*
    * NIR has no sequentially consistent semantic: .sc is built as acq_rel.
    * NAK makes both the one MEMBAR of the scope (OpMemBar has no other
    * form), which is the fence the hardware gives for membar and fence.sc.
    */
   ptx_nir_emit_barrier(ctx, SCOPE_NONE, f.scope, f.semantics,
                        PTX_NIR_SYNC_MODES);
   return true;
}
