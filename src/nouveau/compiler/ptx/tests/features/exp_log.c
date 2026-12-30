/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/exp_log.c: the feature test of libnvptx: ex2.approx and
 * lg2.approx of an f32, against the host.  The special values are exact (the
 * table of the ISA); the others agree with the correctly rounded exp2 and
 * log2 of the host (computed in double) to within the bounds the published
 * ISA gives, named below.  .ftz flushes a denormal input and a denormal
 * result.
 */

#include <float.h>
#include <math.h>

#include "features_test.h"

/* PTX ISA, ex2.approx.f32: "the maximum ulp error is 2 ulp from the correctly rounded result". */
#define EX2_MAX_ULPS 2
/*
 * PTX ISA, lg2.approx.f32: the maximum absolute error is 2^-22 for an input in
 * (0.5, 2), and for the positive finite inputs outside that interval the
 * maximum relative error is 2^-22.
 */
#define LG2_ERROR 0x1p-22
#define LG2_NEAR_ONE_LOW 0.5
#define LG2_NEAR_ONE_HIGH 2.0
/* PTX ISA, rsqrt.approx.f32: "the maximum relative error over the entire positive finite floating-point range is 2^-22.9". */
#define RSQRT_ERROR_LOG2 (-22.9)

static const uint32_t inputs[] = {
   0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x40000000u, 0x3f000000u,
   0x41200000u, 0xc1200000u, 0x42c80000u, 0xc2c80000u, 0x43000000u, 0xc3160000u,
   0x7f800000u, 0xff800000u, 0x7fc00000u, 0x00000001u, 0x80000001u, 0x007fffffu,
   0x00800000u, 0x3fb8aa3bu, 0x3f317218u, 0x40490fdbu, 0xc2fc0000u, 0xc2fb0000u,
   0xc2fe0000u, 0xc30c0000u, 0xc3150000u, /* 2^-127, 2^-140, 2^-149: a denormal result */
};

static uint32_t
ulp_distance(uint32_t a, uint32_t b)
{
   int64_t da = (a & 0x80000000u) ? -(int64_t)(a & 0x7fffffffu) : (int64_t)a;
   int64_t db = (b & 0x80000000u) ? -(int64_t)(b & 0x7fffffffu) : (int64_t)b;

   return (uint32_t)(da > db ? da - db : db - da);
}

/* The correctly rounded result for the input, with the flush of .ftz before and after (in double). */
static double
host_result(char kind, bool ftz, float x)
{
   double r;

   x = ftz && fpclassify(x) == FP_SUBNORMAL ? copysignf(0.0f, x) : x;
   r = kind == 'e' ? exp2((double)x) : kind == 'r' ? 1.0 / sqrt((double)x) : log2((double)x);
   return ftz && fabs(r) < (double)FLT_MIN && !isnan(r) ? copysign(0.0, r) : r;
}

/* The bound of the ISA for one input: true when the answer is within it. */
static bool
within_bound(char kind, double x, uint32_t got, double want)
{
   float g = u2f(got);
   double error;

   if (isnan(want) || isnan(g))
      return isnan(want) && isnan(g);
   if (isinf(want) || want == 0.0 || isinf(g))
      return got == f2u((float)want) || (want == 0.0 && g == 0.0);
   if (kind == 'e')
      return ulp_distance(got, f2u((float)want)) <= EX2_MAX_ULPS;
   error = fabs((double)g - want);
   if (kind == 'r')
      return error <= fabs(want) * exp2(RSQRT_ERROR_LOG2);
   if (x > LG2_NEAR_ONE_LOW && x < LG2_NEAR_ONE_HIGH)
      return error <= LG2_ERROR;
   return error <= fabs(want) * LG2_ERROR;
}

/* The bound of rsqrt is that of the ISA and no larger: 1.75 is a value whose ulp is 2^-23, so two ulps are 1.36e-7 (above 2^-22.9 = 1.277e-7). */
static void
test_rsqrt_bound(void)
{
   uint32_t want = f2u(1.75f);

   check(within_bound('r', 0.0, want, 1.75) && within_bound('r', 0.0, want + 1, 1.75) &&
            !within_bound('r', 0.0, want + 2, 1.75) && !within_bound('r', 0.0, want - 2, 1.75),
         "the bound of rsqrt.approx is 2^-22.9 relative: one ulp of 1.75 is within it, two are not", "");
}

