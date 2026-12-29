/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cvt_f8.c: the feature test of libnvptx: cvt.rn.satfinite.{e4m3x2,e5m2x2,e2m1x2}.f32 d, a, b (PTX ISA
 * 9.7.10.24: a goes to the upper byte or nibble of d, b to the lower one).
 *
 * The reference does not come from the builder or from a table of the manual: it decodes every code of the
 * format with its definition (sign, exponent field, mantissa field, bias) and takes the nearest of them, the
 * even code at a tie, by comparing the input with the exact midpoint of two neighbours.  A value above
 * MAX_NORM gives MAX_NORM (satfinite); a NaN gives a NaN of the format, or +MAX_NORM for e2m1.  The inputs are
 * every code, every midpoint, a step above and below each midpoint, the specials and random patterns.
 * Three faults are planted in the reference (a tie to the odd code, no saturation, a NaN taken as a number): the
 * case list must find each of them.
 */

#include <math.h>
#include <string.h>

#include "features_test.h"

#define RANDOM_CASES 400
#define F32_SIGN 0x80000000u
#define MAX_CODES 128
#define F16_EXP_MASK 0x7c00u
#define F16_MANT_MASK 0x03ffu

struct fmt {
   const char *name;
   unsigned ebits, mbits, max_code, nan_code, lane_bits;
   const char *target;
};

static const struct fmt formats[] = {
   { "e4m3x2", 4, 3, 0x7e, 0x7f, 8, "sm_90" },
   { "e5m2x2", 5, 2, 0x7b, 0x7f, 8, "sm_90" },
   { "e2m1x2", 2, 1, 0x07, 0x07, 4, "sm_120a" },
};

enum fault { FAULT_NONE, FAULT_TIE_ODD, FAULT_NO_SATURATION, FAULT_NAN_AS_NUMBER };

/* The value of a code (no sign): the definition of the format, with the subnormal range below the first exponent. */
static double
value_of(const struct fmt *f, unsigned code)
{
   unsigned exp = code >> f->mbits, man = code & ((1u << f->mbits) - 1);
   int bias = (1 << (f->ebits - 1)) - 1;

   if (exp == 0)
      return ldexp((double)man, 1 - bias - (int)f->mbits);
   return ldexp((double)((1u << f->mbits) + man), (int)exp - bias - (int)f->mbits);
}

static bool
is_nan_code(const struct fmt *f, unsigned code)
{
   unsigned mag = code & ((1u << (f->ebits + f->mbits)) - 1);

   if (f->max_code == f->nan_code) /* e2m1 has no NaN: the NaN of the input gives MAX_NORM */
      return false;
   return mag > f->max_code && (f->mbits == 3 ? mag == 0x7f : (mag & 0x7c) == 0x7c && (mag & 3));
}

/* The code of the input by the definition: the nearest code, the even one at a tie. */
static unsigned
ref_code(const struct fmt *f, uint32_t bits, enum fault fault, bool *nan)
{
   float x;
   double ax;
   unsigned c = 0, sign = (bits >> 31) << (f->ebits + f->mbits), code;

   memcpy(&x, &bits, sizeof(x));
   ax = fabs((double)x);
   *nan = isnan(x) && fault != FAULT_NAN_AS_NUMBER;
   if (*nan)
      return f->nan_code;
   if (isnan(x))
      ax = 0.0;
   if (ax > value_of(f, f->max_code)) {
      code = fault == FAULT_NO_SATURATION ? 0 : f->max_code;
      return code | sign;
   }
   while (c < f->max_code && value_of(f, c + 1) <= ax)
      c++;
   if (c < f->max_code) {
      double mid = (value_of(f, c) + value_of(f, c + 1)) / 2;
      bool tie_up = fault == FAULT_TIE_ODD ? (c & 1) == 0 : (c & 1) == 1;

      c += ax > mid || (ax == mid && tie_up);
   }
   return c | sign;
}

