/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/bitops.c: the feature test of libnvptx: popc, clz, brev, abs and
 * copysign, each against a reference computed on the host, and the forms the
 * builder refuses.  All of them are exact in the PTX ISA, so every result is
 * compared bit for bit.
 */

#include "features_test.h"

#define SIGN32 0x80000000u
#define SIGN64 0x8000000000000000ull
#define EXP32 0x7f800000u
#define EXP64 0x7ff0000000000000ull

static unsigned
ref_popc(uint64_t x)
{
   unsigned n = 0;

   for (; x; x >>= 1)
      n += x & 1;
   return n;
}

/* The leading zeros of the low "bits" bits of x: all of them for zero. */
static unsigned
ref_clz(uint64_t x, unsigned bits)
{
   unsigned n = 0;

   while (n < bits && !((x >> (bits - 1 - n)) & 1))
      n++;
   return n;
}

static uint64_t
ref_brev(uint64_t x, unsigned bits)
{
   uint64_t r = 0;
   unsigned i;

   for (i = 0; i < bits; i++)
      r |= ((x >> i) & 1) << (bits - 1 - i);
   return r;
}

/* The values every width of the integer forms is tried with. */
static unsigned
int_values(uint64_t *v, unsigned bits)
{
   uint64_t state = bits, mask = bits == MATH_WIDE ? ~0ull : 0xffffffffull;
   unsigned n = 0, i;

   v[n++] = 0;
   v[n++] = 1;
   v[n++] = mask;
   v[n++] = (mask >> 1) + 1; /* the sign bit alone */
   v[n++] = mask >> 1;
   v[n++] = 0x0f0f0f0f0f0f0f0full & mask;
   v[n++] = 0x00000000ffff0000ull & mask;
   v[n++] = 0xffffffff00000000ull & mask;
   for (i = 0; i < 12; i++)
      v[n++] = lcg_next(&state) & mask;
   return n;
}

static void
test_int_forms(void)
{
   static const unsigned widths[] = { 32, MATH_WIDE };
   struct tally pc = { 0, 0, 0 }, lz = { 0, 0, 0 }, br = { 0, 0, 0 };
   unsigned w, i;

   for (w = 0; w < ARRAY_SIZE(widths); w++) {
      unsigned bits = widths[w];
      uint64_t v[32], got;
      unsigned n = int_values(v, bits);
      char why[96] = "";
      const char *sfx = bits == MATH_WIDE ? "b64" : "b32";

      for (i = 0; i < n; i++) {
         char op[24];

         snprintf(op, sizeof(op), "popc.%s", sfx);
         pc.n++;
         if (!eval_op(&(struct math_op){ op, bits, 32, 1 }, v[i], 0, &got, why, sizeof(why)) ||
             got != ref_popc(v[i]))
            tally_fail(&pc, "%s %#llx: got %#llx want %u (%s)", op,
                       (unsigned long long)v[i], (unsigned long long)got,
                       ref_popc(v[i]), why);

         snprintf(op, sizeof(op), "clz.%s", sfx);
         lz.n++;
         if (!eval_op(&(struct math_op){ op, bits, 32, 1 }, v[i], 0, &got, why, sizeof(why)) ||
             got != ref_clz(v[i], bits))
            tally_fail(&lz, "%s %#llx: got %#llx want %u (%s)", op,
                       (unsigned long long)v[i], (unsigned long long)got,
                       ref_clz(v[i], bits), why);

         snprintf(op, sizeof(op), "brev.%s", sfx);
         br.n++;
         if (!eval_op(&(struct math_op){ op, bits, bits, 1 }, v[i], 0, &got, why, sizeof(why)) ||
             got != ref_brev(v[i], bits))
            tally_fail(&br, "%s %#llx: got %#llx want %#llx (%s)", op,
                       (unsigned long long)v[i], (unsigned long long)got,
                       (unsigned long long)ref_brev(v[i], bits), why);
      }
   }

   check(pc.bad == 0, "popc counts the one bits of 32 and 64 bits",
         "%u of %u cases are wrong", pc.bad, pc.n);
   check(lz.bad == 0, "clz counts the leading zeros, 32 and 64 for zero",
         "%u of %u cases are wrong", lz.bad, lz.n);
   check(br.bad == 0, "brev reverses the bits of 32 and 64 bits",
         "%u of %u cases are wrong", br.bad, br.n);
}

