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

/* CloudBSD fork: NAK_ACCESS_SYSTEM_SCOPE */
#include "nak.h"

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

/*
 * ld.acquire.SCOPE and st.release.SCOPE: the load is followed by an acquire
 * fence and the store is preceded by a release fence, at the scope the
 * instruction names; ld.relaxed.SCOPE and st.relaxed.SCOPE are the access
 * alone.  The order of the instructions is the order the memory model asks.
 */
enum order_item { ORD_LOAD, ORD_STORE, ORD_FENCE };

static unsigned
order_of(nir_shader *s, enum order_item *items, unsigned max,
         nir_intrinsic_instr **fence)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *i;

            if (instr->type != nir_instr_type_intrinsic || n >= max)
               continue;
            i = nir_instr_as_intrinsic(instr);
            if (i->intrinsic == nir_intrinsic_load_global ||
                i->intrinsic == nir_intrinsic_load_global_constant)
               items[n++] = ORD_LOAD;
            else if (i->intrinsic == nir_intrinsic_store_global)
               items[n++] = ORD_STORE;
            else if (i->intrinsic == nir_intrinsic_barrier) {
               items[n++] = ORD_FENCE;
               *fence = i;
            }
         }
      }
   }
   return n;
}

/* atom and red at .sys are atomics of the system scope, the others are not */
static void
test_atomic_scope(void)
{
   static const struct {
      const char *insn;
      bool sys;
   } cases[] = {
      { "atom.sys.global.add.u32 %r1, [%rd1], %r2;", true },
      { "atom.relaxed.sys.global.add.u32 %r1, [%rd1], %r2;", true },
      { "atom.sys.global.cas.b32 %r1, [%rd1], %r2, %r3;", true },
      { "atom.gpu.global.add.u32 %r1, [%rd1], %r2;", false },
      { "atom.cta.global.add.u32 %r1, [%rd1], %r2;", false },
      { "atom.global.add.u32 %r1, [%rd1], %r2;", false },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n"
              "\t.reg .b32 %%r<4>;\n\t%s\n\tret;\n}\n", cases[i].insn);
      nir_shader *s = accepted(ctx, cases[i].insn, body, "k");
      nir_intrinsic_instr *a = s ? find_intr(s, nir_intrinsic_global_atomic, 0) : NULL;

      if (s && !a)
         a = find_intr(s, nir_intrinsic_global_atomic_swap, 0);
      check(a && ((nir_intrinsic_access(a) & NAK_ACCESS_SYSTEM_SCOPE) != 0) == cases[i].sys,
            "an atomic of scope .sys is marked as an atomic of the system scope", "%s",
            cases[i].insn);
      ralloc_free(ctx);
   }
}