static void
test_exp_log_values(void)
{
   static const char *const forms[] = { "ex2.approx", "lg2.approx", "ex2.approx.ftz", "lg2.approx.ftz",
                                        "rsqrt.approx", "rsqrt.approx.ftz" };
   unsigned n = 0, bad = 0, shown = 0;

   for (unsigned f = 0; f < ARRAY_SIZE(forms); f++) {
      char kind = forms[f][0] == 'e' ? 'e' : forms[f][0] == 'r' ? 'r' : 'l';
      bool ftz = strstr(forms[f], ".ftz") != NULL;

      for (unsigned i = 0; i < ARRAY_SIZE(inputs); i++) {
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag = { 0 };
         uint64_t got = 0;
         char *body = ralloc_asprintf(ctx,
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .f32 %%f<3>;\n"
            "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n\t%s.f32 %%f2, %%f1;\n"
            "\tst.global.b32 [%%rd1], %%f2;\n\tret;\n}\n", inputs[i], forms[f]);
         bool built = eval_stored(ctx, body, "k", &diag, &got);
         double want = host_result(kind, ftz, u2f(inputs[i]));

         if (!built || !within_bound(kind, ftz && fpclassify(u2f(inputs[i])) == FP_SUBNORMAL ? 0.0 : u2f(inputs[i]), (uint32_t)got, want)) {
            bad++;
            if (shown++ < PTX_TEST_MAX_FAILURES)
               printf("# %s of %08x: got %08x want %08x (%s)\n", forms[f], inputs[i],
                      (uint32_t)got, f2u((float)want), built ? "wrong value" : diag.msg);
         }
         n++;
         ralloc_free(ctx);
      }
   }
   check(bad == 0, "ex2.approx and lg2.approx are the base-2 exponential and logarithm", "%u of %u cases are wrong", bad, n);
}

/*
 * PTX ISA, sin.approx.f32 and cos.approx.f32: the maximum absolute error is
 * 2^-20.9 for an input in [-100 pi, 100 pi].  The test models the hardware
 * unit by the exact sine of the angle it is given (the evaluator of the test
 * is the host), so it checks what the builder does before the unit: the
 * reduction of the angle from sm_70 on, and the angle handed over as it is
 * below.  The error of the unit itself is for a card.  Both generations are
 * run: sm_70 is the first with the reduction.
 */
#define SINCOS_ERROR_LOG2 (-20.9)
#define SINCOS_ERROR exp2(SINCOS_ERROR_LOG2)
#define SINCOS_RANGE (100.0 * M_PI)
#define SINCOS_STEPS 997

/* The target and the flush of the module that sincos_value builds. */
static const char *sincos_target = "sm_120";
static const char *sincos_mods = "approx";

static bool
sincos_value(bool is_sin, uint32_t in, uint32_t *got, char *why, size_t why_size)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   uint64_t value = 0;
   char *text = ralloc_asprintf(ctx,
      ".version 9.0\n.target %s\n.address_size 64\n"
      ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .f32 %%f<3>;\n"
      "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n\t%s.%s.f32 %%f2, %%f1;\n"
      "\tst.global.b32 [%%rd1], %%f2;\n\tret;\n}\n", sincos_target, in,
      is_sin ? "sin" : "cos", sincos_mods);
   bool built = eval_stored_text(ctx, text, "k", &diag, &value);

   snprintf(why, why_size, "%s", built ? "wrong value" : diag.msg);
   *got = (uint32_t)value;
   ralloc_free(ctx);
   return built;
}

static void
test_sincos_values(void)
{
   unsigned n = 0, bad = 0, shown = 0, i, k;

   for (k = 0; k < 2; k++) {
      bool is_sin = k == 0;

      for (i = 0; i < 2 * SINCOS_STEPS; i++) {
         /* a sweep of the range, with the points near multiples of pi/2 and the ends */
         double t = (double)(i % SINCOS_STEPS) / (SINCOS_STEPS - 1);
         double x = (i / SINCOS_STEPS ? -1.0 : 1.0) * t * SINCOS_RANGE;
         float xf = (float)x;
         uint32_t got;
         char why[160];
         bool built = sincos_value(is_sin, f2u(xf), &got, why, sizeof(why));
         double want = is_sin ? sin((double)xf) : cos((double)xf);

         n++;
         if (!built || !(fabs((double)u2f(got) - want) <= SINCOS_ERROR)) {
            bad++;
            if (shown++ < PTX_TEST_MAX_FAILURES)
               printf("# %s.approx of %.9g: got %.9g want %.9g (%s)\n", is_sin ? "sin" : "cos",
                      (double)xf, (double)u2f(got), want, why);
         }
      }
      /* the multiples of pi/2 and of pi, and one ulp around them */
      for (i = 1; i <= 2 * 100; i += 7) {
         float c = (float)(i * M_PI / 2.0);
         float around[3] = { nextafterf(c, 0.0f), c, nextafterf(c, 1e30f) };
         unsigned j;

         for (j = 0; j < 3; j++) {
            uint32_t got;
            char why[160];
            bool built = sincos_value(is_sin, f2u(around[j]), &got, why, sizeof(why));
            double want = is_sin ? sin((double)around[j]) : cos((double)around[j]);

            n++;
            if (!built || !(fabs((double)u2f(got) - want) <= SINCOS_ERROR)) {
               bad++;
               if (shown++ < PTX_TEST_MAX_FAILURES)
                  printf("# %s.approx of %.9g: got %.9g want %.9g (%s)\n", is_sin ? "sin" : "cos",
                         (double)around[j], (double)u2f(got), want, why);
            }
         }
      }
   }
   check(bad == 0, "sin.approx and cos.approx keep the angle within 2^-20.9 over [-100 pi, 100 pi]",
         "%s: %u of %u cases are wrong", sincos_target, bad, n);
}

