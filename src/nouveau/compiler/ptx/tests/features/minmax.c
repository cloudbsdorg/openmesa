/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/minmax.c: the feature test of libnvptx: min and max of the
 * integers and of the floats, and the forms this compiler refuses.
 */

#include <math.h>

#include "features_test.h"

/* The reference: the smaller (or larger) of two 32-bit integers. */
static uint32_t
ref_minmax(uint32_t a, uint32_t b, bool is_min, bool is_signed)
{
   if (is_signed) {
      int32_t sa = (int32_t)a, sb = (int32_t)b;

      return is_min ? (uint32_t)(sa < sb ? sa : sb)
                    : (uint32_t)(sa > sb ? sa : sb);
   }

   return is_min ? (a < b ? a : b) : (a > b ? a : b);
}

/* The reference: the smaller (or larger) of two doubles. */
static uint64_t
ref_dminmax(uint64_t a, uint64_t b, bool is_min)
{
   double da, db;

   memcpy(&da, &a, sizeof(da));
   memcpy(&db, &b, sizeof(db));
   return is_min ? (da < db ? a : b) : (da > db ? a : b);
}

/* The reference: the smaller (or larger) of two floats, the NaN losing. */
static uint32_t
ref_fminmax(uint32_t a, uint32_t b, bool is_min)
{
   float fa, fb, r;
   uint32_t bits;

   memcpy(&fa, &a, sizeof(fa));
   memcpy(&fb, &b, sizeof(fb));
   if (isnan(fa))
      return b;
   if (isnan(fb))
      return a;

   r = is_min ? fminf(fa, fb) : fmaxf(fa, fb);
   memcpy(&bits, &r, sizeof(bits));
   return bits;
}

/*
 * One min or max case: the instruction, its two values, what it gives and
 * the width of the registers (32 or 64 bits).
 */
static void
check_minmax(const char *insn, uint64_t a, uint64_t b, uint64_t want,
             unsigned bits, unsigned *shown, unsigned *bad, unsigned *n)
{
   void *ctx = ralloc_context(NULL);
   char *body;

   if (bits == 64) {
      body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .b64 %%q<5>;\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tmov.b64 %%q1, %#llx;\n\tmov.b64 %%q2, %#llx;\n"
              "\t%s %%q3, %%q1, %%q2;\n"
              "\tst.global.b64 [%%rd1], %%q3;\n\tret;\n}\n",
         (unsigned long long)a, (unsigned long long)b, insn);
   } else {
      body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<5>;\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tmov.b32 %%r1, %#x;\n\tmov.b32 %%r2, %#x;\n"
              "\t%s %%r3, %%r1, %%r2;\n"
              "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n",
         (uint32_t)a, (uint32_t)b, insn);
   }

   (*n)++;
   if (bits == 64) {
      if (!eval_case64(body, "k", want, shown, "%s", insn))
         (*bad)++;
   } else if (!eval_case(body, "k", want, shown, "%s", insn)) {
      (*bad)++;
   }
   ralloc_free(ctx);
}