static bool
lane_ok(const struct fmt *f, unsigned got, unsigned want, bool nan)
{
   if (!nan)
      return got == want;
   if (f->mbits == 1)
      return got == f->max_code;
   return is_nan_code(f, got);
}

static uint32_t
bits_of(double v)
{
   float x = (float)v;
   uint32_t b;

   memcpy(&b, &x, sizeof(b));
   return b;
}

/* The inputs: every code, every midpoint and the floats next to it, both signs, the specials. */
static unsigned
inputs_of(const struct fmt *f, uint32_t *in)
{
   static const uint32_t specials[] = {
      0x00000000u, 0x80000000u, 0x00000001u, 0x007fffffu, 0x00800000u, 0x7f800000u, 0xff800000u, 0x7fc00000u,
      0xffc00000u, 0x7f800001u, 0x7f7fffffu, 0xff7fffffu, 0x3f800000u, 0xbf800000u,
   };
   unsigned n = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(specials); i++)
      in[n++] = specials[i];
   for (unsigned c = 0; c <= f->max_code + 1 && n + 12 < MAX_CODES * 12; c++) {
      double v = value_of(f, c), mid = (v + value_of(f, c + 1)) / 2;
      uint32_t b[] = { bits_of(v), bits_of(mid), bits_of(nextafterf((float)mid, 0.0f)),
                       bits_of(nextafterf((float)mid, INFINITY)), bits_of(nextafterf((float)v, INFINITY)) };

      for (unsigned k = 0; k < ARRAY_SIZE(b); k++) {
         in[n++] = b[k];
         in[n++] = b[k] | F32_SIGN;
      }
   }
   return n;
}

static uint32_t
next_word(uint64_t *state)
{
   *state ^= *state << 13;
   *state ^= *state >> 7;
   *state ^= *state << 17;
   return (uint32_t)(*state >> 16);
}

static char *
kernel_of(void *ctx, const struct fmt *f, uint32_t a, uint32_t b)
{
   return ralloc_asprintf(ctx,
      ".version 9.0\n.target %s\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
      "\t.reg .b16 %%h<2>;\n\t.reg .f32 %%f<3>;\n\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n"
      "\tmov.b32 %%f2, 0x%x;\n\tcvt.rn.satfinite.%s.f32 %%h1, %%f1, %%f2;\n\tst.global.b16 [%%rd1], %%h1;\n"
      "\tret;\n}\n", f->target, a, b, f->name);
}

/* Run every pair of inputs through the builder and count the results that differ from the reference with the fault. */
static unsigned
count_wrong(const struct fmt *f, enum fault fault, const uint32_t *in, unsigned n, unsigned *cases, bool print)
{
   unsigned bad = 0, shown = 0, lane_mask = (1u << f->lane_bits) - 1;

   *cases = 0;
   for (unsigned i = 0; i + 1 < n; i += 1) {
      uint32_t a = in[i], b = in[(i * 7 + 3) % n];
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag = { 0 };
      uint64_t got = 0;
      bool nan_hi, nan_lo;
      unsigned want_hi = ref_code(f, a, fault, &nan_hi), want_lo = ref_code(f, b, fault, &nan_lo);
      bool built = eval_stored_text(ctx, kernel_of(ctx, f, a, b), "k", &diag, &got);
      bool ok = built && lane_ok(f, (unsigned)(got >> f->lane_bits) & lane_mask, want_hi, nan_hi) &&
                lane_ok(f, (unsigned)got & lane_mask, want_lo, nan_lo) && (got >> (2 * f->lane_bits)) == 0;

      (*cases)++;
      if (!ok) {
         bad++;
         if (print && shown++ < PTX_TEST_MAX_FAILURES)
            printf("# cvt.rn.satfinite.%s.f32 of %08x %08x: got %#x want %02x %02x (%s)\n", f->name, a, b,
                   (unsigned)got, want_hi, want_lo, built ? "wrong value" : diag.msg);
      }
      ralloc_free(ctx);
   }
   return bad;
}

