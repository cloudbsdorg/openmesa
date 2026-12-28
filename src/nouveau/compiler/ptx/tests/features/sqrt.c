/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/sqrt.c: the feature test of libnvptx: sqrt.rn.f32 and sqrt.rn.f64,
 * against the square root of the host (the correctly rounded one, which is
 * what the ISA asks for).
 *
 * The cases are checked with one runner over a table: the name of the check,
 * the kernel, the input and the function that gives the expected value.
 */

#include "features_test.h"
#include <math.h>

/* The input of a case: the bits of the value, the width of the type and
 * whether the form has .ftz. */
struct sqrt_input {
   uint64_t value;
   unsigned bits;
   bool ftz;
};

/* The reference answers NaN in one form (the default quiet NaN of the
 * hardware), so that the sign the host puts on a NaN does not matter. */
#define CANON_NAN32 0x7fc00000ull
#define CANON_NAN64 0x7ff8000000000000ull

/* The square root of the host: the correctly rounded one.  With .ftz a
 * denormal operand counts as zero (of the same sign) and a denormal result is
 * zero. */
static uint64_t
ref_sqrt(const struct sqrt_input *in)
{
   uint64_t bits = 0;

   if (in->bits == 32) {
      float x = u2f((uint32_t)in->value), r;

      if (in->ftz && fpclassify(x) == FP_SUBNORMAL)
         x = copysignf(0.0f, x);
      r = sqrtf(x);
      if (in->ftz && fpclassify(r) == FP_SUBNORMAL)
         r = copysignf(0.0f, r);
      return isnan(r) ? CANON_NAN32 : f2u(r);
   }
   {
      double x, r;

      memcpy(&x, &in->value, 8);
      if (in->ftz && fpclassify(x) == FP_SUBNORMAL)
         x = copysign(0.0, x);
      r = sqrt(x);
      if (in->ftz && fpclassify(r) == FP_SUBNORMAL)
         r = copysign(0.0, r);
      if (isnan(r))
         return CANON_NAN64;
      memcpy(&bits, &r, 8);
   }
   return bits;
}

/* The kernels of the square root: the bits of the value in a register of the
 * width of the type, the instruction, and the result stored. */
#define BODY(WIDTH, FORM)                                                 \
   ".visible .entry k(.param .u64 p)\n{\n"                                \
   "\t.reg .b64 %%rd<2>;\n\t.reg .b" #WIDTH " %%a<3>;\n"                  \
   "\tld.param.u64 %%rd1, [p];\n"                                          \
   "\tmov.b" #WIDTH " %%a1, 0x%llx;\n"                                    \
   "\t" FORM " %%a2, %%a1;\n"                                             \
   "\tst.global.b" #WIDTH " [%%rd1], %%a2;\n\tret;\n}\n"

/* The values the square root is checked on, as the bits of an f32: the edges
 * of the ISA, a denormal among them. */
static const uint64_t sqrt_fixed32[] = {
   0x3f800000ull, /* 1.0 */
   0x40000000ull, /* 2.0 */
   0x40400000ull, /* 3.0 */
   0x40800000ull, /* 4.0 */
   0x3f000000ull, /* 0.5 */
   0x3eaaaaaBull, /* 1/3 */
   0x00000000ull, /* 0 */
   0xbf800000ull, /* -1: the root of a negative number is NaN */
   0x7f800000ull, /* +inf */
   0x7fc00000ull, /* NaN */
   0x00800000ull, /* the smallest normal */
   0x00000001ull, /* the smallest denormal */
};

/* The same as the bits of an f64: these are doubles, not f32 patterns. */
static const uint64_t sqrt_fixed64[] = {
   0x3ff0000000000000ull, /* 1.0 */
   0x4000000000000000ull, /* 2.0 */
   0x4008000000000000ull, /* 3.0 */
   0x4010000000000000ull, /* 4.0 */
   0x3fe0000000000000ull, /* 0.5 */
   0x3fd5555555555555ull, /* 1/3 */
   0x0000000000000000ull, /* 0 */
   0xbff0000000000000ull, /* -1: NaN */
   0x7ff0000000000000ull, /* +inf */
   0x7ff8000000000000ull, /* NaN */
   0x0010000000000000ull, /* the smallest normal */
   0x0000000000000001ull, /* the smallest denormal */
   0x000fffffffffffffull, /* the largest denormal */
   0x7fefffffffffffffull, /* the largest finite */
};