/* abs of the signed integers: the most negative value stays itself. */
static void
test_abs_int(void)
{
   static const int64_t s[] = { 0, 1, -1, 5, -5, 0x7fffffffll, -0x7fffffffll,
                                -0x80000000ll, 0x123456789ll, -0x123456789ll,
                                INT64_MAX, INT64_MIN };
   struct tally t32 = { 0, 0, 0 }, t64 = { 0, 0, 0 };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(s); i++) {
      uint64_t got;
      char why[96] = "";
      int32_t s32 = (int32_t)s[i];
      uint32_t want32 = s32 < 0 ? 0u - (uint32_t)s32 : (uint32_t)s32;
      uint64_t want64 = s[i] < 0 ? 0ull - (uint64_t)s[i] : (uint64_t)s[i];

      t32.n++;
      if (!eval_op(&(struct math_op){ "abs.s32", 32, 32, 1 }, (uint32_t)s32, 0, &got, why,
                   sizeof(why)) || got != want32)
         tally_fail(&t32, "abs.s32 %d: got %#llx want %#x (%s)", s32,
                    (unsigned long long)got, want32, why);

      t64.n++;
      if (!eval_op(&(struct math_op){ "abs.s64", MATH_WIDE, MATH_WIDE, 1 }, (uint64_t)s[i], 0, &got,
                   why, sizeof(why)) || got != want64)
         tally_fail(&t64, "abs.s64 %lld: got %#llx want %#llx (%s)",
                    (long long)s[i], (unsigned long long)got,
                    (unsigned long long)want64, why);
   }

   check(t32.bad == 0, "abs.s32 is the magnitude, the most negative stays",
         "%u of %u cases are wrong", t32.bad, t32.n);
   check(t64.bad == 0, "abs.s64 is the magnitude, the most negative stays",
         "%u of %u cases are wrong", t64.bad, t64.n);
}

/* The floats: NaN, infinity, signed zero and the denormals. */
static const uint32_t f32_vals[] = {
   0x00000000u, 0x80000000u, 0x00000001u, 0x80000001u, 0x007fffffu,
   0x807fffffu, 0x00800000u, 0x3f800000u, 0xbf800000u, 0x7f7fffffu,
   0xff7fffffu, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u,
   0x7fa00001u, 0xffbfffffu,
};

static const uint64_t f64_vals[] = {
   0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull,
   0x8000000000000001ull, 0x000fffffffffffffull, 0x800fffffffffffffull,
   0x0010000000000000ull, 0x3ff0000000000000ull, 0xbff0000000000000ull,
   0x7fefffffffffffffull, 0xffefffffffffffffull, 0x7ff0000000000000ull,
   0xfff0000000000000ull, 0x7ff8000000000000ull, 0xfff8000000000000ull,
   0x7ff4000000000001ull,
};

static void
test_abs_float(void)
{
   struct tally t32 = { 0, 0, 0 }, tz = { 0, 0, 0 }, t64 = { 0, 0, 0 };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(f32_vals); i++) {
      uint64_t got;
      char why[96] = "";
      uint32_t x = f32_vals[i], want = x & ~SIGN32;
      /* .ftz flushes a denormal to zero first, and abs clears the sign. */
      uint32_t want_ftz = (x & EXP32) == 0 ? 0 : want;

      t32.n++;
      if (!eval_op(&(struct math_op){ "abs.f32", 32, 32, 1 }, x, 0, &got, why, sizeof(why)) ||
          got != want)
         tally_fail(&t32, "abs.f32 %#x: got %#llx want %#x (%s)", x,
                    (unsigned long long)got, want, why);

      tz.n++;
      if (!eval_op(&(struct math_op){ "abs.ftz.f32", 32, 32, 1 }, x, 0, &got, why, sizeof(why)) ||
          got != want_ftz)
         tally_fail(&tz, "abs.ftz.f32 %#x: got %#llx want %#x (%s)", x,
                    (unsigned long long)got, want_ftz, why);
   }
   for (i = 0; i < ARRAY_SIZE(f64_vals); i++) {
      uint64_t got, x = f64_vals[i], want = x & ~SIGN64;
      char why[96] = "";

      t64.n++;
      if (!eval_op(&(struct math_op){ "abs.f64", MATH_WIDE, MATH_WIDE, 1 }, x, 0, &got, why,
                   sizeof(why)) || got != want)
         tally_fail(&t64, "abs.f64 %#llx: got %#llx want %#llx (%s)",
                    (unsigned long long)x, (unsigned long long)got,
                    (unsigned long long)want, why);
   }

   check(t32.bad == 0, "abs.f32 clears the sign and keeps a NaN payload",
         "%u of %u cases are wrong", t32.bad, t32.n);
   check(tz.bad == 0, "abs.ftz.f32 flushes a denormal to +0",
         "%u of %u cases are wrong", tz.bad, tz.n);
   check(t64.bad == 0, "abs.f64 clears the sign and keeps a NaN payload",
         "%u of %u cases are wrong", t64.bad, t64.n);
}

