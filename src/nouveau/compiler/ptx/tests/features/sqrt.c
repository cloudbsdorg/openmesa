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

/* The input of a case: the bits of the value and the width of the type. */
struct sqrt_input {
   uint64_t value;
   unsigned bits;
};

/* One case: what it checks, the kernel, the input and the function that
 * gives the expected value. */
struct sqrt_case {
   const char *what;
   const char *body;
   struct sqrt_input in;
   uint64_t (*want)(const struct sqrt_input *in);
};

/* The square root of the host: the correctly rounded one. */
static uint64_t
ref_sqrt(const struct sqrt_input *in)
{
   uint64_t bits = 0;

   if (in->bits == 32) {
      float x = u2f((uint32_t)in->value);

      return f2u(sqrtf(x));
   }
   {
      double x, r;

      memcpy(&x, &in->value, 8);
      r = sqrt(x);
      memcpy(&bits, &r, 8);
   }
   return bits;
}

/* The kernels of the square root: the bits of the value in a register of the
 * width of the type, the instruction, and the result stored. */
#define BODY32                                                            \
   ".visible .entry k(.param .u64 p)\n{\n"                                \
   "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%a<3>;\n"                           \
   "\tld.param.u64 %%rd1, [p];\n"                                          \
   "\tmov.b32 %%a1, 0x%llx;\n"                                            \
   "\tsqrt.rn.f32 %%a2, %%a1;\n"                                           \
   "\tst.global.b32 [%%rd1], %%a2;\n\tret;\n}\n"

#define BODY64                                                            \
   ".visible .entry k(.param .u64 p)\n{\n"                                \
   "\t.reg .b64 %%rd<2>;\n\t.reg .b64 %%a<3>;\n"                           \
   "\tld.param.u64 %%rd1, [p];\n"                                          \
   "\tmov.b64 %%a1, 0x%llx;\n"                                            \
   "\tsqrt.rn.f64 %%a2, %%a1;\n"                                           \
   "\tst.global.b64 [%%rd1], %%a2;\n\tret;\n}\n"

/* The values the square root is checked on: the edges of the ISA. */
static const uint64_t sqrt_fixed[] = {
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
};

/* The runner of the cases: it builds the kernel of the case, evaluates it and
 * compares the value with the reference. */
static void
run_sqrt_cases(const struct sqrt_case *cases, unsigned nc, const char *what)
{
   unsigned i, n = 0, bad = 0;

   for (i = 0; i < nc; i++) {
      void *ctx = ralloc_context(NULL);
      uint64_t want = cases[i].want(&cases[i].in);
      bool ok;

      if (cases[i].in.bits == 64) {
         ok = eval_case64(ralloc_asprintf(ctx, cases[i].body,
                        (unsigned long long)cases[i].in.value), "k", want,
                        &bad, "%s of %llx", cases[i].what,
                        (unsigned long long)cases[i].in.value);
      } else {
         ok = eval_case(ralloc_asprintf(ctx, cases[i].body,
                       (unsigned long long)cases[i].in.value), "k", want,
                       &bad, "%s of %llx", cases[i].what,
                       (unsigned long long)cases[i].in.value);
      }
      if (!ok)
         bad++;
      ralloc_free(ctx);
      n++;
   }

   check(bad == 0, what, "%u of %u cases are wrong", bad, n);
}

/* sqrt: the square root of the ISA. */
static void
test_sqrt(void)
{
   struct sqrt_case cases[2 * ARRAY_SIZE(sqrt_fixed)];
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(sqrt_fixed); i++) {
      cases[2 * i].what = "sqrt.rn.f32";
      cases[2 * i].body = BODY32;
      cases[2 * i].in.value = sqrt_fixed[i];
      cases[2 * i].in.bits = 32;
      cases[2 * i].want = ref_sqrt;

      cases[2 * i + 1].what = "sqrt.rn.f64";
      cases[2 * i + 1].body = BODY64;
      cases[2 * i + 1].in.value = sqrt_fixed[i];
      cases[2 * i + 1].in.bits = 64;
      cases[2 * i + 1].want = ref_sqrt;
   }

   run_sqrt_cases(cases, ARRAY_SIZE(cases), "sqrt is the square root of the ISA");
}

void
run_sqrt(void)
{
   test_sqrt();
}
