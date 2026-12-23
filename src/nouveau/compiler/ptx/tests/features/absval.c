/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/absval.c: the feature test of libnvptx: abs of the integers and
 * of the floats, with the values of the ISA (the most negative integer is
 * itself, the sign bit of a float is cleared and nothing else).
 */

#include "features_test.h"

/* One case: the register declaration, the move width, the value, the result. */
struct abs_case {
   const char *insn;  /* "abs.s32" */
   const char *decl;  /* ".b32" */
   const char *mov;   /* "b32" */
   uint64_t value, want;
   bool wide;         /* the result is stored as 64 bits */
};

static void
check_abs(const struct abs_case *c, unsigned *shown, unsigned *bad)
{
   void *ctx = ralloc_context(NULL);
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg %s %%a<3>;\n"
           "\tld.param.u64 %%rd1, [p];\n"
           "\tmov.%s %%a1, %#llx;\n\t%s %%a2, %%a1;\n"
           "\tst.global.%s [%%rd1], %%a2;\n\tret;\n}\n",
      c->decl, c->mov, (unsigned long long)c->value, c->insn, c->mov);
   bool ok = c->wide ? eval_case64(body, "k", c->want, shown, "%s %#llx",
                                   c->insn, (unsigned long long)c->value)
                     : eval_case(body, "k", c->want, shown, "%s %#llx",
                                 c->insn, (unsigned long long)c->value);

   if (!ok)
      (*bad)++;
   ralloc_free(ctx);
}

static void
test_abs_values(void)
{
   static const struct abs_case cases[] = {
      { "abs.s32", ".b32", "b32", 0xfffffffbu, 5, false },
      { "abs.s32", ".b32", "b32", 7, 7, false },
      { "abs.s32", ".b32", "b32", 0x80000000u, 0x80000000u, false },
      { "abs.s64", ".b64", "b64", 0xfffffffffffffffbull, 5, true },
      { "abs.s64", ".b64", "b64", 0x8000000000000000ull, 0x8000000000000000ull,
        true },
      { "abs.f32", ".b32", "b32", 0xbfc00000u, 0x3fc00000u, false },
      { "abs.f32", ".b32", "b32", 0x80000000u, 0, false },
      { "abs.f32", ".b32", "b32", 0xffc00123u, 0x7fc00123u, false },
      { "abs.ftz.f32", ".b32", "b32", 0x80000001u, 0, false },
      { "abs.ftz.f32", ".b32", "b32", 0x007fffffu, 0, false },
      { "abs.ftz.f32", ".b32", "b32", 0x00800000u, 0x00800000u, false },
      { "abs.ftz.f32", ".b32", "b32", 0x00000001u, 0, false },
      { "abs.ftz.f32", ".b32", "b32", 0xffc00123u, 0x7fc00123u, false },
      { "abs.f32", ".b32", "b32", 0x80000001u, 1, false },
      { "abs.s16", ".b16", "b16", 0xfffb, 5, false },
      { "abs.ftz.f16", ".b16", "b16", 0x8001, 0, false },
      { "abs.ftz.f16", ".b16", "b16", 0x8400, 0x0400, false },
      { "abs.f16", ".b16", "b16", 0x8001, 0x0001, false },
      { "abs.ftz.f16x2", ".b32", "b32", 0x8001bc00u, 0x00003c00u, false },
      { "abs.ftz.f16x2", ".b32", "b32", 0xbc008001u, 0x3c000000u, false },
      { "abs.ftz.f32", ".b32", "b32", 0xbfc00000u, 0x3fc00000u, false },
      { "abs.f64", ".b64", "b64", 0xbff8000000000000ull, 0x3ff8000000000000ull,
        true },
      { "abs.f16", ".b16", "b16", 0xbc00, 0x3c00, false },
      { "abs.bf16", ".b16", "b16", 0xbf80, 0x3f80, false },
      { "abs.f16x2", ".b32", "b32", 0x8001bc00u, 0x00013c00u, false },
      /* neg.ftz flushes a denormal to the zero of its sign, then flips it. */
      { "neg.ftz.f32", ".b32", "b32", 0x00000001u, 0x80000000u, false },
      { "neg.ftz.f32", ".b32", "b32", 0x3f800000u, 0xbf800000u, false },
      { "neg.ftz.f16", ".b16", "b16", 0x0001, 0x8000, false },
      { "neg.ftz.f16", ".b16", "b16", 0x8001, 0x0000, false },
      { "neg.ftz.f16", ".b16", "b16", 0x3c00, 0xbc00, false },
      { "neg.ftz.f16x2", ".b32", "b32", 0x80013c00u, 0x0000bc00u, false },
      { "neg.f16", ".b16", "b16", 0x0001, 0x8001, false },
      { "neg.f16x2", ".b32", "b32", 0x80013c00u, 0x0001bc00u, false },
      { "neg.bf16", ".b16", "b16", 0x3f80, 0xbf80, false },
      { "neg.bf16x2", ".b32", "b32", 0x3f80bf80u, 0xbf803f80u, false },
      { "abs.bf16x2", ".b32", "b32", 0xbf80ff80u, 0x3f807f80u, false },
   };
   unsigned shown = 0, bad = 0, i;

   for (i = 0; i < ARRAY_SIZE(cases); i++)
      check_abs(&cases[i], &shown, &bad);

   check(bad == 0, "abs gives the absolute value", "%u of %zu cases are wrong",
         bad, ARRAY_SIZE(cases));
}

static void
test_abs_refusals(void)
{
   refused_insn("abs of an unsigned integer", "abs.u32 %r1, %r2;",
                "abs takes s16, s32 or s64 or a float type: write abs.s32");
   refused_insn("abs of an 8-bit integer", "abs.s8 %r1, %r2;",
                "abs takes s16, s32 or s64 or a float type: write abs.s16");
   refused_insn("abs.ftz of an integer", "abs.ftz.s32 %r1, %r2;",
                "abs.ftz exists for f32, f16 and f16x2, not for .s32: write "
                "abs.ftz.f32, or drop .ftz");
   refused_insn("abs.ftz of a bf16", "abs.ftz.bf16 %r1, %r2;",
                "abs.ftz exists for f32, f16 and f16x2, not for .bf16");
   refused_insn("abs.ftz of an f64", "abs.ftz.f64 %r1, %r2;",
                "abs.ftz exists for f32, f16 and f16x2, not for .f64");
   refused_insn("abs with a rounding mode", "abs.rz.f32 %f1, %f2;",
                "the modifier rz of the instruction abs is not supported");
   refused_insn("abs with a missing operand", "abs.s32 %r1;",
                "takes 2 operands");
}

void
run_absval(void)
{
   test_abs_values();
   test_abs_refusals();
}
