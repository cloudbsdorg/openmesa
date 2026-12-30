/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cluster.c: the feature test of libnvptx: the cluster of one block
 * (the cluster registers, .reqnctapercluster, barrier.cluster, mapa and
 * getctarank) and the refusal of a larger cluster.
 */

#include "features_test.h"

/* A kernel that stores a register read of a special register. */
static void
check_sreg(const char *sreg, uint64_t want)
{
   void *ctx = ralloc_context(NULL);
   unsigned shown = 0;
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %s;\n"
           "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", sreg);

   check(eval_case(body, "k", want, &shown, "%s", sreg), sreg, "");
   ralloc_free(ctx);
}

/* The kernel k of a body, lowered for the target; NULL and the message when refused. */
static nir_shader *
lower_for_target(void *ctx, const char *targets, const char *body,
                 struct ptx_diag *diag)
{
   char *text = ralloc_asprintf(ctx, ".version 8.0\n%s%s", targets, body);
   struct ptx_module *m;

   memset(diag, 0, sizeof(*diag));
   m = ptx_parse(ctx, text, strlen(text), diag);
   return m ? ptx_to_nak_nir(ctx, m, "k", NULL, NULL, diag) : NULL;
}

static void
test_cluster_target(void)
{
   static const struct {
      const char *name, *header, *insn, *msg;
   } forms[] = {
      { "barrier.cluster", "", "barrier.cluster.arrive;",
        "barrier.cluster needs a target of sm_90 or higher" },
      { "mapa", "", "mov.b64 %rd1, 0;\n\tmapa.u64 %rd2, %rd1, 0;",
        "mapa needs a target of sm_90 or higher" },
      { "getctarank", "", "mov.b64 %rd1, 0;\n\tgetctarank.u64 %r1, %rd1;",
        "getctarank needs a target of sm_90 or higher" },
      { "a cluster register", "", "mov.u32 %r1, %cluster_ctarank;",
        "%cluster_ctarank needs a target of sm_90 or higher" },
      { ".reqnctapercluster", ".reqnctapercluster 1, 1, 1", "",
        "a cluster directive needs a target of sm_90 or higher" },
      { ".maxclusterrank", ".maxclusterrank 1", "",
        "a cluster directive needs a target of sm_90 or higher" },
   };
   unsigned i;

   /* A register of every target is not gated. */
   {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;

      check(lower_for_target(ctx, ".target sm_80\n",
                             ".address_size 64\n.visible .entry k()\n{\n"
                             "\t.reg .b32 %r<2>;\n\tmov.u32 %r1, %tid.x;\n"
                             "\tret;\n}\n", &diag) != NULL,
            "%tid at sm_80 is accepted", "%s", diag.msg);
      ralloc_free(ctx);
   }

   for (i = 0; i < ARRAY_SIZE(forms); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".address_size 64\n.visible .entry k() %s\n{\n"
              "\t.reg .b64 %%rd<3>;\n\t.reg .b32 %%r<3>;\n\t%s\n\tret;\n}\n",
         forms[i].header, forms[i].insn);
      char *name = ralloc_asprintf(ctx, "%s below sm_90 is refused",
                                   forms[i].name);

      struct ptx_diag diag;
      nir_shader *low = lower_for_target(ctx, ".target sm_80\n", body, &diag);

      check(low == NULL && strstr(diag.msg, forms[i].msg) != NULL, name,
            "expected '%s', got '%s'", forms[i].msg,
            low ? "a shader" : diag.msg);
      low = lower_for_target(ctx, ".target sm_90\n.target sm_80\n", body,
                             &diag);
      check(low == NULL && strstr(diag.msg, "the module targets sm_80") != NULL,
            ralloc_asprintf(ctx, "%s with a target below sm_90 is refused",
                            forms[i].name),
            "got '%s'", low ? "a shader" : diag.msg);
      check(lower_for_target(ctx, ".target sm_90\n", body, &diag) != NULL,
            ralloc_asprintf(ctx, "%s at sm_90 is accepted", forms[i].name),
            "%s", diag.msg);
      ralloc_free(ctx);
   }
}