static void
test_fence_ldst(void)
{
   static const struct {
      const char *insn;
      mesa_scope scope; /* SCOPE_NONE: no fence */
      nir_memory_semantics semantics;
      } cases[] = {
      { "ld.acquire.gpu.global.b32 %r1, [%rd1];", SCOPE_DEVICE, NIR_MEMORY_ACQUIRE },
      { "ld.acquire.sys.global.b32 %r1, [%rd1];", SCOPE_CROSS_DEVICE, NIR_MEMORY_ACQUIRE },
      { "ld.acquire.cta.global.b32 %r1, [%rd1];", SCOPE_WORKGROUP, NIR_MEMORY_ACQUIRE },
      { "ld.relaxed.gpu.global.b32 %r1, [%rd1];", SCOPE_NONE, 0 },
      { "ld.volatile.global.b32 %r1, [%rd1];", SCOPE_NONE, 0 },
      { "st.release.gpu.global.b32 [%rd1], %r1;", SCOPE_DEVICE, NIR_MEMORY_RELEASE },
      { "st.release.sys.global.b32 [%rd1], %r1;", SCOPE_CROSS_DEVICE, NIR_MEMORY_RELEASE },
      { "st.relaxed.sys.global.b32 [%rd1], %r1;", SCOPE_NONE, 0 },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n"
              "\t.reg .b32 %%r<4>;\n\t%s\n\t%sret;\n}\n", cases[i].insn,
         cases[i].insn[0] == 'l' ? "st.global.b32 [%rd1+64], %r1;\n\t" : "");
      nir_shader *s = accepted(ctx, cases[i].insn, body, "k");
      enum order_item items[8];
      nir_intrinsic_instr *fence = NULL;
      unsigned n = s ? order_of(s, items, ARRAY_SIZE(items), &fence) : 0;
      bool want_fence = cases[i].scope != SCOPE_NONE;
      bool is_load = cases[i].insn[0] == 'l';
      /* a load is followed by a store of its value, or the load is dead */
      unsigned base = is_load ? 2u : 1u;
      bool ok = s && n == base + (want_fence ? 1u : 0u);

      if (ok && want_fence) {
         ok = fence && nir_intrinsic_memory_scope(fence) == cases[i].scope &&
              nir_intrinsic_memory_semantics(fence) == cases[i].semantics &&
              (is_load ? items[1] == ORD_FENCE : items[0] == ORD_FENCE);
      }
      check(ok, "an access with acquire or release has its fence on the right side and at its scope",
            "%s", cases[i].insn);
      ralloc_free(ctx);
   }

   static const struct ptx_refusal refusals[] = {
      { "ld.acquire without a scope", "ld.acquire.global.b32 %r1, [%rd1];",
        "needs a scope" },
      { "st.release without a scope", "st.release.global.b32 [%rd1], %r1;",
        "needs a scope" },
      { "ld.release", "ld.release.gpu.global.b32 %r1, [%rd1];",
        "is not a form of the instruction ld" },
      { "st.acquire", "st.acquire.gpu.global.b32 [%rd1], %r1;",
        "is not a form of the instruction st" },
      { "ld.relaxed without a scope", "ld.relaxed.global.b32 %r1, [%rd1];",
        "with .relaxed needs a scope" },
      { "st.relaxed without a scope", "st.relaxed.global.b32 [%rd1], %r1;",
        "with .relaxed needs a scope" },
      { "ld.relaxed with two scopes", "ld.relaxed.cta.gpu.global.b32 %r1, [%rd1];",
        "names more than one scope" },
      { "st.relaxed with two scopes in the other order", "st.relaxed.gpu.cta.global.b32 [%rd1], %r1;",
        "names more than one scope" },
      { "ld.acquire with .relaxed", "ld.acquire.relaxed.gpu.global.b32 %r1, [%rd1];",
        "names more than one memory semantic" },
      { "st.release with .relaxed", "st.release.relaxed.gpu.global.b32 [%rd1], %r1;",
        "names more than one memory semantic" },
      { "ld.acquire with .volatile", "ld.acquire.volatile.gpu.global.b32 %r1, [%rd1];",
        "names more than one memory semantic" },
      { "ld.weak with .relaxed", "ld.weak.relaxed.gpu.global.b32 %r1, [%rd1];",
        "names more than one memory semantic" },
   };

   /* the ISA writes one semantic, and .relaxed takes a scope (ld and st syntax) */
   refused_table(refusals, ARRAY_SIZE(refusals));
}

/* Words that are no form of the instruction are refused with the form and the line, not ignored. */
static void
test_invalid_forms(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   refused_insn("atom with two state spaces", "atom.shared.global.add.u32 %r1, [%rd1], %r2;",
                "names more than one state space");
   refused_insn("red has no cas", "red.global.cas.b32 [%rd1], %r2, %r3;",
                "red has no cas form");
   refused_insn("red has no exch", "red.global.exch.b32 [%rd1], %r2;",
                "red has no exch form");
   refused_insn("cvta to a state space that does not exist", "cvta.to.foo.u64 %q1, %q2;",
                "the modifier foo is not a form of the instruction cvta");
   refused_insn("a modifier of ret", "ret.foo;",
                "the modifier foo is not a form of the instruction ret");
   refused_insn("ret with an operand", "ret %r1;", "the instruction ret takes no operand");

   s = accepted(ctx, "red add is a form", ".visible .entry k()\n{\n\t.reg .b64 %rd<2>;\n"
                "\t.reg .b32 %r<4>;\n\tred.global.add.u32 [%rd1], %r2;\n\tret;\n}\n", "k");
   check(s != NULL, "red.add is accepted", "");
   s = accepted(ctx, "cvta.to.global and ret.uni are forms", ".visible .entry k()\n{\n\t.reg .b64 %q<3>;\n"
                "\tcvta.to.global.u64 %q1, %q2;\n\tret.uni;\n}\n", "k");
   check(s != NULL, "cvta.to.global and ret.uni are accepted", "");
   ralloc_free(ctx);
}

void
run_fence(void)
{
   test_invalid_forms();
   test_fence_semantics();
   test_fence_atomics();
   test_fence_ldst();
   test_atomic_scope();
}
