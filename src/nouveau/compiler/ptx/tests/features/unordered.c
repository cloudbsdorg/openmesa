/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/unordered.c: the feature test of libnvptx: setp with the
 * unordered comparisons (equ, neu, ltu, leu, gtu, geu) and with num and nan,
 * for f16, f32 and f64.
 *
 * An unordered comparison is true when either operand is NaN; the ordered
 * ones (eq, lt, ...) are false then.  num is true when neither operand is
 * NaN and nan when one is.  The reference is C's comparison of doubles, with
 * the NaN rule added by hand, over every pair of 1.0, 2.0 and NaN.
 */

#include "features_test.h"

#include <stdlib.h>

#define NVALS 3

/* The operand values: the index of NaN is the last. */
static const double vals[NVALS] = { 1.0, 2.0, NAN };
#define NAN_INDEX (NVALS - 1)

/* The bits of the values in each float type. */
static const uint64_t f16_bits[NVALS] = { 0x3c00, 0x4000, 0x7e00 };
static const uint64_t f32_bits[NVALS] = { 0x3f800000, 0x40000000, 0x7fc00000 };
static const uint64_t f64_bits[NVALS] = {
   0x3ff0000000000000ull, 0x4000000000000000ull, 0x7ff8000000000000ull,
};

/* A float type of PTX: its name, the move that loads it and the bits. */
struct float_ty {
   const char *name, *mov;
   const uint64_t *bits;
};

static const struct float_ty float_tys[] = {
   { "f16", "b16", f16_bits },
   { "f32", "b32", f32_bits },
   { "f64", "b64", f64_bits },
};

/* The result the ISA gives for a comparison of two values. */
static bool
reference(const char *cmp, double a, double b)
{
   bool nan = isnan(a) || isnan(b);

   if (!strcmp(cmp, "num"))
      return !nan;
   if (!strcmp(cmp, "nan"))
      return nan;
   if (nan)
      return true; /* every other unordered comparison */
   if (!strcmp(cmp, "equ"))
      return a == b;
   if (!strcmp(cmp, "neu"))
      return a != b;
   if (!strcmp(cmp, "ltu"))
      return a < b;
   if (!strcmp(cmp, "leu"))
      return a <= b;
   if (!strcmp(cmp, "gtu"))
      return a > b;
   if (!strcmp(cmp, "geu"))
      return a >= b;
   abort(); /* the table of the test names a comparison the reference lacks */
}

static void
test_unordered(void)
{
   static const char *const cmps[] = {
      "equ", "neu", "ltu", "leu", "gtu", "geu", "num", "nan",
   };
   unsigned shown = 0, bad = 0, n = 0, t, c, i, j;

   check(isnan(vals[NAN_INDEX]), "the last operand value is the NaN", "");

   for (t = 0; t < ARRAY_SIZE(float_tys); t++) {
      const struct float_ty *ty = &float_tys[t];

      for (c = 0; c < ARRAY_SIZE(cmps); c++) {
         for (i = 0; i < NVALS; i++) {
            for (j = 0; j < NVALS; j++) {
               void *ctx = ralloc_context(NULL);
               char *body = ralloc_asprintf(
                  ctx, ".visible .entry k(.param .u64 p)\n{\n"
                       "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<2>;\n"
                       "\t.reg .pred %%p<2>;\n\t.reg .%s %%x<3>;\n"
                       "\tld.param.u64 %%rd1, [p];\n"
                       "\tmov.%s %%x1, %#llx;\n\tmov.%s %%x2, %#llx;\n"
                       "\tsetp.%s.%s %%p1, %%x1, %%x2;\n"
                       "\tselp.b32 %%r1, 1, 0, %%p1;\n"
                       "\tst.global.u32 [%%rd1], %%r1;\n\tret;\n}\n",
                  ty->name, ty->mov, (unsigned long long)ty->bits[i],
                  ty->mov, (unsigned long long)ty->bits[j], cmps[c], ty->name);

               n++;
               if (!eval_case(body, "k", reference(cmps[c], vals[i], vals[j]),
                              &shown, "setp.%s.%s of %u and %u", cmps[c],
                              ty->name, i, j))
                  bad++;
               ralloc_free(ctx);
            }
         }
      }
   }

   check(bad == 0, "setp with every unordered comparison, f16 f32 f64",
         "%u of %u cases wrong", bad, n);
}

static void
test_refused(void)
{
   static const struct ptx_refusal cases[] = {
      { "an unordered comparison of integers is refused",
        "setp.gtu.s32 %p1, %r1, %r2;", "needs a float type" },
      { "an unordered and an ordered comparison together are refused",
        "setp.lt.equ.f32 %p1, %f1, %f2;", "names two comparisons" },
      { "two unordered comparisons together are refused",
        "setp.equ.neu.f32 %p1, %f1, %f2;", "names two comparisons" },
      { "an unknown modifier beside an unordered comparison is refused",
        "setp.equ.gtz.f32 %p1, %f1, %f2;", "comparison gtz does not exist" },
      { "a comparison that does not exist is still refused",
        "setp.gtz.f32 %p1, %f1, %f2;", "comparison gtz does not exist" },
   };

   refused_insns(cases, ARRAY_SIZE(cases));
}

void
run_unordered(void)
{
   test_unordered();
   test_refused();
}
