/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/rcp.c: the feature test of libnvptx: rcp.rn.f32, the reciprocal
 * rounded to nearest even, against the reciprocal of the host.
 */

#include "features_test.h"

/* rcp.rn.f32 is 1.0/x, rounded once, for every input: the host's division. */
static void
test_rcp(void)
{
   static const struct {
      const char *form;
      uint32_t x;
      uint32_t want; /* the reference, when the reciprocal is exact */
   } exact[] = {
      { "rn.ftz", 0x3f800000u, 0x3f800000u },  /* 1 -> 1 */
      { "rn.ftz", 0x40000000u, 0x3f000000u },  /* 2 -> 0.5 */
      { "rn.ftz", 0x00000001u, 0x7f800000u },  /* a denormal flushes to 0 -> inf */
      { "rn.ftz", 0x80000001u, 0xff800000u },  /* -denormal flushes to -0 -> -inf */
      { "approx.ftz", 0x40000000u, 0x3f000000u }, /* 2 -> 0.5, exact */
      { "approx.ftz", 0x00000001u, 0x7f800000u }, /* a denormal flushes to 0 -> inf */
   };
   unsigned ei;
   static const uint32_t xs[] = {
      0x3f800000u, /* 1.0 */
      0x40000000u, /* 2.0 */
      0x40400000u, /* 3.0 */
      0x3eaaaaabu, /* 1/3 */
      0x00000001u, /* the smallest denormal */
      0x00800000u, /* the smallest normal */
      0x7f7fffffu, /* the largest finite */
      0x00000000u, /* 0 */
      0x80000000u, /* -0 */
      0x7f800000u, /* +inf */
      0xff800000u, /* -inf */
      0x3f7fffffu, /* just below 1 */
      0xbf800000u, /* -1 */
      0x4b000000u, /* 2^23 */
      0x33800000u, /* 2^-24 */
      0x1a56cb8du, /* a small normal */
   };
   unsigned xi, bad = 0, n = 0;

   for (ei = 0; ei < ARRAY_SIZE(exact); ei++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
              "\t.reg .f32 %%f<3>;\n\tld.param.u64 %%rd1, [p];\n"
              "\tmov.b32 %%f1, %uu;\n\trcp.%s.f32 %%f2, %%f1;\n"
              "\tst.global.b32 [%%rd1], %%f2;\n\tret;\n}\n",
         exact[ei].x, exact[ei].form);
      uint64_t got = 0;

      n++;
      if (!eval_stored(ctx, body, "k", &diag, &got) ||
          (uint32_t)got != exact[ei].want) {
         if (bad++ < 8)
            printf("# rcp.%s.f32 %#x: got %#x want %#x (%s)\n", exact[ei].form,
                   exact[ei].x, (uint32_t)got, exact[ei].want, diag.msg);
      }
      ralloc_free(ctx);
   }

   for (xi = 0; xi < ARRAY_SIZE(xs); xi++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      float x = u2f(xs[xi]), want = 1.0f / x;
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
              "\t.reg .f32 %%f<3>;\n\tld.param.u64 %%rd1, [p];\n"
              "\tmov.b32 %%f1, %uu;\n\trcp.rn.f32 %%f2, %%f1;\n"
              "\tst.global.b32 [%%rd1], %%f2;\n\tret;\n}\n",
         xs[xi]);
      uint64_t got = 0;

      n++;
      if (!eval_stored(ctx, body, "k", &diag, &got) || (uint32_t)got != f2u(want)) {
         if (bad++ < 8)
            printf("# rcp.rn.f32 %#x (%g): got %#x want %#x (%s)\n", xs[xi], x,
                   (uint32_t)got, f2u(want), diag.msg);
      }
      ralloc_free(ctx);
   }

   check(bad == 0, "rcp.rn.f32 is the reciprocal of the host", "%u of %u cases "
         "are wrong", bad, n);

   refused("rcp without a form",
           ".visible .entry k()\n{\n\t.reg .f32 %f<3>;\n"
           "\trcp.f32 %f1, %f2;\n\tret;\n}\n", "k",
           "rcp.f32 needs a form: .rn (the reciprocal rounded to nearest even) "
           "or .approx");
}

/* The bits of the reciprocal of the host: 1.0/x of a double, rounded once. */
static uint64_t
host_rcp64(uint64_t bits)
{
   volatile double x, r;
   uint64_t out;

   memcpy((void *)&x, &bits, 8);
   r = 1.0 / x;
   memcpy(&out, (const void *)&r, 8);
   return out;
}

/* A step of a fixed generator, so that the cases of the table are the same on every run. */
static uint64_t
rcp64_next(uint64_t *state)
{
   *state ^= *state << 13;
   *state ^= *state >> 7;
   *state ^= *state << 17;
   return *state;
}

