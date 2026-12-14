/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/trap.c: the feature test of libnvptx: trap and brkpt.
 *
 * trap lowers to the trap intrinsic and a tail: the block that holds it
 * branches to itself (SPEC.md 3.3).  brkpt lowers to the same intrinsic and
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
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n\tbrkpt;\n"
                "\tmov.b32 %r1, 7;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            !trap_in_loop(s, 0),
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
    * trap itself is not predicated (SPEC.md 3.3). */
   s = accepted(ctx, "a trap with a run-time guard lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                "\t.reg .pred %p<2>;\n\tmov.u32 %r1, %tid.x;\n"
                "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 trap;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0),
         "a trap guarded at run time keeps its guard and its tail", "");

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
   /* SPEC.md 3.3 and 11 item 4 (r2): a conditional brkpt that continues needs
    * the assembler's convergence region (TESTPLAN S27), which this item does
    * not implement, so it is refused rather than emitted in another shape. */
   refused("a guarded brkpt needs the convergence region",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\t.reg .pred %p<2>;\n\tmov.u32 %r1, %tid.x;\n"
           "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 brkpt;\n\tret;\n}\n", "k",
           "the conditional brkpt needs the convergence region");

   ralloc_free(ctx);
}

void
run_trap(void)
{
   test_trap();
}
