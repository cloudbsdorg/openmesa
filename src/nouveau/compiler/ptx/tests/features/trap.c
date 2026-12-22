/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/trap.c: the feature test of libnvptx: trap and brkpt.
 *
 * trap lowers to the trap intrinsic and a tail: the block that holds it
 * branches to itself.  brkpt lowers to the same intrinsic and
 * the code after it continues, with no tail.  A trap guarded by a PTX
 * predicate keeps its guard around the trap and is never a guarded trap.
 */

#include "features_test.h"

/* The block of the nth trap is the header of a loop: the tail. */
static bool
trap_in_loop(nir_shader *s, unsigned nth)
{
   nir_intrinsic_instr *t = find_intr(s, nir_intrinsic_trap_nv, nth);
   nir_block *b = t ? t->instr.block : NULL;

   return b && b->cf_node.parent &&
          b->cf_node.parent->type == nir_cf_node_loop;
}

/* Does a block of the kernel branch on a condition (two successors)? */
static bool
has_conditional_branch(nir_shader *s)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);

   nir_foreach_block(b, impl) {
      if (b->successors[0] && b->successors[1])
         return true;
   }
   return false;
}

/*
 * Does the block of the nth trap go on after the trap, and can it be
 * reached?  The code after a brkpt is a store of a register variable.
 */
static bool
continuation_survives(nir_shader *s, unsigned nth)
{
   nir_intrinsic_instr *t = find_intr(s, nir_intrinsic_trap_nv, nth);
   nir_block *b = t ? t->instr.block : NULL;
   bool after = false, stored = false;

   if (!b)
      return false;

   nir_foreach_instr(instr, b) {
      if (instr == &t->instr) {
         after = true;
         continue;
      }
      if (after && instr->type == nir_instr_type_intrinsic &&
          strstr(nir_intrinsic_infos[nir_instr_as_intrinsic(instr)->intrinsic]
                    .name, "store"))
         stored = true;
   }

   return stored && (b == nir_start_block(nir_shader_get_entrypoint(s)) ||
                     util_dynarray_num_elements(&b->predecessors,
                                                nir_block *) > 0);
}

static void
test_trap(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = accepted(ctx, "trap lowers", ".visible .entry k()\n{\n\ttrap;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0),
         "trap is one trap and its block branches to itself", "");

   s = accepted(ctx, "brkpt lowers",
                ".visible .entry k()\n{\n\tbrkpt;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            !trap_in_loop(s, 0),
         "brkpt is one trap and the code after it continues", "");

   s = accepted(ctx, "brkpt in the middle of a kernel lowers",
                ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
                "\t.reg .b32 %r<2>;\n\tld.param.u64 %rd1, [p];\n"
                "\tmov.b32 %r1, 7;\n\tbrkpt;\n"
                "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            !trap_in_loop(s, 0) && continuation_survives(s, 0),
         "brkpt in the middle keeps the following code and has no tail", "");

   /* The guard is a value known at build time: it folds, and the trap is the
    * unconditional one with its tail. */
   s = accepted(ctx, "a trap with a constant guard lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                "\t.reg .pred %p<2>;\n\tmov.b32 %r1, 1;\n"
                "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 trap;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0),
         "a trap with a constant guard is the unconditional trap", "");

   /* A guard that is only known at run time: the trap keeps the guard and the
    * trap itself is not predicated. */
   s = accepted(ctx, "a trap with a run-time guard lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                "\t.reg .pred %p<2>;\n\tmov.u32 %r1, %tid.x;\n"
                "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 trap;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0) && has_conditional_branch(s),
         "a trap guarded at run time keeps its guard and its tail", "");

   /* The trap and the ret after it: the ret is lowered into a block that
    * nothing enters, and the trap keeps its tail. */
   s = accepted(ctx, "a trap followed by a ret lowers",
                ".visible .entry k()\n{\n\ttrap;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0) && !has_conditional_branch(s),
         "trap; ret is the trap with its tail", "");

   /* An unconditional trap in the middle of straight-line code: the code after
    * it is unreachable and the trap keeps its tail. */
   s = accepted(ctx, "a trap in the middle of a kernel lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n\ttrap;\n"
                "\tmov.b32 %r1, 7;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0),
         "a trap in the middle keeps its tail", "");

   refused("trap with an operand is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n\ttrap %r1;\n\tret;\n}\n",
           "k", "takes 0 operands");
   refused("trap with a modifier is refused",
           ".visible .entry k()\n{\n\ttrap.something;\n\tret;\n}\n", "k",
           "the modifier something of the instruction trap is not supported");
   refused("brkpt with an operand is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n\tbrkpt %r1;\n\tret;\n}\n",
           "k", "takes 0 operands");
   refused("brkpt with a modifier is refused",
           ".visible .entry k()\n{\n\tbrkpt.something;\n\tret;\n}\n", "k",
           "the modifier something of the instruction brkpt is not supported");

   ralloc_free(ctx);
}

