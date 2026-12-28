/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/joins.c: the feature test of libnvptx: the state space of an
 * address at the joins of the control flow.  A generic access takes the space
 * from the register; a register that two ways into a label give two spaces
 * has none there, and a jump back that changes the space the code after the
 * label took is refused.
 */

#include "features_test.h"

/* A kernel: a shared array, a global pointer in %rd1 and the body. */
static char *
join_kernel(void *ctx, const char *body)
{
   return ralloc_asprintf(
      ctx, ".shared .align 4 .b32 sh[32];\n"
           ".visible .entry k(.param .u64 p, .param .u32 c)\n{\n"
           "\t.reg .pred %%p<2>;\n\t.reg .b32 %%r<4>;\n\t.reg .b64 %%rd<4>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tcvta.to.global.u64 %%rd1, %%rd1;\n"
           "\tld.param.u32 %%r1, [c];\n\tsetp.eq.u32 %%p1, %%r1, 0;\n%s"
           "\tst.global.u32 [%%rd1], %%r2;\n\tret;\n}\n", body);
}

static void
test_join_agree(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   /* Both ways give the global space: the load is a global load. */
   s = accepted(ctx, "two ways with the same space lower",
                join_kernel(ctx, "\t@%p1 bra L1;\n\tmov.u64 %rd2, %rd1;\n"
                            "\tbra L2;\nL1:\n\tadd.u64 %rd2, %rd1, 4;\n"
                            "L2:\n\tld.u32 %r2, [%rd2];\n"), "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 1 &&
            count_intr(s, nir_intrinsic_load_shared) == 0,
         "two ways with the global space give a global access", "");

   /* No way knows the space of the register: a plain pointer, global. */
   s = accepted(ctx, "an address of no known space on every way is a plain pointer",
                join_kernel(ctx, "\tld.global.u64 %rd2, [%rd1+8];\n\t@%p1 bra L1;\n"
                            "\tld.global.u64 %rd2, [%rd1+16];\nL1:\n"
                            "\tld.u32 %r2, [%rd2];\n"), "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 3,
         "a loaded pointer is dereferenced as a global pointer", "");

   /* The space of a jump alone is the space of the label after a jump. */
   s = accepted(ctx, "the space of a jump reaches its label",
                join_kernel(ctx, "\tmov.u64 %rd2, sh;\n\tbra L1;\nL1:\n"
                            "\tld.u32 %r2, [%rd2];\n"), "k");
   check(s && count_intr(s, nir_intrinsic_load_shared) == 1,
         "the space a jump carries is the space at its label", "");
   ralloc_free(ctx);
}