static void
test_cvt_f8_values(void)
{
   static const char *const fault_names[] = { "", "ties go to the odd code", "no saturation", "a NaN taken as a number" };
   uint64_t state = 0x2545f4914f6cdd1dull;

   for (unsigned t = 0; t < ARRAY_SIZE(formats); t++) {
      const struct fmt *f = &formats[t];
      uint32_t in[MAX_CODES * 12 + RANDOM_CASES];
      unsigned n = inputs_of(f, in), cases, planted_cases;

      for (unsigned i = 0; i < RANDOM_CASES; i++)
         in[n++] = (i & 1) ? next_word(&state) : bits_of(ldexp((double)(int32_t)next_word(&state), -24));
      unsigned bad = count_wrong(f, FAULT_NONE, in, n, &cases, true);

      check(bad == 0, "cvt.rn.satfinite.f32 to the 8-bit and 4-bit float formats: nearest even, saturated, NaN of the format",
            "%s: %u of %u cases are wrong", f->name, bad, cases);
      for (enum fault k = FAULT_TIE_ODD; k <= FAULT_NAN_AS_NUMBER; k++)
         check(count_wrong(f, k, in, n, &planted_cases, false) > 0, "the cases of cvt.satfinite find a planted fault of the reference",
               "%s: not found: %s", f->name, fault_names[k]);
   }
}

/* cvt.rn.f16x2.<format> d, a: every code in both lanes, against the decoded value as a half (exact). */
static unsigned
count_wrong_decode(const struct fmt *f, bool flush_subnormals, bool print)
{
   unsigned bad = 0, shown = 0, lanes = 1u << f->lane_bits, sign_bit = 1u << (f->ebits + f->mbits);

   for (unsigned v = 0; v < lanes * lanes; v += (f->lane_bits == 4 ? 1 : 37)) {
      unsigned code[2] = { v >> f->lane_bits, v & (lanes - 1) }, want[2];
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag = { 0 };
      uint64_t got = 0;
      char *text = ralloc_asprintf(ctx, ".version 9.0\n.target %s\n.address_size 64\n.visible .entry k(.param .u64 p)\n{\n"
         "\t.reg .b64 %%rd<2>;\n\t.reg .b16 %%h<2>;\n\t.reg .b8 %%hb<2>;\n\t.reg .b32 %%r<3>;\n\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%r2, %u;\n"
         "\tcvt.u16.u32 %%h1, %%r2;\n\tcvt.u8.u32 %%hb1, %%r2;\n\tcvt.rn.f16x2.%s %%r1, %s;\n\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
         f->target, v, f->name, f->lane_bits == 4 ? "%hb1" : "%h1");
      bool built = eval_stored_text(ctx, text, "k", &diag, &got), ok = built;

      for (unsigned k = 0; k < 2 && ok; k++) {
         double x = (code[k] & sign_bit ? -1.0 : 1.0) * value_of(f, code[k] & (sign_bit - 1));
         _Float16 h = (_Float16)(flush_subnormals && fabs(x) < 0x1p-14 ? 0.0 : x);
         uint16_t hb, g = (uint16_t)(got >> (k ? 0 : 16));

         memcpy(&hb, &h, sizeof(hb));
         want[k] = hb;
         if (is_nan_code(f, code[k]))
            ok = (g & F16_EXP_MASK) == F16_EXP_MASK && (g & F16_MANT_MASK);
         else
            ok = g == hb;
      }
      if (!ok) {
         bad++;
         if (print && shown++ < PTX_TEST_MAX_FAILURES)
            printf("# cvt.rn.f16x2.%s of %02x: got %08x want %04x%04x (%s)\n", f->name, v, (uint32_t)got, want[0], want[1],
                   built ? "wrong value" : diag.msg);
      }
      ralloc_free(ctx);
   }
   return bad;
}