static void
test_minmax(void)
{
   static const struct {
      uint32_t a, b;
   } s32[] = {
      { 1, 2 }, { 2, 1 }, { 0xffffffffu, 1 }, /* -1 against 1 */
      { 0x80000000u, 0x7fffffffu },           /* the extremes */
   };
   static const struct {
      uint32_t a, b;
   } u32[] = {
      { 1, 2 }, { 2, 1 }, { 0xffffffffu, 1 }, { 0, 0x80000000u },
   };
   static const struct {
      uint32_t a, b;
   } f32[] = {
      { 0x3f800000u, 0x40000000u }, /* 1.0 and 2.0 */
      { 0x40000000u, 0x3f800000u }, /* 2.0 and 1.0 */
      { 0xc0000000u, 0x3f800000u }, /* -2.0 and 1.0 */
      { 0xbf800000u, 0xc0000000u }, /* -1.0 and -2.0 */
      { 0x7fc00000u, 0x3f800000u }, /* NaN and 1.0 */
      { 0x3f800000u, 0x7fc00000u }, /* 1.0 and NaN */
   };
   static const struct {
      uint64_t a, b;
   } f64[] = {
      { 0x3ff0000000000000ull, 0x4000000000000000ull }, /* 1.0 and 2.0 */
      { 0xc000000000000000ull, 0x3ff0000000000000ull }, /* -2.0 and 1.0 */
   };
   static const struct {
      uint64_t a, b;
   } i64[] = {
      { 1, 2 }, { 2, 1 },
      { 0xffffffffffffffffull, 1 },          /* -1 against 1 */
      { 0x8000000000000000ull, 0x7fffffffffffffffull }, /* the extremes */
      { 0x00000001ffffffffull, 0x0000000200000000ull }, /* the high word wins */
      { 0x0000000100000005ull, 0x0000000100000003ull }, /* the low word wins */
   };
   struct {
      unsigned shown, bad, n;
   } count = { 0, 0, 0 };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(i64); i++) {
      uint64_t a = i64[i].a, b = i64[i].b;

      check_minmax("min.s64", a, b, (int64_t)a < (int64_t)b ? a : b, 64,
                   &count.shown, &count.bad, &count.n);
      check_minmax("max.s64", a, b, (int64_t)a > (int64_t)b ? a : b, 64,
                   &count.shown, &count.bad, &count.n);
      check_minmax("min.u64", a, b, a < b ? a : b, 64,
                   &count.shown, &count.bad, &count.n);
      check_minmax("max.u64", a, b, a > b ? a : b, 64,
                   &count.shown, &count.bad, &count.n);
   }

   for (i = 0; i < ARRAY_SIZE(s32); i++) {
      check_minmax("min.s32", s32[i].a, s32[i].b,
                   ref_minmax(s32[i].a, s32[i].b, true, true), 32,
                   &count.shown, &count.bad, &count.n);
      check_minmax("max.s32", s32[i].a, s32[i].b,
                   ref_minmax(s32[i].a, s32[i].b, false, true), 32,
                   &count.shown, &count.bad, &count.n);
   }
   for (i = 0; i < ARRAY_SIZE(u32); i++) {
      check_minmax("min.u32", u32[i].a, u32[i].b,
                   ref_minmax(u32[i].a, u32[i].b, true, false), 32,
                   &count.shown, &count.bad, &count.n);
      check_minmax("max.u32", u32[i].a, u32[i].b,
                   ref_minmax(u32[i].a, u32[i].b, false, false), 32,
                   &count.shown, &count.bad, &count.n);
   }
   for (i = 0; i < ARRAY_SIZE(f32); i++) {
      check_minmax("min.f32", f32[i].a, f32[i].b,
                   ref_fminmax(f32[i].a, f32[i].b, true), 32,
                   &count.shown, &count.bad, &count.n);
      check_minmax("max.f32", f32[i].a, f32[i].b,
                   ref_fminmax(f32[i].a, f32[i].b, false), 32,
                   &count.shown, &count.bad, &count.n);
   }
   for (i = 0; i < ARRAY_SIZE(f64); i++) {
      check_minmax("min.f64", f64[i].a, f64[i].b,
                   ref_dminmax(f64[i].a, f64[i].b, true), 64,
                   &count.shown, &count.bad, &count.n);
      check_minmax("max.f64", f64[i].a, f64[i].b,
                   ref_dminmax(f64[i].a, f64[i].b, false), 64,
                   &count.shown, &count.bad, &count.n);
   }

   check(count.bad == 0, "min and max are the smaller and larger of their "
         "operands", "%u of %u cases are wrong", count.bad, count.n);
}

/* The forms the builder refuses, and why. */
static void
test_minmax_refusals(void)
{
   static const char *const bad[] = {
      "add.ftz.f32 %r3, %r1, %r2;|only div.rn and the fused mad flush the "
      "denormals",
      "min.ftz.f32 %r3, %r1, %r2;|only div.rn and the fused mad flush the "
      "denormals",
      "max.NaN.f32 %r3, %r1, %r2;|the plain form returns the non-NaN operand",
      "min.xorsign.abs.f32 %r3, %r1, %r2;|the plain form does not xor the "
      "sign",
      "min.relu.s32 %r3, %r1, %r2;|the plain form does not clamp to zero",
      "min.hi.s32 %r3, %r1, %r2;|the instruction min has no .hi form",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      const char *sep = strchr(bad[i], '|');
      char *insn = ralloc_strndup(NULL, bad[i], sep - bad[i]);
      char name[96];

      snprintf(name, sizeof(name), "minmax refusal %u", i);
      refused_insn(name, insn, sep + 1);
      ralloc_free(insn);
   }

   /* The widths NAK's min and max do not take. */
   refused("min of 16-bit integers is refused",
           ".visible .entry k()\n{\n\t.reg .b16 %rs<5>;\n"
           "\tmin.s16 %rs3, %rs1, %rs2;\n\tret;\n}\n", "k",
           "s32, u32, s64 and u64 are");
   refused("min of f16 is refused",
           ".visible .entry k()\n{\n\t.reg .b16 %rs<5>;\n"
           "\tmin.f16 %rs3, %rs1, %rs2;\n\tret;\n}\n", "k",
           "f32 and f64 are");
}

void
run_minmax(void)
{
   test_minmax();
   test_minmax_refusals();
}
