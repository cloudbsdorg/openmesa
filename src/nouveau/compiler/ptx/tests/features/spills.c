/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/spills.c: the feature test of libnvptx: a pointer kept in memory.
 * The state space of a pointer stored in a slot of the stack or in the
 * .param object of a call is known where the slot was written, and where
 * the control flow joins (a label, a guard, a loop, the second ret of a
 * function) the ways must agree on it: a load through a slot on which two
 * ways disagree is refused, and never lowered to the space of one of them.
 * The shapes are the ones clang writes at -O0 for a pointer that is shared
 * on one path and global on the other.
 */

#include "features_test.h"

/* The text every case starts with: a shared and a global object, a slot. */
#define SPILL_HEAD                                                           \
   ".shared .align 4 .b32 sh[32];\n"                                         \
   ".visible .entry k(.param .u64 p, .param .u32 c)\n{\n"                    \
   "\t.reg .pred %p<2>;\n\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<8>;\n"          \
   "\t.local .align 8 .b8 depot[16];\n"                                      \
   "\tld.param.u64 %rd1, [p];\n\tcvta.to.global.u64 %rd1, %rd1;\n"           \
   "\tld.param.u32 %r1, [c];\n\tsetp.eq.u32 %p1, %r1, 0;\n"                  \
   "\tmov.u64 %rd2, depot;\n\tcvta.local.u64 %rd3, %rd2;\n"                  \
   "\tmov.u64 %rd5, sh;\n\tmov.u64 %rd6, %rd1;\n"

#define SPILL_TAIL                                                           \
   "\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n"

#define TWO_WAYS "an address that comes from a table or from a parameter of the kernel (or of a local object)"

/* One load of the data through the slot, in the space the case expects. */
static void
check_load(void *ctx, const char *name, const char *body,
           nir_intrinsic_op load_op)
{
   nir_shader *s = accepted(ctx, name, body, "k");

   check(s && count_intr(s, load_op) == 1,
         "the load goes to the space the slot holds", "%s", name);
}

static void
test_controls(void)
{
   void *ctx = ralloc_context(NULL);

   check_load(ctx, "a pointer stored and loaded back in a line is its space",
              SPILL_HEAD
              "\tst.b64 [%rd3], %rd5;\n\tld.b64 %rd4, [%rd3];\n"
              "\tld.u32 %r2, [%rd4];\n" SPILL_TAIL,
              nir_intrinsic_load_shared);
   check_load(ctx, "two ways that store the same space keep it",
              SPILL_HEAD
              "\t@%p1 bra $Lelse;\n"
              "\tst.b64 [%rd3], %rd6;\n\tbra $Ldone;\n"
              "$Lelse:\n\tst.b64 [%rd3], %rd6;\n"
              "$Ldone:\n\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n"
              SPILL_TAIL,
              nir_intrinsic_load_global);
   check_load(ctx, "a loop that stores the space the slot has keeps it",
              SPILL_HEAD
              "\tst.b64 [%rd3], %rd6;\n"
              "$Lloop:\n\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n"
              "\tst.b64 [%rd3], %rd6;\n\t@%p1 bra $Lloop;\n" SPILL_TAIL,
              nir_intrinsic_load_global);
   ralloc_free(ctx);
}

/* if (c) q = shared; else q = global; *q: the join. */
static void
test_join(void)
{
   void *ctx = ralloc_context(NULL);

   refused("a slot stored with two spaces on two ways is refused at the load",
           SPILL_HEAD
           "\t@%p1 bra $Lelse;\n"
           "\tst.b64 [%rd3], %rd5;\n\tbra $Ldone;\n"
           "$Lelse:\n\tst.b64 [%rd3], %rd6;\n"
           "$Ldone:\n\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n"
           SPILL_TAIL, "k", TWO_WAYS);
   /* the way that does not store reads what the frame held before: nothing is known of it, the other way gives the space */
   check_load(ctx, "a slot stored on one way only has the space of that store",
              SPILL_HEAD
              "\t@%p1 bra $Ldone;\n"
              "\tst.b64 [%rd3], %rd5;\n"
              "$Ldone:\n\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n"
              SPILL_TAIL, nir_intrinsic_load_shared);
   ralloc_free(ctx);
}