static void
test_cvt_f8_decode(void)
{
   for (unsigned t = 0; t < ARRAY_SIZE(formats); t++) {
      unsigned bad = count_wrong_decode(&formats[t], false, true);

      check(bad == 0, "cvt.rn.f16x2 from the 8-bit and 4-bit float formats is exact: every code, in both lanes",
            "%s: %u are wrong", formats[t].name, bad);
      check(count_wrong_decode(&formats[t], true, false) > 0, "the cases of the decode find a planted fault of the reference (subnormals flushed)",
            "%s: not found", formats[t].name);
   }
}

static void
test_cvt_f8_refused(void)
{
   static const char *const rows[] = {
      "without .satfinite\tcvt.rn.e4m3x2.f32 %r1, %f1, %f2;\tthe cvt to e4m3x2 is built as cvt.rn.satfinite.<format>.f32 d, a, b only",
      "without .rn\tcvt.satfinite.e5m2x2.f32 %r1, %f1, %f2;\tthe cvt to e5m2x2 is built as cvt.rn.satfinite.<format>.f32 d, a, b only",
      "with .relu\tcvt.rn.satfinite.relu.e4m3x2.f32 %r1, %f1, %f2;\tthe modifier relu of the cvt to e4m3x2 is not supported yet",
      "with .rz\tcvt.rz.satfinite.e4m3x2.f32 %r1, %f1, %f2;\tthe modifier rz of the cvt to e4m3x2 is not supported yet",
      "with .pzo\tcvt.rn.satfinite.pzo.e5m2x2.f32 %r1, %f1, %f2;\tthe modifier pzo of the cvt to e5m2x2 is not supported yet",
      "from f16x2\tcvt.rn.satfinite.e4m3x2.f16x2 %r1, %r2;\tthe modifier f16x2 of the cvt to e4m3x2 is not supported yet",
      "from bf16x2\tcvt.rn.satfinite.e4m3x2.bf16x2 %r1, %r2;\tthe modifier bf16x2 of the cvt to e4m3x2 is not supported yet",
      "the decode with .relu\tcvt.rn.relu.f16x2.e4m3x2 %r1, %h1;\tthe modifier relu of the cvt from e4m3x2 is not supported yet",
      "the decode without .rn\tcvt.f16x2.e4m3x2 %r1, %h1;\tthe cvt from e4m3x2 is built as cvt.rn.f16x2.<format> d, a only",
      "the decode to bf16x2\tcvt.rn.bf16x2.e4m3x2 %r1, %h1;\tthe modifier bf16x2 of the cvt from e4m3x2 is not supported yet",
      "with one source\tcvt.rn.satfinite.e4m3x2.f32 %r1, %f1;\tthe cvt to e4m3x2 is built as cvt.rn.satfinite.<format>.f32 d, a, b only",
   };

   refused_rows_on(".target sm_90", rows, ARRAY_SIZE(rows));
   refused_insn_on(".target sm_80", "e4m3x2 below sm_89", "cvt.rn.satfinite.e4m3x2.f32 %r1, %f1, %f2;",
                   "cvt.rn.satfinite.e4m3x2.f32 needs a target of sm_89 or higher");
   refused_insn_on(".target sm_100", "e2m1x2 on a target that is not specific", "cvt.rn.satfinite.e2m1x2.f32 %r1, %f1, %f2;",
                   "needs an architecture-specific or family-specific target");
   refused_insn_on(".target sm_90a", "e2m1x2 below sm_100", "cvt.rn.satfinite.e2m1x2.f32 %r1, %f1, %f2;",
                   "cvt.rn.satfinite.e2m1x2.f32 needs a target of sm_100 or higher");
}

void
run_cvt_f8(void)
{
   test_cvt_f8_values();
   test_cvt_f8_decode();
   test_cvt_f8_refused();
}
