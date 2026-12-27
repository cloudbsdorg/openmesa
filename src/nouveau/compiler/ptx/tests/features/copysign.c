/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/copysign.c: the feature test of libnvptx: copysign, the sign of one
 * float on the value of another (PTX ISA, Floating Point Instructions:
 * copysign), against the copysign of the C library, which is an operation of
 * its own and not the bit mask of middle/copysign.c.
 */

#include "features_test.h"

#include <math.h>
#include <string.h>

/* The f32 bit patterns the form is checked on: zeros, ones, infinities, NaNs and a denormal. */
static const uint32_t copysign_f32[] = {
   0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u,
   0xff800000u, 0x7fc00000u, 0xffc00001u, 0x00000001u, 0x80000001u,
};

/* The same for f64. */
static const uint64_t copysign_f64[] = {
   0x0000000000000000ull, 0x8000000000000000ull, 0x3ff0000000000000ull,
   0xbff0000000000000ull, 0x7ff0000000000000ull, 0xfff0000000000000ull,
   0x7ff8000000000000ull, 0xfff8000000000001ull, 0x0000000000000001ull,
   0x8000000000000001ull,
};

static uint32_t
ref_copysign32(uint32_t a, uint32_t b)
{
   float fa, fb, r;
   uint32_t bits;

   memcpy(&fa, &a, sizeof(fa));
   memcpy(&fb, &b, sizeof(fb));
   r = copysignf(fb, fa);
   memcpy(&bits, &r, sizeof(bits));
   return bits;
}

static uint64_t
ref_copysign64(uint64_t a, uint64_t b)
{
   double da, db, r;
   uint64_t bits;

   memcpy(&da, &a, sizeof(da));
   memcpy(&db, &b, sizeof(db));
   r = copysign(db, da);
   memcpy(&bits, &r, sizeof(bits));
   return bits;
}

static void
test_copysign32(void)
{
   unsigned shown = 0, bad = 0, n = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(copysign_f32); i++) {
      for (unsigned j = 0; j < ARRAY_SIZE(copysign_f32); j++) {
         void *ctx = ralloc_context(NULL);
         char *body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n"
                 "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<4>;\n"
                 "\tld.param.u64 %%rd1, [p];\n"
                 "\tmov.b32 %%r1, %u;\n\tmov.b32 %%r2, %u;\n"
                 "\tcopysign.f32 %%r3, %%r1, %%r2;\n"
                 "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n",
            copysign_f32[i], copysign_f32[j]);

         n++;
         if (!eval_case(body, "k", ref_copysign32(copysign_f32[i], copysign_f32[j]),
                        &shown, "copysign.f32 of %#x and %#x", copysign_f32[i],
                        copysign_f32[j]))
            bad++;
         ralloc_free(ctx);
      }
   }

   check(bad == 0, "copysign.f32 takes the sign of a and the value of b",
         "%u of %u cases are wrong", bad, n);
}

static void
test_copysign64(void)
{
   unsigned shown = 0, bad = 0, n = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(copysign_f64); i++) {
      for (unsigned j = 0; j < ARRAY_SIZE(copysign_f64); j++) {
         void *ctx = ralloc_context(NULL);
         char *body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n"
                 "\t.reg .b64 %%rd<5>;\n"
                 "\tld.param.u64 %%rd1, [p];\n"
                 "\tmov.b64 %%rd2, 0x%llx;\n\tmov.b64 %%rd3, 0x%llx;\n"
                 "\tcopysign.f64 %%rd4, %%rd2, %%rd3;\n"
                 "\tst.global.b64 [%%rd1], %%rd4;\n\tret;\n}\n",
            (unsigned long long)copysign_f64[i],
            (unsigned long long)copysign_f64[j]);

         n++;
         if (!eval_case64(body, "k", ref_copysign64(copysign_f64[i], copysign_f64[j]),
                          &shown, "copysign.f64 of %#llx and %#llx",
                          (unsigned long long)copysign_f64[i],
                          (unsigned long long)copysign_f64[j]))
            bad++;
         ralloc_free(ctx);
      }
   }

   check(bad == 0, "copysign.f64 takes the sign of a and the value of b",
         "%u of %u cases are wrong", bad, n);
}

void
run_copysign(void)
{
   test_copysign32();
   test_copysign64();
   refused_insn("copysign of a half", "copysign.f16 %r1, %r2, %r3;",
                "the instruction copysign is supported for f32 and f64 only");
}