/* The slots are read two at a time by a vector load: the second one differs. */
static void
test_vector(void)
{
   void *ctx = ralloc_context(NULL);
   static const char two_slots[] =
      "\t@%p1 bra $Lelse;\n"
      "\tst.b64 [%rd3], %rd6;\n\tst.b64 [%rd3+8], %rd5;\n\tbra $Ldone;\n"
      "$Lelse:\n\tst.b64 [%rd3], %rd6;\n\tst.b64 [%rd3+8], %rd6;\n"
      "$Ldone:\n\tld.v2.b64 {%rd4, %rd7}, [%rd3];\n";

   refused("a vector load of slots that differ in the second is refused there",
           ralloc_asprintf(ctx, "%s%s%s%s", SPILL_HEAD, two_slots,
                           "\tld.u32 %r2, [%rd7];\n", SPILL_TAIL),
           "k", "an address that comes from a table or from a parameter of the kernel (or of a local object)");
   check_load(ctx, "the first slot of that vector load keeps the space",
              ralloc_asprintf(ctx, "%s%s%s%s", SPILL_HEAD, two_slots,
                              "\tld.u32 %r2, [%rd4];\n", SPILL_TAIL),
              nir_intrinsic_load_global);
   ralloc_free(ctx);
}

/* A slot in conflict is a slot again once it is stored to. */
static void
test_overwrite(void)
{
   void *ctx = ralloc_context(NULL);

   /* a slot that holds two spaces on two ways stays so: the kinds are flow-insensitive */
   refused("a slot stored after the join keeps the two spaces it held",
           SPILL_HEAD
           "\t@%p1 bra $Lelse;\n"
           "\tst.b64 [%rd3], %rd5;\n\tbra $Ldone;\n"
           "$Lelse:\n\tst.b64 [%rd3], %rd6;\n"
           "$Ldone:\n\tst.b64 [%rd3], %rd6;\n"
           "\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n" SPILL_TAIL,
           "k", TWO_WAYS);
   ralloc_free(ctx);
}

/* The second store of the slot has a guard. */
static void
test_guard(void)
{
   refused("a store under a guard that changes the space is refused at the load",
           SPILL_HEAD
           "\tst.b64 [%rd3], %rd6;\n\t@%p1 st.b64 [%rd3], %rd5;\n"
           "\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n" SPILL_TAIL,
           "k", TWO_WAYS);
}

/* A loop changes the slot before the jump back. */
static void
test_loop(void)
{
   refused("a loop that changes the space of the slot is refused at the jump back",
           SPILL_HEAD
           "\tst.b64 [%rd3], %rd6;\n"
           "$Lloop:\n\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n"
           "\tst.b64 [%rd3], %rd5;\n\t@%p1 bra $Lloop;\n" SPILL_TAIL,
           "k", "an address that comes from a table or from a parameter of the kernel (or of a local object)");
}

/* A guarded store of another space just before the jump back. */
static void
test_loop_guarded(void)
{
   refused("a loop whose slot is in conflict at the jump back says so",
           SPILL_HEAD
           "\tst.b64 [%rd3], %rd6;\n"
           "$Lloop:\n\tld.b64 %rd4, [%rd3];\n\tld.u32 %r2, [%rd4];\n"
           "\t@%p1 st.b64 [%rd3], %rd5;\n\t@%p1 bra $Lloop;\n" SPILL_TAIL,
           "k", "an address that comes from a table or from a parameter of the kernel (or of a local object)");
}

