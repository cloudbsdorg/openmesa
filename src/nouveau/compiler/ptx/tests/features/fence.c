/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/fence.c: the feature test of libnvptx: the semantics of fence
 * (.sc and .acq_rel make both sides, .acquire and .release one) and the
 * system scope (the cross-device scope of NIR, MEMBAR.SYS in NAK).
 */

#include "features_test.h"

static void
test_fence_semantics(void)
{
   static const struct {
      const char *insn;
      mesa_scope scope;
      nir_memory_semantics semantics;
   } cases[] = {
      { "fence.acq_rel.sys;", SCOPE_CROSS_DEVICE, NIR_MEMORY_ACQ_REL },
      { "fence.sc.sys;", SCOPE_CROSS_DEVICE, NIR_MEMORY_ACQ_REL },
      { "membar.sys;", SCOPE_CROSS_DEVICE, NIR_MEMORY_ACQ_REL },
      { "fence.acquire.sys;", SCOPE_CROSS_DEVICE, NIR_MEMORY_ACQUIRE },
      { "fence.release.sys;", SCOPE_CROSS_DEVICE, NIR_MEMORY_RELEASE },
      { "fence.acquire.gpu;", SCOPE_DEVICE, NIR_MEMORY_ACQUIRE },
      { "fence.release.cta;", SCOPE_WORKGROUP, NIR_MEMORY_RELEASE },
      { "membar.gl;", SCOPE_DEVICE, NIR_MEMORY_ACQ_REL },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k()\n{\n\t%s\n\tret;\n}\n", cases[i].insn);
      nir_shader *s = accepted(ctx, cases[i].insn, body, "k");
      nir_intrinsic_instr *b = s ? find_intr(s, nir_intrinsic_barrier, 0) : NULL;

      check(b && count_intr(s, nir_intrinsic_barrier) == 1 &&
               nir_intrinsic_memory_scope(b) == cases[i].scope &&
               nir_intrinsic_memory_semantics(b) == cases[i].semantics,
            "a fence has the scope and the semantics it names", "%s",
            cases[i].insn);
      ralloc_free(ctx);
   }
}

static void
test_fence_atomics(void)
{
   static const struct {
      const char *insn;
      mesa_scope scope;
      nir_memory_semantics semantics;
   } cases[] = {
      { "atom.acquire.sys.global.add.u32 %r1, [%rd1], %r2;",
        SCOPE_CROSS_DEVICE, NIR_MEMORY_ACQUIRE },
      { "atom.release.sys.global.add.u32 %r1, [%rd1], %r2;",
        SCOPE_CROSS_DEVICE, NIR_MEMORY_RELEASE },
      { "atom.acquire.gpu.global.add.u32 %r1, [%rd1], %r2;", SCOPE_DEVICE,
        NIR_MEMORY_ACQUIRE },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n"
              "\t.reg .b32 %%r<4>;\n\t%s\n\tret;\n}\n", cases[i].insn);
      nir_shader *s = accepted(ctx, cases[i].insn, body, "k");
      nir_intrinsic_instr *b = s ? find_intr(s, nir_intrinsic_barrier, 0) : NULL;

      check(b && nir_intrinsic_memory_scope(b) == cases[i].scope &&
               nir_intrinsic_memory_semantics(b) == cases[i].semantics,
            "the fence of an atomic has the scope the atomic names", "%s",
            cases[i].insn);
      ralloc_free(ctx);
   }
}

void
run_fence(void)
{
   test_fence_semantics();
   test_fence_atomics();
}