static void
test_cluster_registers(void)
{
   void *ctx = ralloc_context(NULL);

   check_sreg("%cluster_ctarank", 0);
   check_sreg("%cluster_nctarank", 1);
   check_sreg("%cluster_ctaid.x", 0);
   check_sreg("%cluster_ctaid.z", 0);
   check_sreg("%cluster_nctaid.x", 1);
   check_sreg("%cluster_nctaid.y", 1);
   check_sreg("%is_explicit_cluster", 0);

   /* The cluster of a block is the block: the index is the block's. */
   {
      const char *fmt = ".visible .entry k(.param .u64 p)\n{\n"
                        "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<3>;\n"
                        "\tld.param.u64 %%rd1, [p];\n"
                        "\tmov.u32 %%r1, %%%s.x;\n\tmov.u32 %%r2, %%%s.y;\n"
                        "\tadd.u32 %%r1, %%r1, %%r2;\n"
                        "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n";
      nir_shader *c = accepted(ctx, "%clusterid and %nclusterid lower",
                               ralloc_asprintf(ctx, fmt, "clusterid",
                                               "nclusterid"), "k");
      nir_shader *b = accepted(ctx, "%ctaid and %nctaid lower",
                               ralloc_asprintf(ctx, fmt, "ctaid", "nctaid"),
                               "k");

      /* The cluster registers read what the block registers read. */
      check(c && b && count_intr(c, nir_intrinsic_load_workgroup_id) == 1 &&
               count_intr(c, nir_intrinsic_load_workgroup_id) ==
                  count_intr(b, nir_intrinsic_load_workgroup_id) &&
               count_intr(c, nir_intrinsic_load_num_workgroups) ==
                  count_intr(b, nir_intrinsic_load_num_workgroups),
            "%clusterid is %ctaid and %nclusterid is %nctaid", "");
   }
   ralloc_free(ctx);
}

/* %is_explicit_cluster is true when the kernel names a cluster. */
static void
check_explicit_cluster(void *ctx, const char *directive, uint64_t want)
{
   unsigned shown = 0;
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p) %s\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%is_explicit_cluster;\n"
           "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", directive);

   check(eval_case(body, "k", want, &shown, "%%is_explicit_cluster %s",
                   directive),
         "%is_explicit_cluster is true when the kernel names a cluster", "");
}

static void
test_cluster_directive(void)
{
   void *ctx = ralloc_context(NULL);
   const char *k = ".visible .entry k() %s\n{\n\tret;\n}\n";

   check(accepted(ctx, "a cluster of 1 1 1",
                  ralloc_asprintf(ctx, k, ".reqnctapercluster 1, 1, 1"),
                  "k") != NULL,
         ".reqnctapercluster 1, 1, 1 is accepted", "");
   check(accepted(ctx, "a cluster rank bound",
                  ralloc_asprintf(ctx, k, ".maxclusterrank 1"), "k") != NULL,
         ".maxclusterrank is accepted", "");
   refused("a cluster of 2 blocks is refused",
           ralloc_asprintf(ctx, k, ".reqnctapercluster 2, 1, 1"), "k",
           "the kernel k asks for more than one block in a cluster "
           "(.reqnctapercluster component x is 2): this device runs one "
           "block per cluster, so remove the directive or write 1, 1, 1");
   refused("a cluster of 1 1 4 is refused",
           ralloc_asprintf(ctx, k, ".reqnctapercluster 1, 1, 4"), "k",
           "the kernel k asks for more than one block in a cluster "
           "(.reqnctapercluster component z is 4): this device runs one "
           "block per cluster, so remove the directive or write 1, 1, 1");
   refused(".explicitcluster is refused with its reason",
           ralloc_asprintf(ctx, k, ".explicitcluster"), "k",
           "asks to be launched with a cluster of its own, and this device runs one block per cluster");
   refused("a cluster size and a rank bound are refused together",
           ralloc_asprintf(ctx, k,
                           ".reqnctapercluster 1, 1, 1; .maxclusterrank 1"),
           "k", "names both .reqnctapercluster and .maxclusterrank");
   refused(".maxclusterrank 0 is refused",
           ralloc_asprintf(ctx, k, ".maxclusterrank 0"), "k",
           "the value of .maxclusterrank is out of range");
   refused("a cluster of 0 blocks is refused",
           ralloc_asprintf(ctx, k, ".reqnctapercluster 0, 1, 1"), "k",
           "the value of .reqnctapercluster is out of range");
   check_explicit_cluster(ctx, ".reqnctapercluster 1, 1, 1", 1);
   check_explicit_cluster(ctx, "", 0);
   ralloc_free(ctx);
}