/*
 * copysign d, a, b: the sign bit of a on the value of b (the PTX ISA's
 * wording), so the sign comes from the first source.
 */
static void
test_copysign(void)
{
   struct tally t32 = { 0, 0, 0 }, t64 = { 0, 0, 0 };
   unsigned i, j;

   for (i = 0; i < ARRAY_SIZE(f32_vals); i++) {
      for (j = 0; j < ARRAY_SIZE(f32_vals); j++) {
         uint64_t got;
         char why[96] = "";
         uint32_t a = f32_vals[i], b = f32_vals[j];
         uint32_t want = (a & SIGN32) | (b & ~SIGN32);

         t32.n++;
         if (!eval_op(&(struct math_op){ "copysign.f32", 32, 32, 2 }, a, b, &got, why,
                      sizeof(why)) || got != want)
            tally_fail(&t32, "copysign.f32 %#x %#x: got %#llx want %#x (%s)",
                       a, b, (unsigned long long)got, want, why);
      }
   }
   for (i = 0; i < ARRAY_SIZE(f64_vals); i++) {
      for (j = 0; j < ARRAY_SIZE(f64_vals); j++) {
         uint64_t got, a = f64_vals[i], b = f64_vals[j];
         char why[96] = "";
         uint64_t want = (a & SIGN64) | (b & ~SIGN64);

         t64.n++;
         if (!eval_op(&(struct math_op){ "copysign.f64", MATH_WIDE, MATH_WIDE, 2 }, a, b, &got, why,
                      sizeof(why)) || got != want)
            tally_fail(&t64, "copysign.f64 %#llx %#llx: got %#llx (%s)",
                       (unsigned long long)a, (unsigned long long)b,
                       (unsigned long long)got, why);
      }
   }

   check(t32.bad == 0, "copysign.f32 puts the sign of a on the value of b",
         "%u of %u cases are wrong", t32.bad, t32.n);
   check(t64.bad == 0, "copysign.f64 puts the sign of a on the value of b",
         "%u of %u cases are wrong", t64.bad, t64.n);
}

/* The forms the builder refuses, and why. */
static void
test_bitops_refusals(void)
{
   static const char *const rows[] = {
      "popc.b16 %r1, %r2;|popc takes b32 or b64",
      "clz.f32 %r1, %r2;|clz takes b32 or b64",
      "brev.b16 %r1, %r2;|brev takes b32 or b64",
      "popc.ftz.b32 %r1, %r2;|popc has no modifier but its type",
      "abs.s16 %r1, %r2;|abs takes s32, s64, f32 or f64",
      "abs.f16 %r1, %r2;|abs takes s32, s64, f32 or f64",
      "abs.ftz.f64 %q1, %q2;|the modifier ftz of abs is a form of f32 only",
      "abs.ftz.s32 %r1, %r2;|the modifier ftz of abs is a form of f32 only",
      "copysign.s32 %r1, %r2, %r2;|copysign takes f32 or f64",
      "copysign.ftz.f32 %r1, %r2, %r2;|copysign has no modifier but its type",
      "popc.b32 %r1, %r2, %r2;|takes 2 operands, not 3",
   };

   refuse_rows("bitops refusal", rows, ARRAY_SIZE(rows));
}

void
run_bitops(void)
{
   test_int_forms();
   test_abs_int();
   test_abs_float();
   test_copysign();
   test_bitops_refusals();
}
