/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/brx.c: the feature test of libnvptx: brx.idx, the branch to a
 * label indexed in a .branchtargets list, against the ISA.
 */

#include "features_test.h"

/* The constants the chain of a brx.idx compares the index against. */
static unsigned
ieq_constants(nir_shader *shader, int64_t *out, unsigned max)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_alu_instr *alu;

            if (instr->type != nir_instr_type_alu)
               continue;
            alu = nir_instr_as_alu(instr);
            if (alu->op != nir_op_ieq)
               continue;
            if (nir_src_is_const(alu->src[1].src))
               out[n++] = nir_src_as_int(alu->src[1].src);
            else if (nir_src_is_const(alu->src[0].src))
               out[n++] = nir_src_as_int(alu->src[0].src);
            if (n == max)
               return n;
         }
      }
   }

   return n;
}

/*
 * brx.idx index, tlist: the branch goes to the label that the index names in
 * the list.  The builder has no indirect branch, so it tests the index
 * against each position in order and jumps to the target.  The ISA leaves an
 * index at or past the length of the list undefined; the chain falls through
 * to the code after the instruction for it.
 */
static void
test_brx_idx(void)
{
   static const char body[] =
      ".visible .entry k(.param .u64 p)\n{\n"
      "\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<3>;\n"
      "\tld.param.u64 %rd1, [p];\n"
      "$ts: .branchtargets $L0, $L1, $L2;\n"
      "\tmov.u32 %r1, 1;\n"
      "\tbrx.idx %r1, $ts;\n"
      "$L0:\n\tmov.u32 %r2, 10;\n\tbra $Ldone;\n"
      "$L1:\n\tmov.u32 %r2, 20;\n\tbra $Ldone;\n"
      "$L2:\n\tmov.u32 %r2, 30;\n"
      "$Ldone:\n\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s = accepted(ctx, "brx.idx lowers", body, "k");
   int64_t constants[4];
   unsigned n = s ? ieq_constants(s, constants, ARRAY_SIZE(constants)) : 0;

   check(s && n == 3 && constants[0] == 0 && constants[1] == 1 &&
         constants[2] == 2,
         "brx.idx compares the index with the positions 0, 1 and 2 in order",
         "%u comparisons: %lld, %lld, %lld", n, (long long)constants[0],
         (long long)constants[1], (long long)constants[2]);
   ralloc_free(ctx);

   refused("brx.idx with a label that has no .branchtargets is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tbrx.idx %r1, $L0;\n$L0:\n\tret;\n}\n", "k",
           "add a .branchtargets declaration");
   refused("brx.idx with an undefined target is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "$ts: .branchtargets $Lnowhere;\n"
           "\tbrx.idx %r1, $ts;\n\tret;\n}\n", "k",
           "define it or remove it");
   refused("brx.idx with a numeric target is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tbrx.idx %r1, 0;\n\tret;\n}\n", "k",
           "use a label that declares a .branchtargets list");
   refused("brx.idx with a modifier it does not know is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "$ts: .branchtargets $L0;\n"
           "\tbrx.idx.bogus %r1, $ts;\n$L0:\n\tret;\n}\n", "k",
           "use brx.idx or brx.idx.uni");
}

/*
 * The .branchtargets of a label belong to the function the label is in: the
 * call of another function inlines its body in the middle of the caller, and
 * the brx.idx after the call still finds the list of its own label.  The same
 * label name in the callee names the callee's own list, not the caller's.
 */
static void
test_brx_idx_scope(void)
{
   static const char callee[] =
      ".func (.param .b32 func_retval0) one(.param .b32 a)\n"
      "{\n\t.reg .b32 %r<4>;\n\tld.param.b32 %r1, [a];\n"
      "$ts: .branchtargets $L0, $L1;\n"
      "\tbrx.idx %r1, $ts;\n"
      "$L0:\n\tmov.b32 %r2, 1;\n\tbra $Ldone;\n"
      "$L1:\n\tmov.b32 %r2, 2;\n"
      "$Ldone:\n\tst.param.b32 [func_retval0+0], %r2;\n\tret;\n}\n";
   static const char call_site[] =
      "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
      "\tst.param.b32 [param0+0], %r1;\n"
      "\tcall.uni (retval0), one, (param0);\n"
      "\tld.param.b32 %r2, [retval0+0];\n\t}\n";
   static const char caller_tail[] =
      "$ts: .branchtargets $M0, $M1;\n"
      "\tbrx.idx %r2, $ts;\n"
      "$M0:\n\tmov.u32 %r3, 10;\n\tbra $Mdone;\n"
      "$M1:\n\tmov.u32 %r3, 20;\n"
      "$Mdone:\n\tst.global.b32 [%rd1], %r3;\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   char *body;

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %%tid.x;\n%s%s", callee, call_site, caller_tail);
   accepted(ctx, "a brx.idx after the call of a function that has its own "
            "brx.idx under the same label name lowers", body, "k");

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %%tid.x;\n%s\tbrx.idx %%r2, $ts;\n"
           "$M0:\n\tret;\n}\n", callee, call_site);
   refused("a brx.idx does not use the .branchtargets of the callee's label "
           "of the same name", body, "k", "add a .branchtargets declaration");
   ralloc_free(ctx);
}

void
run_brx(void)
{
   test_brx_idx();
   test_brx_idx_scope();
}