/* The nth barrier of the shader, or NULL. */
static nir_intrinsic_instr *
nth_barrier(nir_shader *s, unsigned n)
{
   return s ? find_intr(s, nir_intrinsic_barrier, n) : NULL;
}

static void
test_cluster_barrier(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   nir_intrinsic_instr *b;

   s = accepted(ctx, "barrier.cluster.arrive lowers",
                ".visible .entry k()\n{\n\tbarrier.cluster.arrive;\n"
                "\tbarrier.cluster.wait;\n\tret;\n}\n", "k");
   b = nth_barrier(s, 0);
   check(b && nir_intrinsic_execution_scope(b) == SCOPE_NONE &&
            nir_intrinsic_memory_scope(b) == SCOPE_WORKGROUP &&
            nir_intrinsic_memory_semantics(b) == NIR_MEMORY_RELEASE,
         "barrier.cluster.arrive is a release at the block", "");
   b = nth_barrier(s, 1);
   check(b && nir_intrinsic_execution_scope(b) == SCOPE_WORKGROUP &&
            nir_intrinsic_memory_semantics(b) == NIR_MEMORY_ACQUIRE,
         "barrier.cluster.wait is the barrier of the block with an acquire",
         "");

   s = accepted(ctx, "barrier.cluster.arrive.relaxed.aligned lowers",
                ".visible .entry k()\n{\n"
                "\tbarrier.cluster.arrive.relaxed.aligned;\n"
                "\tbarrier.cluster.wait.acquire.aligned;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_barrier) == 1,
         "a relaxed arrive makes no fence; the wait is the barrier", "");

   refused("barrier.cluster without arrive or wait is refused",
           ".visible .entry k()\n{\n\tbarrier.cluster;\n\tret;\n}\n", "k",
           "barrier.cluster needs .arrive or .wait, and not both");
   refused("barrier.cluster.arrive.wait is refused",
           ".visible .entry k()\n{\n\tbarrier.cluster.arrive.wait;\n\tret;\n}\n",
           "k", "barrier.cluster needs .arrive or .wait, and not both");
   refused("barrier.cluster with an unknown modifier is refused",
           ".visible .entry k()\n{\n\tbarrier.cluster.arrive.fast;\n\tret;\n}\n",
           "k", "the modifier .fast of barrier.cluster is not one it takes");
   refused("an acquire on a barrier.cluster.arrive is refused",
           ".visible .entry k()\n{\n\tbarrier.cluster.arrive.acquire;\n\tret;\n}\n",
           "k", "barrier.cluster.arrive takes .release or .relaxed, not .acquire");
   refused("a release and a relaxed arrive is refused",
           ".visible .entry k()\n{\n"
           "\tbarrier.cluster.arrive.release.relaxed;\n\tret;\n}\n", "k",
           "barrier.cluster.arrive takes .release or .relaxed, not both "
           ".release and .relaxed");
   refused("a relaxed barrier.cluster.wait is refused",
           ".visible .entry k()\n{\n\tbarrier.cluster.wait.relaxed;\n\tret;\n}\n",
           "k", "barrier.cluster.wait takes .acquire, not .relaxed");
   refused("a release on a barrier.cluster.wait is refused",
           ".visible .entry k()\n{\n\tbarrier.cluster.wait.release;\n\tret;\n}\n",
           "k", "barrier.cluster.wait takes .acquire, not .release");
   refused("a modifier written twice is refused",
           ".visible .entry k()\n{\n\tbarrier.cluster.arrive.release.release;"
           "\n\tret;\n}\n", "k",
           "the modifier .release of barrier.cluster is written twice; remove one "
           "of them");
   refused("barrier.cluster with an operand is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tbarrier.cluster.arrive %r1;\n\tret;\n}\n", "k",
           "barrier.cluster takes no operand, not 1");
   ralloc_free(ctx);
}