/*
 * rcp.rn.f64 is 1.0/x rounded once, for every input of the class: zeros,
 * denormals (the result is huge or infinite), the edge of the normal range
 * (the result is a denormal of the grid, where half of the values are ties),
 * the largest finite, infinities and NaN.  The reference is the division of
 * the host.
 */
static void
test_rcp64(void)
{
   static const uint64_t fixed[] = {
      0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull,
      0x8000000000000001ull, 0x000fffffffffffffull, 0x0010000000000000ull,
      0x0008000000000000ull, 0x0004000000000000ull, 0x0000000000000003ull,
      0x3ff0000000000000ull, 0xbff0000000000000ull, 0x4000000000000000ull,
      0x4008000000000000ull, 0x3fd5555555555555ull, 0x3ff0000000000001ull,
      0x3fffffffffffffffull, 0x7fefffffffffffffull, 0xffefffffffffffffull,
      0x7fe0000000000000ull, 0x7fd0000000000000ull, 0x7fe0000000000001ull,
      0x7fe8000000000000ull, 0x7fe7ffffffffffffull, 0x7fdfffffffffffffull,
      0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8000000000000ull,
      0x7ff0000000000001ull, 0x0020000000000000ull, 0x7fc0000000000000ull,
   };
   enum { RANDOM_CASES = 400 };
   static const unsigned classes = 4; /* any bits, large, small, denormal */
   uint64_t state = 0x2545f4914f6cdd1dull;
   unsigned i, n = 0, bad = 0, shown = 0;

   for (i = 0; i < ARRAY_SIZE(fixed) + RANDOM_CASES; i++) {
      void *ctx = ralloc_context(NULL);
      uint64_t x, want;
      char *body;

      if (i < ARRAY_SIZE(fixed)) {
         x = fixed[i];
      } else {
         x = rcp64_next(&state);
         switch (i % classes) {
         case 1: x = (x & 0x800fffffffffffffull) | (0x7feull - (x >> 60) % 3) << 52; break;
         case 2: x = (x & 0x800fffffffffffffull) | (0x3feull + (x >> 60) % 3) << 52; break;
         case 3: x &= 0x800fffffffffffffull; break;
         default: break;
         }
      }
      want = host_rcp64(x);
      if ((want & 0x7ff0000000000000ull) == 0x7ff0000000000000ull &&
          (want & 0x000fffffffffffffull))
         want = 0x7ff8000000000000ull; /* every NaN is the one quiet NaN */
      body = ralloc_asprintf(ctx,
         ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
         "\t.reg .b64 %%a<3>;\n\tld.param.u64 %%rd1, [p];\n"
         "\tmov.b64 %%a1, 0x%llx;\n\trcp.rn.f64 %%a2, %%a1;\n"
         "\tst.global.b64 [%%rd1], %%a2;\n\tret;\n}\n", (unsigned long long)x);
      if (!eval_case64(body, "k", want, &shown, "rcp.rn.f64 of %llx", (unsigned long long)x))
         bad++;
      n++;
      ralloc_free(ctx);
   }

   check(bad == 0, "rcp.rn.f64 is the reciprocal of the host", "%u of %u cases are wrong", bad, n);
}

static void
test_rcp64_refused(void)
{
   static const struct ptx_refusal cases[] = {
      { "rcp.approx.ftz.f64 is refused", "rcp.approx.ftz.f64 %d1, %d2;", "rcp.f64 is supported as rcp.rn.f64, .rz, .rm and .rp only (the ISA has no .ftz form of the rounded one, and rcp.approx.ftz.f64 is not built yet)" },
      { "rcp.rn.ftz.f64 is refused", "rcp.rn.ftz.f64 %d1, %d2;", "rcp.f64 is supported as rcp.rn.f64, .rz, .rm and .rp only (the ISA has no .ftz form of the rounded one, and rcp.approx.ftz.f64 is not built yet)" },
      { "rcp.f64 without a form is refused", "rcp.f64 %d1, %d2;", "rcp.f64 is supported as rcp.rn.f64, .rz, .rm and .rp only (the ISA has no .ftz form of the rounded one, and rcp.approx.ftz.f64 is not built yet)" },
   };

   refused_table(cases, ARRAY_SIZE(cases));
   refused_insn("rcp.rn.rn.f64 names two roundings", "rcp.rn.rn.f64 %d1, %d2;",
                "the instruction rcp names 2 roundings");
   refused_insn("rcp.rn.rna.f64 names two roundings", "rcp.rn.rna.f64 %d1, %d2;",
                "the instruction rcp names 2 roundings");
   refused_insn("rcp.rn.ftz.bf16x2 is not an f32", "rcp.rn.ftz.bf16x2 %r1, %r2;",
                "the instruction rcp is supported for f32 and f64 only");
   refused_insn("rcp.rn.f16x2 is not an f32", "rcp.rn.f16x2 %r1, %r2;",
                "the instruction rcp is supported for f32 and f64 only");
}

void
run_rcp(void)
{
   test_rcp();
   test_rcp64();
   test_rcp64_refused();
}
