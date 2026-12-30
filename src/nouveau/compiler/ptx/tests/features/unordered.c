/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/unordered.c: the feature test of libnvptx: the unordered and the
 * NaN comparisons of setp (equ, neu, ltu, leu, gtu, geu, num, nan), against a
 * reference written from the ISA (an unordered comparison is true when an
 * operand is a NaN).
 */

#include <math.h>

#include "features_test.h"

/* A comparison: its name and the reference on two doubles. */
struct cmp {
   const char *name;
   bool (*ref)(double a, double b);
};

static bool ref_equ(double a, double b) { return isnan(a) || isnan(b) || a == b; }
static bool ref_neu(double a, double b) { return isnan(a) || isnan(b) || a != b; }
static bool ref_ltu(double a, double b) { return isnan(a) || isnan(b) || a < b; }
static bool ref_leu(double a, double b) { return isnan(a) || isnan(b) || a <= b; }
static bool ref_gtu(double a, double b) { return isnan(a) || isnan(b) || a > b; }
static bool ref_geu(double a, double b) { return isnan(a) || isnan(b) || a >= b; }
static bool ref_num(double a, double b) { return !isnan(a) && !isnan(b); }
static bool ref_nan(double a, double b) { return isnan(a) || isnan(b); }

static const struct cmp cmps[] = {
   { "equ", ref_equ }, { "neu", ref_neu }, { "ltu", ref_ltu },
   { "leu", ref_leu }, { "gtu", ref_gtu }, { "geu", ref_geu },
   { "num", ref_num }, { "nan", ref_nan },
};

/* One case: the comparison on the two bit patterns of the given width. */
static bool
check_cmp(const struct cmp *c, bool is64, uint64_t abits, uint64_t bbits,
          double a, double b, unsigned *shown)
{
   void *ctx = ralloc_context(NULL);
   const char *t = is64 ? "f64" : "f32";
   const char *mov = is64 ? "b64" : "b32";
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg .%s %%v<3>;\n\t.reg .b32 %%r<3>;\n"
           "\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n"
           "\tmov.%s %%v1, %#llx;\n\tmov.%s %%v2, %#llx;\n"
           "\tsetp.%s.%s %%p1, %%v1, %%v2;\n"
           "\tselp.u32 %%r1, 1, 0, %%p1;\n"
           "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
      mov, mov, (unsigned long long)abits, mov, (unsigned long long)bbits, c->name,
      t);
   bool ok = eval_case(body, "k", c->ref(a, b), shown, "setp.%s.%s %g %g",
                       c->name, t, a, b);

   ralloc_free(ctx);
   return ok;
}

static void
test_unordered(void)
{
   static const double vals[] = { 1.0, 2.0, -1.0, 0.0, -0.0, INFINITY, NAN };
   unsigned shown = 0, bad = 0, n = 0, i, j, k;

   for (k = 0; k < ARRAY_SIZE(cmps); k++) {
      for (i = 0; i < ARRAY_SIZE(vals); i++) {
         for (j = 0; j < ARRAY_SIZE(vals); j++) {
            float fa = (float)vals[i], fb = (float)vals[j];
            uint32_t abits32, bbits32;
            uint64_t abits64, bbits64;

            memcpy(&abits32, &fa, 4);
            memcpy(&bbits32, &fb, 4);
            memcpy(&abits64, &vals[i], 8);
            memcpy(&bbits64, &vals[j], 8);
            n += 2;
            if (!check_cmp(&cmps[k], false, abits32, bbits32, vals[i],
                           vals[j], &shown))
               bad++;
            if (!check_cmp(&cmps[k], true, abits64, bbits64, vals[i],
                           vals[j], &shown))
               bad++;
         }
      }
   }
   check(bad == 0, "the unordered comparisons of setp", "%u of %u cases are wrong",
         bad, n);
}

/*
 * setp.CmpOp.BoolOp.type p|q, a, b, c: p = (a cmp b) BoolOp c and
 * q = !(a cmp b) BoolOp c, c a predicate, with or without a '!'.  The
 * reference is written from the ISA; the result word is p + 2 q.
 */
static void
test_bool_combine(void)
{
   static const char *const ops[] = { "and", "or", "xor" };
   unsigned shown = 0, bad = 0, n = 0, o, a, b, c, neg;

   for (o = 0; o < ARRAY_SIZE(ops); o++) {
      for (a = 0; a < 2; a++) {
         for (b = 0; b < 2; b++) {
            for (c = 0; c < 2; c++) {
               for (neg = 0; neg < 2; neg++) {
                  void *ctx = ralloc_context(NULL);
                  bool lt = a < b, cv = neg ? !c : c, p, q;
                  uint64_t want;
                  char *body;

                  p = o == 0 ? (lt && cv) : o == 1 ? (lt || cv) : (lt != cv);
                  q = o == 0 ? (!lt && cv) : o == 1 ? (!lt || cv) : (!lt != cv);
                  want = (p ? 1u : 0u) + (q ? 2u : 0u);
                  body = ralloc_asprintf(
                     ctx, ".visible .entry k(.param .u64 p)\n{\n"
                          "\t.reg .b64 %%rd<2>;\n\t.reg .s32 %%v<3>;\n"
                          "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<4>;\n"
                          "\tld.param.u64 %%rd1, [p];\n"
                          "\tmov.s32 %%v1, %u;\n\tmov.s32 %%v2, %u;\n"
                          "\tsetp.eq.s32 %%p3, %u, 1;\n"
                          "\tsetp.lt.%s.s32 %%p1|%%p2, %%v1, %%v2, %s%%p3;\n"
                          "\tselp.u32 %%r1, 1, 0, %%p1;\n"
                          "\tselp.u32 %%r2, 2, 0, %%p2;\n"
                          "\tadd.u32 %%r3, %%r1, %%r2;\n"
                          "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n",
                     a, b, c, ops[o], neg ? "!" : "");
                  n++;
                  if (!eval_case(body, "k", want, &shown,
                                 "setp.lt.%s a=%u b=%u c=%u neg=%u", ops[o], a,
                                 b, c, neg))
                     bad++;
                  ralloc_free(ctx);
               }
            }
         }
      }
   }
   check(bad == 0, "setp with a boolean combine gives p and q as the ISA says",
         "%u of %u cases are wrong", bad, n);
}

void
run_unordered(void)
{
   test_unordered();
   test_bool_combine();
   refused_insn("a boolean combine with no predicate", "setp.lt.and.s32 %p1, %r1, %r2;",
                "the instruction setp takes 4 operands, not 3");
   refused_insn("two boolean combines", "setp.lt.and.or.s32 %p1, %r1, %r2, %p1;",
                "names more than one boolean operation");
   refused_insn("a combine with a value for c", "setp.lt.and.s32 %p1, %r1, %r2, %r3;",
                "takes a .pred register");
   refused_insn("an unordered comparison of integers",
                "setp.ltu.s32 %p1, %r1, %r2;", "the comparison ltu is for "
                "floats only: an integer has no NaN");
}