static void
test_cluster_mapa(void)
{
   void *ctx = ralloc_context(NULL);
   unsigned shown = 0;
   char *body;

   body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<4>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.b64 %%rd2, 0x1234;\n\tmapa.u64 %%rd3, %%rd2, 0;\n"
           "\tst.global.b64 [%%rd1], %%rd3;\n\tret;\n}\n");
   check(eval_case64(body, "k", 0x1234, &shown, "mapa rank 0"),
         "mapa of rank 0 is the address it was given", "");

   body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<4>;\n"
           "\tld.param.u64 %%rd1, [p];\n"
           "\tmov.b64 %%rd2, 0x77;\n"
           "\tmapa.shared::cluster.u64 %%rd3, %%rd2, 0;\n"
           "\tst.global.b64 [%%rd1], %%rd3;\n\tret;\n}\n");
   check(eval_case64(body, "k", 0x77, &shown, "mapa.shared::cluster"),
         "mapa.shared::cluster of rank 0 is the address it was given", "");

   body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<3>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%r1, 1;\n"
           "\tmov.b64 %%rd2, 0x40;\n\tmapa.u64 %%rd3, %%rd2, %%r1;\n"
           "\tst.global.b64 [%%rd1], %%rd3;\n\tret;\n}\n");
   check(eval_case64(body, "k", 0x40, &shown, "mapa with a register rank"),
         "a mapa rank in a register is not checked: the address comes back", "");

   body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<3>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b64 %%rd2, 0x40;\n"
           "\tgetctarank.u64 %%r1, %%rd2;\n"
           "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n");
   check(eval_case(body, "k", 0, &shown, "getctarank"),
         "getctarank is rank 0", "");

   refused_insn("mapa of rank 1", "mapa.u64 %q1, %q2, 1;",
                "the rank 1 of mapa does not exist");
   refused_insn("mapa of 16 bits", "mapa.u16 %q1, %q2, 0;",
                "mapa takes .u32 or .u64, not .u16");
   refused_insn("mapa of a signed integer", "mapa.s32 %r1, %r2, 0;",
                "mapa takes .u32 or .u64, not .s32");
   refused_insn("mapa of a float", "mapa.f32 %f1, %f2, 0;",
                "mapa takes .u32 or .u64, not .f32");
   refused_insn("mapa with a 64-bit rank", "mapa.u64 %q1, %q2, %rd1;",
                "the register %rd1 is a b64: the instruction mapa needs the "
                "type u32");
   refused_insn("getctarank of 16 bits", "getctarank.u16 %r1, %r2;",
                "getctarank takes .u32 or .u64, not .u16");
   refused_insn("getctarank into 64 bits", "getctarank.u64 %q1, %q2;",
                "the result of getctarank is an integer of 32 bits: %q1 holds 64 "
                "bits");
   refused("mapa.shared::cluster of a global address is refused",
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
           "\tld.param.u64 %rd1, [p];\n"
           "\tmapa.shared::cluster.u64 %rd2, %rd1, 0;\n\tret;\n}\n", "k",
           "the address of mapa.shared::cluster is in the global space");
   refused_insn("mapa into a register of 32 bits", "mapa.u64 %r1, %q2, 0;",
                "the result of mapa is an integer of 64 bits: %r1 holds "
                "32 bits");
   refused("getctarank into a signed register",
           ".visible .entry k()\n{\n\t.reg .s32 %s<2>;\n\t.reg .b64 %q<2>;\n"
           "\tgetctarank.u64 %s1, %q1;\n\tret;\n}\n", "k",
           "the result of getctarank is an unsigned integer: %s1 is declared "
           ".s32; declare it .b32 or .u32");
   refused("mapa into a float register",
           ".visible .entry k()\n{\n\t.reg .f64 %d<2>;\n\t.reg .b64 %q<2>;\n"
           "\tmapa.u64 %d1, %q1, 0;\n\tret;\n}\n", "k",
           "the result of mapa is an unsigned integer: %d1 is declared .f64; "
           "declare it .b64 or .u64");
   refused("getctarank.shared::cluster of a global address is refused",
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
           "\t.reg .b32 %r<2>;\n\tld.param.u64 %rd1, [p];\n"
           "\tgetctarank.shared::cluster.u64 %r1, %rd1;\n\tret;\n}\n", "k",
           "the address of getctarank.shared::cluster is in the global space");
   refused_insn("mapa with an unknown modifier", "mapa.bogus.u64 %q1, %q2, 0;",
                "the modifier .bogus of mapa is not one it takes");
   refused_insn("getctarank with an unknown modifier",
                "getctarank.bogus.u64 %r1, %q2;",
                "the modifier .bogus of getctarank is not one it takes");
   refused_insn("mapa with a repeated type", "mapa.u64.u64 %q1, %q2, 0;",
                "mapa names 2 types: it takes one, .u32 or .u64");
   refused_insn("mapa with two types", "mapa.u32.u64 %r1, %q2, 0;",
                "mapa names 2 types: it takes one, .u32 or .u64");
   refused_insn("mapa with two operands", "mapa.u64 %q1, %q2;",
                "takes 3 operands");
   ralloc_free(ctx);
}

