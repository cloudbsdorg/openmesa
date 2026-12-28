/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/minmax3.c: the feature test of libnvptx: min and max of three f32
 * values (PTX ISA 8.8, sm_100), against the host.  The reference is the
 * pseudo-code of the ISA written in C over the sign bits and isnan, with no
 * use of fmaxf (whose zeros are not the zeros of the ISA).
 */

#include <math.h>

#include "features_test.h"

#define CANONICAL_NAN 0x7fffffffu

/* One mode of the instruction: its modifiers and what they mean. */
struct mode3 {
   const char *mods; /* ".ftz.NaN" */
   bool ftz, nan, use_abs;
};

static const struct mode3 modes_full[] = { { "", false, false, false } };
static const struct mode3 modes_cut[] = {
   { ".NaN", false, true, false },     { ".abs", false, false, true },
   { ".ftz", true, false, false },     { ".ftz.NaN.abs", true, true, true },
};

/* The two-input rule: x and y are floats, the result is a float. */
static float
two_inputs(float x, float y, bool is_max, bool nan)
{
   bool both_zero = x == 0.0f && y == 0.0f;

   if (nan && (isnan(x) || isnan(y)))
      return u2f(CANONICAL_NAN);
   if (isnan(x) && isnan(y))
      return u2f(CANONICAL_NAN);
   if (isnan(x))
      return y;
   if (isnan(y))
      return x;
   if (both_zero) /* +0.0 is larger than -0.0 */
      return (is_max ? signbit(x) && signbit(y) : signbit(x) || signbit(y)) ? -0.0f : 0.0f;
   return is_max ? (x > y ? x : y) : (x < y ? x : y);
}

/* A denormal flushes to the zero of its sign. */
static float
flushed(float x)
{
   return fpclassify(x) == FP_SUBNORMAL ? copysignf(0.0f, x) : x;
}

static uint32_t
ref_minmax3(const uint32_t in[3], bool is_max, const struct mode3 *m)
{
   float v[3], d;

   for (unsigned i = 0; i < 3; i++) {
      v[i] = u2f(in[i]);
      v[i] = m->ftz ? flushed(v[i]) : v[i];
      v[i] = m->use_abs ? fabsf(v[i]) : v[i];
   }
   d = two_inputs(two_inputs(v[0], v[1], is_max, m->nan), v[2], is_max, m->nan);
   d = m->ftz ? flushed(d) : d;
   return isnan(d) ? CANONICAL_NAN : f2u(d);
}

static const uint32_t values[] = {
   0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x40000000u,
   0x7fc00000u, 0x7f800000u, 0xff800000u, 0x00000001u, 0x80000001u,
};

/* The cases of a mode: every triple of the first count values (NaN and denormals among them). */
static void
run_mode(const struct mode3 *m, unsigned count, bool is_max, unsigned *n, unsigned *bad)
{
   unsigned shown = 0;

   for (unsigned i = 0; i < count * count * count; i++) {
      const uint32_t in[3] = { values[i % count], values[(i / count) % count],
                               values[i / (count * count)] };
      char *body = ralloc_asprintf(NULL,
         ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .f32 %%f<5>;\n"
         "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n\tmov.b32 %%f2, 0x%x;\n"
         "\tmov.b32 %%f3, 0x%x;\n\t%s%s.f32 %%f4, %%f1, %%f2, %%f3;\n"
         "\tst.global.b32 [%%rd1], %%f4;\n\tret;\n}\n",
         in[0], in[1], in[2], is_max ? "max" : "min", m->mods);

      if (!eval_case(body, "k", ref_minmax3(in, is_max, m), &shown, "%s%s of %08x %08x %08x",
                     is_max ? "max" : "min", m->mods, in[0], in[1], in[2]))
         (*bad)++;
      (*n)++;
      ralloc_free(body);
   }
}

static void
test_minmax3_values(void)
{
   unsigned n = 0, bad = 0;

   for (unsigned is_max = 0; is_max < 2; is_max++) {
      run_mode(&modes_full[0], ARRAY_SIZE(values), is_max, &n, &bad);
      for (unsigned m = 0; m < ARRAY_SIZE(modes_cut); m++)
         run_mode(&modes_cut[m], ARRAY_SIZE(values), is_max, &n, &bad);
   }
   check(bad == 0, "min and max of three f32 values are the rule of the ISA",
         "%u of %u cases are wrong", bad, n);
}

static void
test_minmax3_refused(void)
{
   static const struct ptx_refusal cases[] = {
      { "max.xorsign.abs of three inputs", "max.xorsign.abs.f32 %f1, %f2, %f3, %f1;",
        "the modifier xorsign is not a form of max with three inputs" },
      { "min of three f64", "min.f64 %d1, %d2, %d1, %d2;",
        "min with three inputs exists for f32 only" },
      { "min of three integers", "min.s32 %r1, %r2, %r3, %r1;",
        "min with three inputs exists for f32 only" },
      { "min.relu of three inputs", "min.relu.f32 %f1, %f2, %f3, %f1;",
        "the modifier relu is not a form of min with three inputs" },
      { "min.rna of three inputs", "min.rna.f32 %f1, %f2, %f3, %f1;",
        "the modifier rna of the instruction min is not supported yet" },
      { "max.satfinite of three inputs", "max.satfinite.f32 %f1, %f2, %f3, %f1;",
        "the modifier satfinite of the instruction max is not supported yet" },
   };

   refused_table(cases, ARRAY_SIZE(cases));
}

void
run_minmax3(void)
{
   test_minmax3_values();
   test_minmax3_refused();
}