/* The guard of a brkpt: a conditional brkpt is refused, and what covers it. */
static void
test_brkpt_guards(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   /* A conditional brkpt that continues needs the threads that skip it to come
    * together again around it, which the compiler does not build, so it is
    * refused rather than emitted in another shape. */
   refused("a guarded brkpt is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\t.reg .pred %p<2>;\n\tmov.u32 %r1, %tid.x;\n"
           "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 brkpt;\n\tret;\n}\n", "k",
           "the conditional brkpt is not supported yet");
   /* A guard that is always true is refused too: the builder decides before
    * any pass folds it, and the message says so and what to write. */
   refused("a guarded brkpt with a constant guard says it is refused too",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\t.reg .pred %p<2>;\n\tmov.b32 %r1, 1;\n"
           "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 brkpt;\n\tret;\n}\n", "k",
           "it is refused whatever the predicate, a constant one too");

   /* The form the message offers compiles: a branch around the brkpt. */
   s = accepted(ctx, "a brkpt behind a branch lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                "\t.reg .pred %p<2>;\n\tmov.u32 %r1, %tid.x;\n"
                "\tsetp.ne.b32 %p1, %r1, 0;\n\t@!%p1 bra $Lskip;\n"
                "\tbrkpt;\n$Lskip:\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            !trap_in_loop(s, 0) && has_conditional_branch(s),
         "a brkpt behind a branch is one trap with a condition", "");

   /* A call inlines its callee where it stands: the guard of the call covers
    * a brkpt in it, and an unguarded call does not. */
   s = accepted(ctx, "a call of a function with a brkpt lowers",
                ".func f()\n{\n\tbrkpt;\n\tret;\n}\n"
                ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1,
         "an unguarded call of a function with a brkpt keeps the brkpt", "");
   refused("a guarded call of a function with a brkpt is refused",
           ".func f()\n{\n\tbrkpt;\n\tret;\n}\n"
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n\t.reg .pred %p<2>;\n"
           "\tmov.u32 %r1, %tid.x;\n\tsetp.ne.b32 %p1, %r1, 0;\n"
           "\t@%p1 call.uni f, ();\n\tret;\n}\n", "k",
           "the conditional brkpt is not supported yet");
   /* The guard of a guarded instruction ends with it: a brkpt after it is not
    * conditional. */
   s = accepted(ctx, "a brkpt after a guarded instruction lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n\t.reg .pred %p<2>;\n"
                "\tmov.u32 %r1, %tid.x;\n\tsetp.ne.b32 %p1, %r1, 0;\n"
                "\t@%p1 mov.b32 %r1, 1;\n\tbrkpt;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1,
         "the guard of an instruction does not cover the brkpt after it", "");

   ralloc_free(ctx);
}

void
run_trap(void)
{
   test_trap();
   test_brkpt_guards();
}