/* .ftz flushes a denormal angle before the unit: sin of 1 ulp is +0, not the denormal. */
static void
test_sincos_ftz(void)
{
   static const uint32_t denormals[] = { 0x00000001u, 0x007fffffu, 0x80000001u };
   unsigned i, bad = 0;

   sincos_mods = "approx.ftz";
   for (i = 0; i < ARRAY_SIZE(denormals); i++) {
      uint32_t got;
      char why[160];
      bool built = sincos_value(true, denormals[i], &got, why, sizeof(why));

      if (!built || (got & 0x7fffffffu) != 0) {
         bad++;
         printf("# sin.approx.ftz of %08x: got %08x (%s)\n", denormals[i], got, why);
      }
      built = sincos_value(false, denormals[i], &got, why, sizeof(why));
      if (!built || got != f2u(1.0f)) {
         bad++;
         printf("# cos.approx.ftz of %08x: got %08x (%s)\n", denormals[i], got, why);
      }
   }
   sincos_mods = "approx";
   check(bad == 0, "sin.approx.ftz flushes a denormal angle to zero and cos.approx.ftz gives one",
         "%u of %zu cases are wrong", bad, 2 * ARRAY_SIZE(denormals));
}

static void
test_sincos_special(void)
{
   static const struct { const char *name; uint32_t in; bool nan; float want; } rows[] = {
      { "sin", 0x7f800000u, true, 0 }, { "sin", 0xff800000u, true, 0 }, { "sin", 0x7fc00000u, true, 0 },
      { "cos", 0x7f800000u, true, 0 }, { "cos", 0xff800000u, true, 0 }, { "cos", 0x7fc00000u, true, 0 },
      { "sin", 0x00000000u, false, 0.0f }, { "cos", 0x00000000u, false, 1.0f },
   };
   unsigned i, bad = 0;

   for (i = 0; i < ARRAY_SIZE(rows); i++) {
      uint32_t got;
      char why[160];
      bool built = sincos_value(rows[i].name[0] == 's', rows[i].in, &got, why, sizeof(why));
      float g = u2f(got);

      if (!built || (rows[i].nan ? !isnan(g) : fabsf(g - rows[i].want) > SINCOS_ERROR)) {
         bad++;
         printf("# %s.approx of %08x: got %08x (%s)\n", rows[i].name, rows[i].in, got, why);
      }
   }
   check(bad == 0, "sin.approx and cos.approx of an infinity or a NaN are a NaN, of zero as the ISA says",
         "%u of %zu cases are wrong", bad, ARRAY_SIZE(rows));
}

static void
test_exp_log_refused(void)
{
   static const char *const rows[] = {
      "sin without a form\tsin.f32 %f1, %f2;\tsin.f32 needs the form .approx",
      "cos of an f64\tcos.approx.f64 %d1, %d2;\tthe instruction cos is supported for f32 only",
      "sin with a rounding\tsin.approx.rn.f32 %f1, %f2;\tthe modifier rn",
      "ex2 without a form\tex2.f32 %f1, %f2;\tex2.f32 needs the form .approx",
      "lg2 without a form\tlg2.ftz.f32 %f1, %f2;\tlg2.f32 needs the form .approx",
      "ex2 of an f64\tex2.approx.f64 %d1, %d2;\tthe instruction ex2 is supported for f32 only",
      "ex2 of an f16\tex2.approx.f16 %r1, %r2;\tthe instruction ex2 is supported for f32 only",
      "ex2 with a rounding\tex2.approx.rn.f32 %f1, %f2;\tthe modifier rn",
      "ex2 with three operands\tex2.approx.f32 %f1, %f2, %f3;\ttakes 2 operands",
   };

   refused_rows(rows, ARRAY_SIZE(rows));
}

void
run_exp_log(void)
{
   test_rsqrt_bound();
   ev_mufu_flushes = true;
   test_exp_log_values();
   ev_mufu_flushes = false;
   sincos_target = "sm_120";
   test_sincos_values();
   sincos_target = "sm_70";
   test_sincos_values();
   sincos_target = "sm_61";
   test_sincos_values();
   sincos_target = "sm_120";
   test_sincos_ftz();
   test_sincos_special();
   test_exp_log_refused();
}