/* The forms of a width and the values they are checked on. */
struct sqrt_group {
   const char *what;
   const char *body;
   unsigned bits;
   bool ftz;
   const uint64_t *values;
   unsigned nvalues;
};

#define GROUP(WHAT, WIDTH, FORM, FTZ, TABLE)                                  \
   { WHAT, BODY(WIDTH, FORM), WIDTH, FTZ, TABLE, ARRAY_SIZE(TABLE) }

/* ftz: the denormal operand 0x00000001 gives zero; 0x00800000 stays. */
static const uint64_t sqrt_ftz32[] = { 0x00000001ull, 0x80000001ull, 0x00800000ull,
                                       0x3f800000ull };

static const struct sqrt_group sqrt_groups[] = {
   GROUP("sqrt.rn.f32", 32, "sqrt.rn.f32", false, sqrt_fixed32),
   GROUP("sqrt.rn.f64", 64, "sqrt.rn.f64", false, sqrt_fixed64),
   GROUP("sqrt.rn.ftz.f32", 32, "sqrt.rn.ftz.f32", true, sqrt_ftz32),
};

/* Whether the bits are a NaN of the width. */
static bool
is_nan_bits(uint64_t bits, unsigned width)
{
   if (width == 32) {
      float f = u2f((uint32_t)bits);

      return isnan(f);
   }
   {
      double d;

      memcpy(&d, &bits, 8);
      return isnan(d);
   }
}

/* The result is the one wanted; where a NaN is right, any NaN is. */
static bool
sqrt_same(uint64_t got, uint64_t want, unsigned width)
{
   if (is_nan_bits(want, width))
      return is_nan_bits(got, width);
   return got == want;
}

/* The runner of the cases: it builds the kernel of the case, evaluates it and
 * compares the value with the reference. */
static void
run_sqrt_group(const struct sqrt_group *g)
{
   unsigned i, bad = 0, shown = 0;

   for (i = 0; i < g->nvalues; i++) {
      void *ctx = ralloc_context(NULL);
      struct sqrt_input in = { g->values[i], g->bits, g->ftz };
      uint64_t want = ref_sqrt(&in), got = 0;
      struct ptx_diag diag = { 0 };
      const char *src = ralloc_asprintf(ctx, g->body, (unsigned long long)in.value);
      bool built = eval_stored(ctx, src, "k", &diag, &got);

      if (g->bits == 32)
         got &= 0xffffffffull;
      if (!built || !sqrt_same(got, want, g->bits)) {
         bad++;
         if (shown++ < PTX_TEST_MAX_FAILURES)
            printf("# %s of %llx: got %#llx want %#llx (%s)\n", g->what,
                   (unsigned long long)in.value, (unsigned long long)got,
                   (unsigned long long)want, built ? "wrong value" : diag.msg);
      }
      ralloc_free(ctx);
   }

   check(bad == 0, g->what, "%u of %u cases are wrong", bad, g->nvalues);
}

/* sqrt: the square root of the ISA. */
static void
test_sqrt(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(sqrt_groups); i++)
      run_sqrt_group(&sqrt_groups[i]);
   refused_insn("sqrt.rn.f16x2 is not an f32", "sqrt.rn.f16x2 %r1, %r2;",
                "the instruction sqrt is supported for f32 and f64 only");
   /* the ISA gives .ftz to the f32 form only: f64 is refused, not asserted */
   refused_insn("sqrt.rn.ftz.f64 has no ftz form", "sqrt.rn.ftz.f64 %d1, %d2;",
                "sqrt.ftz exists for f32");
}

void
run_sqrt(void)
{
   test_sqrt();
}
