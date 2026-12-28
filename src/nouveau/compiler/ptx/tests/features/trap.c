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
static nir_loop *
trap_loop(nir_shader *s, unsigned nth)
{
   nir_intrinsic_instr *t = find_intr(s, nir_intrinsic_trap_nv, nth);
   nir_block *b = t ? t->instr.block : NULL;

   if (!b || !b->cf_node.parent || b->cf_node.parent->type != nir_cf_node_loop)
      return NULL;

   return nir_cf_node_as_loop(b->cf_node.parent);
}

static bool
trap_in_loop(nir_shader *s, unsigned nth)
{
   return trap_loop(s, nth) != NULL;
}

/* The tail of a trap never ends: its loop has no break and no return in it. */
static bool
loop_never_ends(nir_loop *loop)
{
   nir_foreach_block_in_cf_node(block, &loop->cf_node) {
      nir_foreach_instr(instr, block) {
         if (instr->type == nir_instr_type_jump)
            return false;
      }
   }

   return true;
}

/* The nth trap is inside an if of the shader (the guard around it). */
static bool
trap_in_if(nir_shader *s, unsigned nth)
{
   nir_intrinsic_instr *t = find_intr(s, nir_intrinsic_trap_nv, nth);
   nir_cf_node *n = t ? &t->instr.block->cf_node : NULL;

   for (; n; n = n->parent) {
      if (n->type == nir_cf_node_if)
         return true;
   }

   return false;
}

static void
test_trap(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = accepted(ctx, "trap lowers", ".visible .entry k()\n{\n\ttrap;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0) && trap_loop(s, 0) &&
            loop_never_ends(trap_loop(s, 0)),
         "trap is one trap and its block branches to itself, without an exit",
         "");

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

   /* The code after a brkpt is built, in the block that goes on. */
   s = accepted(ctx, "brkpt before a store lowers",
                ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
                "\t.reg .b32 %r<2>;\n\tld.param.u64 %rd1, [p];\n\tbrkpt;\n"
                "\tmov.b32 %r1, 7;\n\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n",
                "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            count_intr(s, nir_intrinsic_store_global) == 1 &&
            find_intr(s, nir_intrinsic_store_global, 0)->instr.block ==
               find_intr(s, nir_intrinsic_trap_nv, 0)->instr.block,
         "the store after a brkpt is built and reached", "");

   /* The guard is a value known at build time: the builder keeps it (the passes
    * of NIR fold it), and the trap keeps its tail. */
   s = accepted(ctx, "a trap with a constant guard lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                "\t.reg .pred %p<2>;\n\tmov.b32 %r1, 1;\n"
                "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 trap;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0) && trap_in_if(s, 0),
         "a trap with a constant guard keeps the guard and its tail "
         "(the passes of NIR fold the guard, the builder does not)", "");

   /* A guard that is only known at run time: the trap keeps the guard and the
    * trap itself is not predicated. */
   s = accepted(ctx, "a trap with a run-time guard lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                "\t.reg .pred %p<2>;\n\tmov.u32 %r1, %tid.x;\n"
                "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 trap;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_trap_nv) == 1 &&
            trap_in_loop(s, 0) && trap_in_if(s, 0),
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
   /* A conditional brkpt that continues needs the threads that skip it to come
    * together again around it, which the compiler does not build, so it is
    * refused rather than emitted in another shape. */
   refused("a guarded brkpt is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\t.reg .pred %p<2>;\n\tmov.u32 %r1, %tid.x;\n"
           "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 brkpt;\n\tret;\n}\n", "k",
           "the conditional brkpt is not supported yet");

   /* The refusal is the one of the instruction, whatever the guard is. */
   refused("a brkpt with a constant guard is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\t.reg .pred %p<2>;\n\tmov.b32 %r1, 1;\n"
           "\tsetp.ne.b32 %p1, %r1, 0;\n\t@%p1 brkpt;\n\tret;\n}\n", "k",
           "the conditional brkpt is not supported yet");

   ralloc_free(ctx);
}

void
run_trap(void)
{
   test_trap();
}
