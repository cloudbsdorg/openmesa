/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cvt_pack.c: the feature test of libnvptx: cvt.rn.f16x2.f32 and
 * cvt.rn.bf16x2.f32 of two f32 into the halves of a register (the first source
 * is the upper half).  The reference is the host: the conversion of the
 * compiler to _Float16, and the rounding of the upper 16 bits of an f32 to
 * nearest even for bf16.  A NaN agrees with any NaN of the half.
 */

#include <math.h>
#include <string.h>

#include "features_test.h"

#define RANDOM_CASES 300
#define HALF_BITS 16
#define F16_EXP_MASK 0x7c00u
#define F16_MANT_MASK 0x03ffu
#define BF16_EXP_MASK 0x7f80u
#define BF16_MANT_MASK 0x007fu

static const uint32_t edges[] = {
   0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u,
   0x7fc00000u, 0x477fe000u, 0x477ff000u, 0x47800000u, 0x38800000u, 0x33800000u,
   0x33000000u, 0x00000001u, 0x7f7fffffu, 0x3f801000u, 0x3f808000u, 0x3f808001u,
};

static uint16_t
ref_f16(uint32_t bits)
{
   float f = u2f(bits);
   _Float16 h = (_Float16)f;
   uint16_t out;

   memcpy(&out, &h, sizeof(out));
   return out;
}

static uint16_t
ref_bf16(uint32_t bits)
{
   if (isnan(u2f(bits)))
      return (uint16_t)((bits >> HALF_BITS) | 0x0040u);
   return (uint16_t)((bits + 0x7fffu + ((bits >> HALF_BITS) & 1)) >> HALF_BITS);
}

static bool
half_nan(uint16_t h, bool bf)
{
   return (h & (bf ? BF16_EXP_MASK : F16_EXP_MASK)) == (bf ? BF16_EXP_MASK : F16_EXP_MASK) &&
          (h & (bf ? BF16_MANT_MASK : F16_MANT_MASK));
}

static bool
same_half(uint16_t got, uint16_t want, bool bf)
{
   return got == want || (half_nan(got, bf) && half_nan(want, bf));
}

static uint32_t
next_word(uint64_t *state)
{
   *state ^= *state << 13;
   *state ^= *state >> 7;
   *state ^= *state << 17;
   return (uint32_t)(*state >> 16);
}

static void
test_cvt_pack_values(void)
{
   static const char *const types[] = { "f16x2", "bf16x2" };
   uint64_t state = 0x2545f4914f6cdd1dull;
   unsigned n = 0, bad = 0, shown = 0;

   for (unsigned t = 0; t < ARRAY_SIZE(types); t++) {
      bool bf = t == 1;

      for (unsigned i = 0; i < ARRAY_SIZE(edges) * ARRAY_SIZE(edges) + RANDOM_CASES; i++) {
         uint32_t a = i < ARRAY_SIZE(edges) * ARRAY_SIZE(edges) ? edges[i % ARRAY_SIZE(edges)] : next_word(&state);
         uint32_t b = i < ARRAY_SIZE(edges) * ARRAY_SIZE(edges) ? edges[i / ARRAY_SIZE(edges)] : next_word(&state);
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag = { 0 };
         uint64_t got = 0;
         char *body = ralloc_asprintf(ctx,
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<4>;\n\t.reg .f32 %%f<3>;\n"
            "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n\tmov.b32 %%f2, 0x%x;\n"
            "\tcvt.rn.%s.f32 %%r1, %%f1, %%f2;\n\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", a, b, types[t]);
         bool built = eval_stored(ctx, body, "k", &diag, &got);
         uint16_t want_hi = bf ? ref_bf16(a) : ref_f16(a), want_lo = bf ? ref_bf16(b) : ref_f16(b);

         if (!built || !same_half((uint16_t)(got >> HALF_BITS), want_hi, bf) ||
             !same_half((uint16_t)got, want_lo, bf)) {
            bad++;
            if (shown++ < PTX_TEST_MAX_FAILURES)
               printf("# cvt.rn.%s.f32 of %08x %08x: got %08x want %04x%04x (%s)\n", types[t], a, b,
                      (uint32_t)got, want_hi, want_lo, built ? "wrong value" : diag.msg);
         }
         n++;
         ralloc_free(ctx);
      }
   }
   check(bad == 0, "cvt.rn.f16x2.f32 and cvt.rn.bf16x2.f32 pack two rounded halves", "%u of %u cases are wrong", bad, n);
}

static void
test_cvt_pack_refused(void)
{
   static const char *const rows[] = {
      "cvt.rz.f16x2.f32 is not built\tcvt.rz.f16x2.f32 %r1, %f1, %f2;\tthe modifier rz of the instruction cvt is not supported yet",
      "cvt.rn.relu.f16x2.f32 is not built\tcvt.rn.relu.f16x2.f32 %r1, %f1, %f2;\tthe modifier relu of the packed cvt is not supported yet",
      "cvt.rn.satfinite.f16x2.f32 is not built\tcvt.rn.satfinite.f16x2.f32 %r1, %f1, %f2;\tthe modifier satfinite of the instruction cvt is not supported yet",
      "the e4m3x2 pack is not built\tcvt.rn.e4m3x2.f32 %r1, %f1, %f2;\tthe modifier e4m3x2 of the packed cvt is not supported yet",
      "the e4m3x2 pack with satfinite is not built\tcvt.rn.satfinite.e4m3x2.f32 %r1, %f1, %f2;\tthe modifier satfinite of the instruction cvt is not supported yet",
      "cvt.f16x2.f32 without .rn is refused\tcvt.f16x2.f32 %r1, %f1, %f2;\tthe packed cvt needs .rn",
      "cvt.bf16x2.f32 without .rn is refused\tcvt.bf16x2.f32 %r1, %f1, %f2;\tthe packed cvt needs .rn",
      "the e5m2x2 pack is not built\tcvt.rn.e5m2x2.f32 %r1, %f1, %f2;\tthe modifier e5m2x2 of the packed cvt is not supported yet",
      "a pack of two f64 is not built\tcvt.rn.f16x2.f64 %r1, %d1, %d2;\tthe packed cvt of three operands is cvt.rn.f16x2.f32",
   };

   refused_rows(rows, ARRAY_SIZE(rows));
}

void
run_cvt_pack(void)
{
   test_cvt_pack_values();
   test_cvt_pack_refused();
}
