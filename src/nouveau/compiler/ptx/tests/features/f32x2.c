/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/f32x2.c: the feature test of libnvptx: add, sub, mul and fma of two
 * f32 in one 64-bit register (PTX ISA 8.6, sm_100), against the host: each
 * lane is the operation of the host on that f32 (the fused one for fma), and
 * where the result is a NaN any NaN is right.  The inputs are a fixed list of
 * edges and the output of a fixed generator, with denormals among them.
 */

#include <math.h>

#include "features_test.h"

#define RANDOM_CASES 250
#define LANE_BITS 32

static const uint32_t edges[] = {
   0x00000000u, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u,
   0x7fc00000u, 0x00000001u, 0x007fffffu, 0x00800000u, 0x7f7fffffu, 0x40490fdbu,
};

/* One operation of the packed forms, and its number of inputs. */
static const struct {
   const char *name;
   unsigned inputs;
} f32x2_ops[] = { { "add.rn", 2 }, { "sub.rn", 2 }, { "mul.rn", 2 }, { "fma.rn", 3 } };

static float
flush(float x, bool ftz)
{
   return ftz && fpclassify(x) == FP_SUBNORMAL ? copysignf(0.0f, x) : x;
}

/* One lane: the operation on the host, the flush before and after for .ftz. */
static uint32_t
ref_lane(unsigned op, const float in[3], bool ftz)
{
   volatile float x = flush(in[0], ftz), y = flush(in[1], ftz), z = flush(in[2], ftz), r;

   switch (op) {
   case 0: r = x + y; break;
   case 1: r = x - y; break;
   case 2: r = x * y; break;
   default: r = fmaf(x, y, z); break;
   }
   r = flush(r, ftz);
   return isnan(r) ? 0x7fc00000u : f2u(r);
}

static bool
same_lane(uint32_t got, uint32_t want)
{
   return (isnan(u2f(got)) && isnan(u2f(want))) || got == want;
}

/* A word of a fixed generator, so that the cases are the same on every run. */
static uint32_t
next_word(uint64_t *state)
{
   *state ^= *state << 13;
   *state ^= *state >> 7;
   *state ^= *state << 17;
   return (uint32_t)(*state >> 16);
}

/* The 32-bit word of a case: an edge now and then, a word with a small exponent now and then. */
static uint32_t
case_word(uint64_t *state, unsigned i)
{
   uint32_t w = next_word(state);

   switch (i % 3) {
   case 0: return edges[w % ARRAY_SIZE(edges)];
   case 1: return w & 0x807fffffu | ((w >> 28) & 1) << 23; /* a denormal or a tiny normal */
   default: return w;
   }
}

static bool
run_case(unsigned op, bool ftz, const uint32_t words[3][2], unsigned *shown)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   char *body = ralloc_asprintf(ctx,
      ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<6>;\n\tld.param.u64 %%rd1, [p];\n"
      "\tmov.b64 %%rd2, 0x%08x%08x;\n\tmov.b64 %%rd3, 0x%08x%08x;\n\tmov.b64 %%rd4, 0x%08x%08x;\n"
      "\t%s%s.f32x2 %%rd5, %%rd2, %%rd3%s;\n\tst.global.b64 [%%rd1], %%rd5;\n\tret;\n}\n",
      words[0][1], words[0][0], words[1][1], words[1][0], words[2][1], words[2][0],
      f32x2_ops[op].name, ftz ? ".ftz" : "", f32x2_ops[op].inputs == 3 ? ", %rd4" : "");
   uint64_t got = 0;
   bool built = eval_stored(ctx, body, "k", &diag, &got);
   bool ok = built;

   for (unsigned lane = 0; built && lane < 2; lane++) {
      const float in[3] = { u2f(words[0][lane]), u2f(words[1][lane]), u2f(words[2][lane]) };

      ok = ok && same_lane((uint32_t)(got >> (lane * LANE_BITS)), ref_lane(op, in, ftz));
   }
   if (!ok && (*shown)++ < PTX_TEST_MAX_FAILURES)
      printf("# %s%s of %08x%08x %08x%08x %08x%08x: got %#llx (%s)\n", f32x2_ops[op].name,
             ftz ? ".ftz" : "", words[0][1], words[0][0], words[1][1], words[1][0],
             words[2][1], words[2][0], (unsigned long long)got, built ? "wrong value" : diag.msg);
   ralloc_free(ctx);
   return ok;
}

static void
test_f32x2_values(void)
{
   uint64_t state = 0x9e3779b97f4a7c15ull;
   unsigned n = 0, bad = 0, shown = 0;

   for (unsigned op = 0; op < ARRAY_SIZE(f32x2_ops); op++) {
      for (unsigned ftz = 0; ftz < 2; ftz++) {
         for (unsigned i = 0; i < RANDOM_CASES; i++) {
            uint32_t words[3][2];

            for (unsigned k = 0; k < 6; k++)
               words[k / 2][k % 2] = case_word(&state, i + k);
            bad += !run_case(op, ftz, words, &shown);
            n++;
         }
      }
   }
   check(bad == 0, "add, sub, mul and fma of two f32 are the operation on each lane",
         "%u of %u cases are wrong", bad, n);
}

static void
test_f32x2_refused(void)
{
   static const char *const rows[] = {
      "add.rz.f32x2 is not built\tadd.rz.f32x2 %q1, %q2, %q3;\tthe modifier rz of the instruction add is not supported yet",
      "mul.sat.f32x2 has no saturation\tmul.rn.sat.f32x2 %q1, %q2, %q3;\tthe modifier sat of the instruction mul is not supported yet",
      "fma.f32x2 needs a rounding\tfma.f32x2 %q1, %q2, %q3, %q1;\tfma.f32x2 needs a rounding",
      "div has no f32x2 form\tdiv.rn.f32x2 %q1, %q2, %q3;\thas no f32x2 form",
      "add.f32x2 has two inputs\tadd.rn.f32x2 %q1, %q2, %q3, %q1;\ttakes 3 operands",
   };

   refused_rows(rows, ARRAY_SIZE(rows));
}

void
run_f32x2(void)
{
   test_f32x2_values();
   test_f32x2_refused();
}
