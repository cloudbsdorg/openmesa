/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cp_async.c: the feature test of libnvptx: the asynchronous copy.
 *
 * cp.async.cg.shared.global lowers to the copy intrinsic, with the shared and
 * global addresses, the descriptor pair, the valid-source predicate and the
 * size, level, prefetch and fill indices; cp.async.commit_group lowers to the
 * commit; cp.async.wait_group N and cp.async.wait_all lower to the wait, the
 * count clamped to 63, and wait_all also commits (SPEC.md 4 to 7).
 */

#include "features_test.h"

/* SPEC.md 4.4: the size field is 0 for 4 bytes, 1 for 8 and 2 for 16. */
#define SIZE_4 0
#define SIZE_16 2
/* SPEC.md 4.2: the cache level is 0 for cg and 1 for ca. */
#define LEVEL_CG 0
#define LEVEL_CA 1
/* SPEC.md 6: the largest count the wait's field holds. */
#define WAIT_MAX 63

static void
test_copy(void *ctx)
{
   nir_shader *s;
   nir_intrinsic_instr *c;

   s = accepted(ctx, "cp.async.cg lowers",
                ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
                "\t.shared .align 16 .b8 s[16];\n"
                "\tld.param.u64 %rd1, [p];\n\tmov.u64 %rd2, s;\n"
                "\tcp.async.cg.shared.global [%rd2], [%rd1], 16;\n"
                "\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_cp_async_nv) == 1,
         "cp.async.cg is one copy", "");
   if (s) {
      c = find_intr(s, nir_intrinsic_cp_async_nv, 0);
      check(c && nir_intrinsic_cp_size(c) == SIZE_16 &&
            nir_intrinsic_cp_level(c) == LEVEL_CG &&
            nir_intrinsic_cp_prefetch(c) == 0 &&
            nir_intrinsic_cp_fill(c) == 0 &&
            nir_intrinsic_cp_valid_invert(c) == 0 &&
            nir_intrinsic_cp_descriptor_present(c) == 0 &&
            nir_intrinsic_cp_shared_offset(c) == 0 &&
            nir_intrinsic_cp_global_offset(c) == 0,
            "the copy is 16 bytes at the cg level with the default fields", "");
      check(c && c->num_components == 0,
            "the copy has no destination", "");
   }

   s = accepted(ctx, "cp.async.ca lowers",
                ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
                "\t.shared .align 16 .b8 s[16];\n"
                "\tld.param.u64 %rd1, [p];\n\tmov.u64 %rd2, s;\n"
                "\tcp.async.ca.shared.global [%rd2], [%rd1], 4;\n"
                "\tret;\n}\n", "k");
   if (s) {
      c = find_intr(s, nir_intrinsic_cp_async_nv, 0);
      check(c && nir_intrinsic_cp_size(c) == SIZE_4 &&
            nir_intrinsic_cp_level(c) == LEVEL_CA,
            "cp.async.ca 4 is 4 bytes at the ca level", "");
   }
}

static void
test_group(void *ctx)
{
   nir_shader *s;
   nir_intrinsic_instr *w;

   s = accepted(ctx, "commit and wait lower",
                ".visible .entry k()\n{\n\tcp.async.commit_group;\n"
                "\tcp.async.wait_group 5;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_cp_async_commit_nv) == 1 &&
         count_intr(s, nir_intrinsic_cp_async_wait_nv) == 1,
         "commit_group and wait_group are one commit and one wait", "");
   if (s) {
      w = find_intr(s, nir_intrinsic_cp_async_wait_nv, 0);
      check(w && nir_intrinsic_cp_wait_count(w) == 5,
            "wait_group 5 keeps the count 5", "");
   }

   s = accepted(ctx, "wait_all lowers",
                ".visible .entry k()\n{\n\tcp.async.wait_all;\n\tret;\n}\n",
                "k");
   check(s && count_intr(s, nir_intrinsic_cp_async_commit_nv) == 1 &&
         count_intr(s, nir_intrinsic_cp_async_wait_nv) == 1,
         "wait_all is a commit and a wait", "");
   if (s) {
      w = find_intr(s, nir_intrinsic_cp_async_wait_nv, 0);
      check(w && nir_intrinsic_cp_wait_count(w) == 0,
            "wait_all waits for everything", "");
   }

   s = accepted(ctx, "wait_group above 63 is clamped",
                ".visible .entry k()\n{\n\tcp.async.wait_group 100;\n\tret;\n}\n",
                "k");
   if (s) {
      w = find_intr(s, nir_intrinsic_cp_async_wait_nv, 0);
      check(w && nir_intrinsic_cp_wait_count(w) == WAIT_MAX,
            "wait_group 100 is clamped to 63", "");
   }
}

static void
test_refusals(void)
{
   /* SPEC.md 4.4: cg exists only with 16 bytes. */
   refused("cp.async.cg needs 16 bytes",
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
           "\t.shared .align 16 .b8 s[16];\n"
           "\tld.param.u64 %rd1, [p];\n\tmov.u64 %rd2, s;\n"
           "\tcp.async.cg.shared.global [%rd2], [%rd1], 8;\n"
           "\tret;\n}\n", "k", "cp.async.cg needs 16 bytes");
   refused("cp.async's size is 4, 8 or 16",
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"
           "\t.shared .align 16 .b8 s[16];\n"
           "\tld.param.u64 %rd1, [p];\n\tmov.u64 %rd2, s;\n"
           "\tcp.async.ca.shared.global [%rd2], [%rd1], 12;\n"
           "\tret;\n}\n", "k", "is not 4, 8 or 16");
   refused("the wait count must be an immediate",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tcp.async.wait_group %r1;\n\tret;\n}\n", "k",
           "must be an immediate");
}

static void
test_cp_async(void)
{
   void *ctx = ralloc_context(NULL);

   test_copy(ctx);
   test_group(ctx);
   test_refusals();

   ralloc_free(ctx);
}

void
run_cp_async(void)
{
   test_cp_async();
}
