/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/match.c: the feature test of libnvptx: match.any.sync and
 * match.all.sync (the pair of destinations d|p), the pair of setp, and the
 * refusals of the pair where an instruction has one destination.
 */

#include "features_test.h"

static const char *const match_regs =
   ".visible .entry k(.param .u64 p)\n{\n"
   "\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<6>;\n\t.reg .pred %%p<4>;\n"
   "\t.reg .f32 %%f<3>;\n\tld.param.u64 %%rd1, [p];\n%s\tret;\n}\n";

static nir_shader *
match_kernel(void *ctx, const char *name, const char *body)
{
   return accepted(ctx, name, ralloc_asprintf(ctx, match_regs, body), "k");
}

static void
test_match(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = match_kernel(ctx, "match.any.sync.b32 lowers",
                    "\tmov.u32 %r1, %tid.x;\n"
                    "\tmatch.any.sync.b32 %r2, %r1, 0xffffffff;\n"
                    "\tst.global.b32 [%rd1], %r2;\n");
   check(s && count_intr(s, nir_intrinsic_match_any_nv) == 1,
         "match.any.sync is one match_any_nv", "");

   s = match_kernel(ctx, "match.any.sync.b64 lowers",
                    "\tmatch.any.sync.b64 %r2, %rd1, 0xffffffff;\n"
                    "\tst.global.b32 [%rd1], %r2;\n");
   check(s && count_intr(s, nir_intrinsic_match_any_nv) == 1,
         "match.any.sync.b64 is one match_any_nv of a 64-bit value", "");

   s = match_kernel(ctx, "match.all.sync.b32 lowers",
                    "\tmov.u32 %r1, %tid.x;\n"
                    "\tmatch.all.sync.b32 %r2|%p1, %r1, 0xffffffff;\n"
                    "\tselp.u32 %r3, 1, 0, %p1;\n"
                    "\tadd.u32 %r4, %r2, %r3;\n"
                    "\tst.global.b32 [%rd1], %r4;\n");
   check(s && count_intr(s, nir_intrinsic_match_any_nv) == 1 &&
            count_intr(s, nir_intrinsic_ballot) == 1,
         "match.all.sync is a match and a ballot of the member mask", "");

   s = match_kernel(ctx, "match.all.sync stores the member mask",
                    "\tmov.u32 %r1, %tid.x;\n"
                    "\tmatch.all.sync.b32 %r2|%p1, %r1, 0xffffffff;\n"
                    "\tst.global.b32 [%rd1], %r2;\n");
   {
      nir_intrinsic_instr *st = s ? find_intr(s, nir_intrinsic_store_global, 0)
                                  : NULL;
      nir_alu_instr *sel = st && nir_def_instr(st->src[0].ssa)->type ==
                                    nir_instr_type_alu
                              ? nir_instr_as_alu(nir_def_instr(st->src[0].ssa))
                              : NULL;

      check(sel && sel->op == nir_op_bcsel &&
               nir_src_is_const(sel->src[1].src) &&
               nir_src_as_uint(sel->src[1].src) == 0xffffffff &&
               nir_src_is_const(sel->src[2].src) &&
               nir_src_as_uint(sel->src[2].src) == 0,
            "match.all.sync gives the member mask when every thread matches, "
            "else 0", "");
   }

   /* setp with a pair: p is the result, q is its complement. */
   s = match_kernel(ctx, "setp with a pair lowers",
                    "\tsetp.lt.f32 %p1|%p2, %f1, %f2;\n"
                    "\tselp.u32 %r1, 1, 0, %p2;\n"
                    "\tst.global.b32 [%rd1], %r1;\n");
   check(s != NULL, "setp.lt.f32 p|q lowers", "");

   ralloc_free(ctx);
}

/* setp p|q, evaluated: q is the complement, a NaN making p false. */
static void
test_setp_pair(void)
{
   static const struct {
      const char *a, *b;
      unsigned want; /* p in bit 0, q in bit 1 */
   } cases[] = {
      { "0f3f800000", "0f40000000", 1 | 0 }, /* 1.0 < 2.0 */
      { "0f40000000", "0f3f800000", 0 | 2 }, /* 2.0 < 1.0 */
      { "0f7fc00000", "0f3f800000", 0 | 2 }, /* NaN < 1.0: p false, q true */
   };
   unsigned shown = 0, bad = 0, i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<5>;\n"
              "\t.reg .pred %%p<3>;\n\t.reg .f32 %%f<3>;\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tmov.f32 %%f1, %s;\n\tmov.f32 %%f2, %s;\n"
              "\tsetp.lt.f32 %%p1|%%p2, %%f1, %%f2;\n"
              "\tselp.u32 %%r1, 1, 0, %%p1;\n\tselp.u32 %%r2, 2, 0, %%p2;\n"
              "\tor.b32 %%r3, %%r1, %%r2;\n"
              "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n",
         cases[i].a, cases[i].b);

      if (!eval_case(body, "k", cases[i].want, &shown, "setp p|q %s %s",
                     cases[i].a, cases[i].b))
         bad++;
      ralloc_free(ctx);
   }
   check(bad == 0, "setp p|q: p the result and q its complement",
         "%u of %zu wrong", bad, ARRAY_SIZE(cases));
}

static void
test_match_refusals(void)
{
   refused_insn("match.any with a pair",
                "match.any.sync.b32 %r1|%p1, %r2, 0xffffffff;",
                "match.any.sync has one destination");
   refused_insn("match.all without a pair",
                "match.all.sync.b32 %r1, %r2, 0xffffffff;",
                "match.all.sync has two destinations");
   refused_insn("match of 16 bits", "match.any.sync.b16 %r1, %r2, 0xffffffff;",
                "the instruction match takes the type .b32 or .b64");
   refused_insn("match without sync", "match.any.b32 %r1, %r2, 0xffffffff;",
                "the instruction match needs .sync and one of .any and .all");
   refused_insn("match with both modes",
                "match.any.all.sync.b32 %r1, %r2, 0xffffffff;",
                "the instruction match needs .sync and one of .any and .all");
   refused_insn("setp with one register twice",
                "setp.lt.f32 %p1|%p1, %f1, %f2;",
                "the pair %p1|%p1 names one register twice");
   refused_insn("match.all with one register twice",
                "match.all.sync.b32 %r1|%r1, %r2, 0xffffffff;",
                "the pair %r1|%r1 names one register twice");
   refused_insn("a special register after the bar",
                "setp.lt.f32 %p1|%tid.x, %f1, %f2;",
                "expected a destination register after '|', not the special "
                "register %tid.x");
   refused_insn("a pair on an add", "add.u32 %r1|%p1, %r2, %r3;",
                "the instruction add has one destination: the pair %r1|%p1 is "
                "not a form of it");
   refused_insn("a pair as a source", "add.u32 %r1, %r2|%p1, %r3;",
                "the pair %r2|%p1 is for the destination of an instruction, "
                "not a source");
}

void
run_match(void)
{
   test_match();
   test_setp_pair();
   test_match_refusals();
}