/*
 * The qualifiers of a state space on ld, st, atom and red.  .shared::cluster
 * names the shared window of the cluster; a cluster here is one block, so the
 * window is the block's own memory and the form is taken from sm_90, where it
 * exists; below it the refusal names the target.  That is right only while no
 * cluster of more than one block can be made: test_cluster_contract holds
 * that side, and the driver library's tests (tests/libcuda/kernel_launch_test.c)
 * hold the launch.  .shared::cta is the block's own memory, the same as
 * .shared.  A word that names no form of the instruction is refused, never
 * read and dropped; the cache operators and the eviction hints are hints that
 * change no value and are taken.
 */
/*
 * The contract of the cluster of one block: the form above is right only
 * while a kernel cannot ask for a cluster of more than one block.  This is the
 * compiler's half: .reqnctapercluster above 1 is refused (the driver
 * library's half is in tests/libcuda/kernel_launch_test.c).  If this check
 * fails because the directive is accepted, ld, st, atom and red read
 * .shared::cluster as the block's own memory (middle/memsem.c,
 * ptx_nir_cluster_space_ok) and that is now wrong: build the window of the
 * cluster first.
 */
static void
test_cluster_contract(void)
{
   static const char *const sizes[] = { "2, 1, 1", "1, 2, 1", "1, 1, 2", "4, 2, 1" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(sizes); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(ctx, ".visible .entry k() .reqnctapercluster %s\n{\n\tret;\n}\n", sizes[i]);

      refused("a cluster of more than one block is refused (the contract of .shared::cluster)", body, "k",
              "this device runs one block per cluster");
      ralloc_free(ctx);
   }
}