/* A function returns one of two pointers by two st.param and ret paths. */
static void
test_two_returns(void)
{
   void *ctx = ralloc_context(NULL);
   static const char callee[] =
      ".visible .func (.param .b64 rv) g(.param .u32 gc)\n{\n"
      "\t.reg .pred %p<2>;\n\t.reg .b32 %r<2>;\n\t.reg .b64 %rd<4>;\n"
      "\tld.param.u32 %r1, [gc];\n\tsetp.eq.u32 %p1, %r1, 0;\n"
      "\tmov.u64 %rd1, sh;\n\tmov.u64 %rd3, 0;\n\tcvta.to.global.u64 %rd2, %rd3;\n"
      "\t@%p1 bra $L1;\n"
      "\tst.param.b64 [rv], %rd1;\n\tret;\n"
      "$L1:\n\tst.param.b64 [rv], %rd2;\n\tret;\n}\n";
#define CALLER(fn)                                                        \
      ".visible .entry k(.param .u64 p, .param .u32 c)\n{\n"                \
      "\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<8>;\n"                          \
      "\t.param .b64 rv;\n\t.param .u32 gc;\n"                             \
      "\tld.param.u64 %rd1, [p];\n\tcvta.to.global.u64 %rd1, %rd1;\n"      \
      "\tld.param.u32 %r1, [c];\n\tst.param.u32 [gc], %r1;\n"              \
      "\tcall.uni (rv), " fn ", (gc);\n"                                    \
      "\tld.param.b64 %rd4, [rv];\n\tld.u32 %r2, [%rd4];\n" SPILL_TAIL
   static const char caller_head[] = CALLER("g");
   static const char caller_f[] = CALLER("f");
   static const char same_callee[] =
      ".visible .func (.param .b64 rv) g(.param .u32 gc)\n{\n"
      "\t.reg .pred %p<2>;\n\t.reg .b32 %r<2>;\n\t.reg .b64 %rd<4>;\n"
      "\tld.param.u32 %r1, [gc];\n\tsetp.eq.u32 %p1, %r1, 0;\n"
      "\tmov.u64 %rd3, 0;\n\tcvta.to.global.u64 %rd2, %rd3;\n"
      "\t@%p1 bra $L1;\n"
      "\tst.param.b64 [rv], %rd2;\n\tret;\n"
      "$L1:\n\tst.param.b64 [rv], %rd2;\n\tret;\n}\n";
   /* f: calls g and returns the pointer it got by two rets. */
   static const char nested_mid[] =
      ".visible .func (.param .b64 rv2) f(.param .u32 gc2)\n{\n"
      "\t.reg .pred %p<2>;\n\t.reg .b32 %r<3>;\n\t.reg .b64 %rd<3>;\n"
      "\t.param .b64 rv;\n\t.param .u32 gc;\n"
      "\tld.param.u32 %r1, [gc2];\n\tst.param.u32 [gc], %r1;\n"
      "\tcall.uni (rv), g, (gc);\n\tld.param.b64 %rd1, [rv];\n"
      "\tsetp.eq.u32 %p1, %r1, 0;\n\t@%p1 bra $L2;\n"
      "\tst.param.b64 [rv2], %rd1;\n\tret;\n"
      "$L2:\n\tst.param.b64 [rv2], %rd1;\n\tret;\n}\n";
   char *both = ralloc_asprintf(ctx, ".shared .align 4 .b32 sh[32];\n%s%s",
                                callee, caller_head);
   char *same = ralloc_asprintf(ctx, ".shared .align 4 .b32 sh[32];\n%s%s",
                                same_callee, caller_head);

   refused("a pointer returned in two spaces by two rets is refused at the load",
           both, "k", TWO_WAYS);
   /* One level deeper: f calls g, and f returns what g returned by two rets. */
   refused("a pointer that a callee returns in two spaces stays in conflict in "
           "its caller",
           ralloc_asprintf(ctx, ".shared .align 4 .b32 sh[32];\n%s%s%s", callee,
                           nested_mid, caller_f),
           "k", TWO_WAYS);
   check_load(ctx, "a pointer that a callee returns in one space is that space "
              "in its caller",
              ralloc_asprintf(ctx, ".shared .align 4 .b32 sh[32];\n%s%s%s",
                              same_callee, nested_mid, caller_f),
              nir_intrinsic_load_global);
   check_load(ctx, "a pointer returned in one space by two rets keeps it", same,
              nir_intrinsic_load_global);
   ralloc_free(ctx);
}

/*
 * .maxnreg below the budget of the block cannot be kept (NAK takes the
 * budget from the size of the block alone): it is refused, naming the budget.
 * A cap at or above the budget changes nothing and is accepted.  The budget
 * is 65536 registers over the threads (rounded up to 128), in multiples of 8,
 * at most 255.
 */
static void
test_maxnreg(void)
{
   static const struct {
      const char *directives;
      bool accepted;
      const char *msg;
   } cases[] = {
      { ".maxnreg 40", false, "gives a kernel the 64 its block size allows" },
      { ".maxnreg 63", false, "the 64 its block size allows" },
      { ".maxnreg 64", true, NULL },
      { ".maxnreg 255", true, NULL },
      { ".maxntid 128, 1, 1 .maxnreg 200", false, "the 255 its block size allows" },
      { ".maxntid 256, 1, 1 .maxnreg 100", false, "the 255 its block size allows" },
      { ".maxntid 512, 1, 1 .maxnreg 100", false, "the 128 its block size allows" },
      { ".reqntid 1024, 1, 1 .maxnreg 64", true, NULL },
      { ".reqntid 1024, 1, 1 .maxnreg 56", false, "the 64 its block size allows" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k() %s\n{\n\tret;\n}\n", cases[i].directives);

      if (cases[i].accepted)
         check(accepted(ctx, cases[i].directives, body, "k") != NULL,
               ".maxnreg at or above the budget is accepted", "%s", cases[i].directives);
      else
         refused(cases[i].directives, body, "k", cases[i].msg);
      ralloc_free(ctx);
   }
}

void
run_spills(void)
{
   test_maxnreg();
   test_controls();
   test_join();
   test_vector();
   test_overwrite();
   test_guard();
   test_loop();
   test_loop_guarded();
   test_two_returns();
}
