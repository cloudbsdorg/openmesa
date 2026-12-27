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
   refused_insn("rcp.rn.ftz.bf16x2 is not an f32", "rcp.rn.ftz.bf16x2 %r1, %r2;",
                "the instruction rcp is supported for f32 only");
   refused_insn("rcp.rn.f16x2 is not an f32", "rcp.rn.f16x2 %r1, %r2;",
                "the instruction rcp is supported for f32 only");
}

void
run_rcp(void)
{
   test_rcp();
}