static void
test_join_disagree(void)
{
   void *ctx = ralloc_context(NULL);

   refused("two ways with two spaces are refused at the access",
           join_kernel(ctx, "\t@%p1 bra L1;\n\tmov.u64 %rd2, sh;\n"
                       "\tbra L2;\nL1:\n\tmov.u64 %rd2, %rd1;\nL2:\n"
                       "\tld.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("the fall through and a jump with two spaces are refused",
           join_kernel(ctx, "\tmov.u64 %rd2, sh;\n\t@%p1 bra L1;\n"
                       "\tmov.u64 %rd2, %rd1;\nL1:\n"
                       "\tld.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   /* A way that knows nothing about the register is a way that may hold a
    * pointer of any space (a value loaded from memory). */
   refused("a way of unknown space against a way of known space is refused",
           join_kernel(ctx, "\tmov.u64 %rd2, sh;\n\t@%p1 bra L1;\n"
                       "\tld.global.u64 %rd2, [%rd1+8];\nL1:\n"
                       "\tld.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   /* a loaded pointer and a copy of a pointer are both plain pointers: global */
   accepted(ctx, "a fall through of a loaded pointer against a jump lowers",
            join_kernel(ctx, "\tld.global.u64 %rd2, [%rd1+8];\n\t@%p1 bra L1;\n"
                        "\tmov.u64 %rd2, %rd1;\nL1:\n"
                        "\tld.u32 %r2, [%rd2];\n"), "k");
   /* Two jumps and no fall through: the label has the two spaces. */
   refused("two jumps with two spaces are refused",
           join_kernel(ctx, "\tmov.u64 %rd2, sh;\n\t@%p1 bra L1;\n"
                       "\tmov.u64 %rd2, %rd1;\n\tbra L2;\nL1:\n"
                       "\tmov.u64 %rd3, %rd2;\n\tbra L3;\nL2:\n"
                       "\tmov.u64 %rd3, %rd2;\nL3:\n"
                       "\tld.u32 %r2, [%rd3];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   /* A register in conflict at one label stays in conflict at the next. */
   refused("a conflict goes through a second label",
           join_kernel(ctx, "\t@%p1 bra L1;\n\tmov.u64 %rd2, sh;\n"
                       "\tbra L2;\nL1:\n\tmov.u64 %rd2, %rd1;\nL2:\n"
                       "\tbra L3;\nL3:\n\tld.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("a jump table with two spaces is refused",
           join_kernel(ctx, "$ts: .branchtargets $L0, $L1;\n"
                       "\tmov.u64 %rd2, sh;\n\tbrx.idx %r1, $ts;\n"
                       "\tmov.u64 %rd2, %rd1;\n$L0:\n$L1:\n"
                       "\tld.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   /* A copy of an address in conflict, and its sum, are in conflict. */
   refused("a copy of an address in conflict is refused",
           join_kernel(ctx, "\t@%p1 bra L1;\n\tmov.u64 %rd2, sh;\n"
                       "\tbra L2;\nL1:\n\tmov.u64 %rd2, %rd1;\nL2:\n"
                       "\tmov.u64 %rd3, %rd2;\n\tld.u32 %r2, [%rd3];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("the sum with an address in conflict is refused",
           join_kernel(ctx, "\t@%p1 bra L1;\n\tmov.u64 %rd2, sh;\n"
                       "\tbra L2;\nL1:\n\tmov.u64 %rd2, %rd1;\nL2:\n"
                       "\tadd.u64 %rd3, %rd2, %rd1;\n"
                       "\tld.u32 %r2, [%rd3];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   /* A write under a guard leaves the register with two spaces. */
   refused("a guarded write that changes the space is refused",
           join_kernel(ctx, "\tmov.u64 %rd2, %rd1;\n\t@%p1 mov.u64 %rd2, sh;\n"
                       "\tld.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("the sum of two addresses of two spaces is refused",
           join_kernel(ctx, "\tmov.u64 %rd2, %rd1;\n\tmov.u64 %rd3, sh;\n"
                       "\tadd.u64 %rd2, %rd2, %rd3;\n"
                       "\tld.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("a jump back with a register of two spaces says so",
           join_kernel(ctx, "\tmov.u64 %rd2, sh;\nL1:\n\tld.u32 %r2, [%rd2];\n"
                       "\t@%p1 mov.u64 %rd2, %rd1;\n\t@%p1 bra L1;\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("the difference of an address in conflict is refused",
           join_kernel(ctx, "\t@%p1 bra L1;\n\tmov.u64 %rd2, sh;\n"
                       "\tbra L2;\nL1:\n\tmov.u64 %rd2, %rd1;\nL2:\n"
                       "\tsub.u64 %rd3, %rd2, 4;\n"
                       "\tld.u32 %r2, [%rd3];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("a jump back that loses the space is refused",
           join_kernel(ctx, "\tmov.u64 %rd2, sh;\nL1:\n\tld.u32 %r2, [%rd2];\n"
                       "\tld.global.u64 %rd2, [%rd1+8];\n\t@%p1 bra L1;\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   refused("a jump back that changes the space is refused",
           join_kernel(ctx, "\tmov.u64 %rd2, sh;\nL1:\n\tld.u32 %r2, [%rd2];\n"
                       "\tmov.u64 %rd2, %rd1;\n\t@%p1 bra L1;\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   ralloc_free(ctx);
}

static void
test_join_loop(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = accepted(ctx, "a loop that keeps the space lowers",
                join_kernel(ctx, "\tmov.u64 %rd2, %rd1;\nL1:\n"
                            "\tld.u32 %r2, [%rd2];\n\tadd.u64 %rd2, %rd2, 4;\n"
                            "\t@%p1 bra L1;\n"), "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 1 &&
            count_intr(s, nir_intrinsic_load_shared) == 0,
         "a loop that adds to a global pointer keeps the global space", "");

   /* A write of a register to itself keeps the space it read. */
   s = accepted(ctx, "a copy of a register to itself lowers",
                join_kernel(ctx, "\tmov.u64 %rd2, sh;\n\tmov.u64 %rd2, %rd2;\n"
                            "\tld.u32 %r2, [%rd2];\n"), "k");
   check(s && count_intr(s, nir_intrinsic_load_shared) == 1,
         "mov of a register to itself keeps its space", "");

   /* A guarded write that keeps the space keeps it. */
   s = accepted(ctx, "a guarded write that keeps the space lowers",
                join_kernel(ctx, "\tmov.u64 %rd2, %rd1;\n"
                            "\t@%p1 add.u64 %rd2, %rd2, 4;\n"
                            "\tld.u32 %r2, [%rd2];\n"), "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 1,
         "a guarded add to a global pointer keeps the global space", "");

   /* The way out the message names: the space written on the instruction. */
   refused("an access that names the space of one way is refused after a conflict",
           join_kernel(ctx, "\t@%p1 bra L1;\n\tmov.u64 %rd2, sh;\n"
                       "\tbra L2;\nL1:\n\tmov.u64 %rd2, %rd1;\nL2:\n"
                       "\tld.global.u32 %r2, [%rd2];\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");

   /* A label that only a jump back reaches keeps the space it was written with. */
   s = accepted(ctx, "a label reached only by a jump back lowers",
                join_kernel(ctx, "\tmov.u64 %rd2, %rd1;\n\tbra L2;\nL1:\n"
                            "\tld.u32 %r2, [%rd2];\n\tbra L3;\nL2:\n"
                            "\t@%p1 bra L1;\nL3:\n"), "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 1,
         "a label reached only by a jump back keeps the space of the code "
         "above it", "");
   refused("a jump back that changes the space of such a label is refused",
           join_kernel(ctx, "\tmov.u64 %rd2, %rd1;\n\tbra L2;\nL1:\n"
                       "\tld.u32 %r2, [%rd2];\n\tbra L3;\nL2:\n"
                       "\tmov.u64 %rd2, sh;\n\t@%p1 bra L1;\nL3:\n"), "k",
           "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   ralloc_free(ctx);
}

/* The labels of a function are its own: a callee with the label of its caller. */
static void
test_join_call(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = accepted(
      ctx, "a callee with a label of the caller lowers",
      ".shared .align 4 .b32 sh[32];\n"
      ".visible .func (.param .b32 func_retval0) g(.param .b32 g_param_0)\n{\n"
      "\t.reg .pred %p<2>;\n\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<3>;\n"
      "\tld.param.b32 %r1, [g_param_0];\n\tmov.u64 %rd1, sh;\n"
      "\tsetp.eq.u32 %p1, %r1, 0;\n\t@%p1 bra L1;\n\tmov.u64 %rd1, sh;\n"
      "L1:\n\tld.u32 %r2, [%rd1];\n\tst.param.b32 [func_retval0], %r2;\n"
      "\tret;\n}\n"
      ".visible .entry k(.param .u64 p, .param .u32 c)\n{\n"
      "\t.reg .pred %p<2>;\n\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<4>;\n"
      "\tld.param.u64 %rd1, [p];\n\tcvta.to.global.u64 %rd1, %rd1;\n"
      "\tld.param.u32 %r1, [c];\n\tsetp.eq.u32 %p1, %r1, 0;\n"
      "\tmov.u64 %rd2, %rd1;\n\t@%p1 bra L1;\n\tmov.u64 %rd2, %rd1;\n"
      "L1:\n\tld.u32 %r2, [%rd2];\n"
      "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
      "\tst.param.b32 [param0], %r2;\n"
      "\tcall.uni (retval0), g, (param0);\n"
      "\tld.param.b32 %r3, [retval0];\n\t}\n"
      "\tst.global.u32 [%rd1], %r3;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 1 &&
            count_intr(s, nir_intrinsic_load_shared) == 1,
         "the callee reads shared and the caller global, each by its own "
         "labels", "");
   ralloc_free(ctx);
}

/* CloudBSD fork: only a value that reaches a read constrains the back edge. */
static void
test_live_loop(void)
{
   static const struct {
      const char *name, *body, *error;
   } cases[] = {
      { "overwrite before every use",
        "mov.u64 %rd2, %rd1; L: ld.global.u64 %rd2, [%rd1]; ld.u32 %r2, [%rd2]; @%p1 bra L;",
        NULL },
      { "early exit reads the incoming pointer",
        "mov.u64 %rd2, %rd1; L: @%p1 bra E; ld.global.u64 %rd2, [%rd1]; "
        "ld.u32 %r2, [%rd2]; bra L; E: ld.u32 %r2, [%rd2];",
        "jump back" },
      { "guard can skip the overwrite",
        "mov.u64 %rd2, %rd1; L: @%p1 ld.global.u64 %rd2, [%rd1]; ld.u32 %r2, [%rd2]; @%p1 bra L;",
        "space" },
      { "a table of three targets, the pointer is written before it is read",
        "mov.u64 %rd2, %rd1; T: .branchtargets E, E, L; L: ld.global.u64 %rd2, [%rd1]; "
        "ld.u32 %r2, [%rd2]; add.u32 %r1, %r1, 1; brx.idx %r1, T; E: mov.u32 %r3, 1;",
        NULL },
      { "a table of three targets, the third reads the incoming pointer",
        "mov.u64 %rd2, %rd1; T: .branchtargets E, E, L; L: ld.u32 %r2, [%rd2]; "
        "ld.global.u64 %rd2, [%rd1]; add.u32 %r1, %r1, 1; brx.idx %r1, T; E: mov.u32 %r3, 1;",
        "jump back" },
      { "a guard reads the register that the loop writes",
        "mov.u64 %rd2, %rd1; L: ld.global.u64 %rd2, [%rd1]; ld.u32 %r2, [%rd2]; "
        "setp.ne.u32 %p1, %r2, 0; @%p1 bra L;",
        NULL },
   };
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char *src = join_kernel(ctx, cases[i].body);

      if (cases[i].error) {
         refused(cases[i].name, src, "k", cases[i].error);
      } else {
         nir_shader *s = accepted(ctx, cases[i].name, src, "k");
         check(s && count_intr(s, nir_intrinsic_load_global) == 2,
               "the loop loads the pointer and its value", "%s", cases[i].name);
      }
   }
   ralloc_free(ctx);
}

/*
 * CloudBSD fork: only an address has a space to keep at a loop.  A register
 * that holds data written in two ways (a pointer before the loop, a number in
 * it) is no constraint when no access goes through it, and is one when one does.
 */
static void
test_address_use(void)
{
   static const struct {
      const char *name, *body, *error;
   } cases[] = {
      { "data written two ways in a loop",
        "mov.u64 %rd2, %rd1; L: cvt.u32.u64 %r2, %rd2; cvt.u64.u32 %rd2, %r1; @%p1 bra L;",
        NULL },
      { "data that a conversion narrows is no address",
        "mov.u64 %rd2, %rd1; L: cvt.u32.u64 %r2, %rd2; add.u64 %rd3, %rd1, %rd2; "
        "cvt.u64.u32 %rd2, %r1; @%p1 bra L;",
        NULL },
      { "the same register used as an address",
        "mov.u64 %rd2, %rd1; L: ld.u32 %r2, [%rd2]; cvt.u64.u32 %rd2, %r1; @%p1 bra L;",
        "jump back" },
      { "the same register added to an address",
        "mov.u64 %rd2, %rd1; L: add.u64 %rd3, %rd2, 4; ld.u32 %r2, [%rd3]; "
        "cvt.u64.u32 %rd2, %r1; @%p1 bra L;",
        "jump back" },
      /* an add of two registers: either may be the pointer, so both count as addresses (addruse.c) */
      { "an offset that is added to an address counts as an address",
        "mov.u64 %rd2, %rd1; L: add.u64 %rd3, %rd1, %rd2; ld.u32 %r2, [%rd3]; "
        "cvt.u64.u32 %rd2, %r1; @%p1 bra L;",
        "jump back" },
      { "the predicate of a selp is no address",
        "mov.u64 %rd2, %rd1; L: selp.b64 %rd3, %rd1, %rd2, %p1; "
        "ld.u32 %r2, [%rd3]; @%p1 bra L;",
        NULL },
      /* the register an atomic writes holds the old value: a number, not an address */
      { "the result register of an atomic is no address",
        "mov.u64 %rd2, %rd1; L: cvt.u32.u64 %r2, %rd2; atom.global.add.u64 %rd2, [%rd1], 1; @%p1 bra L;",
        NULL },
      { "the same register stored for a later read",
        "mov.u64 %rd2, %rd1; L: st.global.u64 [%rd1], %rd2; cvt.u64.u32 %rd2, %r1; @%p1 bra L;",
        "jump back" },
   };
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char *src = join_kernel(ctx, cases[i].body);

      if (cases[i].error)
         refused(cases[i].name, src, "k", cases[i].error);
      else
         accepted(ctx, cases[i].name, src, "k");
   }
   ralloc_free(ctx);
}

void
run_joins(void)
{
   test_join_agree();
   test_join_disagree();
   test_join_loop();
   test_live_loop();
   test_address_use();
   test_join_call();
}