static void
test_space_qualifiers(void)
{
   static const char *const targets[] = { ".target sm_75", ".target sm_80", ".target sm_90", ".target sm_120" };
   static const char *const forms[] = {
      "ld.shared::cluster.b32 %r1, [%q1];", "st.shared::cluster.b32 [%q1], %r1;",
      "atom.shared::cluster.add.u32 %r1, [%q1], %r2;", "red.shared::cluster.add.u32 [%q1], %r2;",
      "ld.relaxed.cluster.shared::cluster.b32 %r1, [%q1];",
   };
   /* the forms that are taken: the block's own shared memory (a shared address), and the hints on a global one */
   static const char *const shared_forms[] = {
      "ld.shared::cta.b32 %r1, [%q1];", "st.shared::cta.b32 [%q1], %r1;",
      "atom.shared::cta.add.u32 %r1, [%q1], %r2;", "red.shared::cta.add.u32 [%q1], %r2;",
      "ld.shared.b32 %r1, [%q1];",
   };
   static const char *const global_forms[] = {
      "ld.global.cg.b32 %r1, [%q1];", "ld.global.L1::no_allocate.b32 %r1, [%q1];",
      "st.global.wt.b32 [%q1], %r1;", "ld.param::entry.u64 %q2, [p];", "ld.global.nc.v2.u32 {%r1, %r2}, [%q1];",
      "ld.relaxed.gpu.global.b32 %r1, [%q1];",
   };
   static const char *const dropped_forms[] = {
      "ld.global.nosuchword.b32 %r1, [%q1];", "st.global.cluster::cta.b32 [%q1], %r1;",
      "ld.shared::cta::cta.b32 %r1, [%q1];", "ld.global::cta.b32 %r1, [%q1];",
      "ld.gpu.global.b32 %r1, [%q1];", "st.sys.global.b32 [%q1], %r1;", "ld.global.cluster.b32 %r1, [%q1];",
   };
   unsigned t, i;

   for (t = 0; t < ARRAY_SIZE(targets); t++) {
      for (i = 0; i < ARRAY_SIZE(forms); i++) {
         bool below = t < 2; /* sm_75, sm_80: the form does not exist */
         void *ctx = ralloc_context(NULL);
         char *name = ralloc_asprintf(ctx, "%s on %s", forms[i], targets[t]);

         if (below) {
            refused_insn_on(targets[t], name, forms[i], "needs a target of sm_90 or higher, and the module targets");
         } else {
            char *body = ralloc_asprintf(
               ctx, "%s\n.visible .entry k()\n{\n\t.reg .b64 %%q<3>;\n\t.reg .b32 %%r<3>;\n"
                    "\t.shared .align 4 .b32 sm[4];\n\tmov.u64 %%q1, sm;\n\t%s\n\tret;\n}\n",
               targets[t], forms[i]);

            check(accepted(ctx, name, body, "k") != NULL,
                  "the window of a cluster of one block is the block's own memory, from sm_90", "%s", name);
         }
         ralloc_free(ctx);
      }
   }
   for (i = 0; i < ARRAY_SIZE(shared_forms) + ARRAY_SIZE(global_forms); i++) {
      void *ctx = ralloc_context(NULL);
      bool shared = i < ARRAY_SIZE(shared_forms);
      const char *insn = shared ? shared_forms[i] : global_forms[i - ARRAY_SIZE(shared_forms)];
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%q<3>;\n\t.reg .b32 %%r<3>;\n"
              "\t.shared .align 8 .b32 sm[4];\n"
              "\t%s\n\t%s\n\tret;\n}\n",
         shared ? "mov.u64 %q1, sm;" : "ld.param.u64 %q1, [p];\n\tcvta.to.global.u64 %q1, %q1;", insn);

      check(accepted(ctx, insn, body, "k") != NULL, "an own-block or hint qualifier is a form", "%s", insn);
      ralloc_free(ctx);
   }
   for (i = 0; i < ARRAY_SIZE(dropped_forms); i++)
      refused_insn(dropped_forms[i], dropped_forms[i], i < 4 ? "is not a form of the instruction" : "is not a form by itself");
}

/* %smid: the index of the multiprocessor, the system value of the hardware. */
static void
test_smid(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s = accepted(ctx, "%smid lowers",
                            ".visible .entry k(.param .u64 p)\n{\n"
                            "\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<2>;\n"
                            "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %smid;\n"
                            "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n", "k");

   check(s && count_intr(s, nir_intrinsic_load_sm_id_nv) == 1,
         "%smid is the system value of the multiprocessor", "");
   refused("%smid has no second component", ".visible .entry k()\n{\n"
           "\t.reg .b32 %r<2>;\n\tmov.u32 %r1, %smid.y;\n\tret;\n}\n", "k",
           "does not exist");
   ralloc_free(ctx);
}

void
run_cluster(void)
{
   test_space_qualifiers();
   test_cluster_contract();
   test_cluster_target();
   test_cluster_registers();
   test_cluster_directive();
   test_cluster_barrier();
   test_cluster_mapa();
   test_smid();
}
