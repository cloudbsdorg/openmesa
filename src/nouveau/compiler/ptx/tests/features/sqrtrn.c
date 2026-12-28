/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/sqrtrn.c: the feature test of libnvptx: sqrt.rn.f32 against the
 * square root of the host (IEEE, rounded to nearest even).
 *
 * The test cannot see what the approximation of the unit gives, so it is
 * modelled as the true 1/sqrt(m) moved by a number of ulps in either
 * direction.  PTX ISA 9.7.3.16: the maximum relative error of rsqrt.approx.f32
 * is 2^-22.9, which is 1.07 ulps of a result in [1, 2) and at most 2.14 ulps
 * of one in [0.5, 1), the range of 1/sqrt(m) for m in [1, 4): the root has to
 * be right for every error of up to DOCUMENTED_ULPS, in both directions.  The
 * margin (how far the model may go and the root is still right) is printed for
 * the doubled error.
 */

#include "features_test.h"

/* The documented error of the unit (2^-22.9 relative) in ulps of the result, rounded up. */
#define DOCUMENTED_ULPS 3
/* The doubled error, and the largest the margin search tries. */
#define DOUBLED_ULPS 5
#define MAX_MARGIN_ULPS 16

enum { MAX_INPUTS = 40000, SWEEP_STEP = 4099, HARD_ROOTS = 4000, RANDOM_CASES = 12000, MANTISSA_BITS = 23, ROOT_ONE_BITS = 0x3f800000 };

static nir_def *
rsq_off(nir_builder *b, nir_def *x, void *data)
{
   int delta = *(int *)data;
   nir_def *r = nir_frsq(b, x);

   return delta ? nir_iadd_imm(b, r, delta) : r;
}

static uint32_t
host_sqrt(uint32_t a)
{
   volatile float x = u2f(a);

   return f2u(sqrtf(x));
}

static bool
same(uint32_t got, uint32_t want)
{
   if ((got & 0x7fffffff) > 0x7f800000 && (want & 0x7fffffff) > 0x7f800000)
      return true;
   return got == want;
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;

static uint32_t
rng(void)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 7;
   rng_state ^= rng_state << 17;
   return (uint32_t)(rng_state >> 16);
}

/* The NIR of the root of one input of the buffer. */
static nir_shader *
sqrt_shader(int *delta, nir_def **result)
{
   static const nir_shader_compiler_options options = { 0 };
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "sqrt");
   nir_def *x = nir_ldc_nv(&b, 1, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0), .access = ACCESS_CAN_REORDER,
                           .align_mul = 4, .align_offset = 0);

   nir_store_global(&b, ptx_nir_sqrt_rn_f32(&b, x, rsq_off, delta), nir_imm_int64(&b, 0), .align_mul = 4,
                    .align_offset = 0, .write_mask = 1);
   *result = find_intr(b.shader, nir_intrinsic_store_global, 0)->src[0].ssa;
   return b.shader;
}

/* The inputs whose root is near the midpoint of two floats: the hardest to round. */
static unsigned
hard_inputs(uint32_t *in, unsigned n)
{
   for (unsigned i = 0; i < HARD_ROOTS; i++) {
      uint64_t g = (1ull << MANTISSA_BITS) + (rng() & ((1u << MANTISSA_BITS) - 1)); /* a root in [1, 2) as 2^-23 */
      uint64_t sq = (2 * g + 1) * (2 * g + 1);                                      /* midpoint squared, 2^-48 */
      uint64_t m = (sq + (1ull << 24)) >> 25;                                       /* the nearest m in 2^-23 */
      int pairs = (int)(rng() % 40) - 20;                                           /* an even power of two: 4^pairs */

      for (int d = -1; d <= 1; d++) {
         uint64_t mm = m + d;
         uint32_t bits = mm >= (2ull << MANTISSA_BITS) ? ROOT_ONE_BITS + (1u << MANTISSA_BITS) + (uint32_t)((mm >> 1) & 0x7fffff)
                                                       : ROOT_ONE_BITS + (uint32_t)(mm & 0x7fffff);

         in[n++] = bits + (uint32_t)(pairs * (2 << MANTISSA_BITS));
      }
   }
   return n;
}

static unsigned
all_inputs(uint32_t *in)
{
   static const uint32_t special[] = {
      0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000, 0x80800000,
      0x3f800000, 0xbf800000, 0x3fc00000, 0x40000000, 0x40490fdb, 0x7f7fffff, 0xff7fffff, 0x7f800000,
      0xff800000, 0x7fc00000, 0xffc00001, 0x3f7fffff, 0x3f800001, 0x407fffff, 0x40800000, 0x7e800000,
      0x01000000, 0x00400000, 0x00000002, 0x00000003, 0x34000000, 0x7f000000, 0x3fffffff, 0x40000001,
   };
   unsigned n = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(special); i++)
      in[n++] = special[i];
   /* every SWEEP_STEPth mantissa, of both parities of the exponent, and of the denormals */
   for (uint32_t m = 0; m < (1u << MANTISSA_BITS); m += SWEEP_STEP) {
      in[n++] = ROOT_ONE_BITS + m;
      in[n++] = 0x40000000 + m;
      in[n++] = m;
   }
   n = hard_inputs(in, n);
   for (unsigned i = 0; i < RANDOM_CASES; i++)
      in[n++] = (rng() << 1) ^ rng();
   return n;
}

/* The inputs the root is wrong for, with the model off by delta ulps. */
static unsigned
count_wrong(int delta, const uint32_t *in, unsigned n, const char *what, unsigned *shown)
{
   nir_def *res;
   nir_shader *s = sqrt_shader(&delta, &res);
   unsigned bad = 0;

   for (unsigned i = 0; i < n; i++) {
      struct ev e = { .in = { in[i] } };
      uint32_t got = (uint32_t)ev_def(&e, res), want = host_sqrt(in[i]);

      if (e.bad || !same(got, want)) {
         bad++;
         if (what && (*shown)++ < PTX_TEST_MAX_FAILURES)
            printf("# %s: sqrt(%08x) = %08x, want %08x\n", what, in[i], got, want);
      }
   }
   ralloc_free(s);
   return bad;
}

static void
test_sqrt_rn_values(void)
{
   uint32_t *in = malloc(MAX_INPUTS * sizeof(*in));
   unsigned n = all_inputs(in), total = 0, bad = 0, shown = 0, margin = 0;
   char what[64];

   for (int delta = -DOCUMENTED_ULPS; delta <= DOCUMENTED_ULPS; delta++) {
      snprintf(what, sizeof(what), "the approximation off by %d ulp", delta);
      bad += count_wrong(delta, in, n, what, &shown);
      total += n;
   }
   check(bad == 0, "sqrt.rn.f32 is the correctly rounded root for every error of the unit up to its documented one",
         "%u of %u roots are wrong", bad, total);

   /* the margin: how far the unit may be off in both directions and every root is still right */
   for (int delta = DOCUMENTED_ULPS + 1; delta <= MAX_MARGIN_ULPS; delta++) {
      if (count_wrong(delta, in, n, NULL, &shown) || count_wrong(-delta, in, n, NULL, &shown))
         break;
      margin = delta;
   }
   printf("# margin of sqrt.rn.f32: right for an approximation off by up to %u ulps either way "
          "(documented %d, doubled %d)\n", margin ? margin : DOCUMENTED_ULPS, DOCUMENTED_ULPS, DOUBLED_ULPS);
   free(in);
}

static void
test_sqrt_rn_kernel(void)
{
   static const uint32_t inputs[] = { 0x00000001, 0x007fffff, 0x3f800000, 0x40000000, 0x40490fdb, 0x7f7fffff,
                                      0x80000000, 0xbf800000, 0x7f800000, 0x7fc00000 };
   unsigned bad = 0, shown = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(inputs); i++) {
      char *body = ralloc_asprintf(NULL,
         ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .f32 %%f<3>;\n"
         "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n\tsqrt.rn.f32 %%f2, %%f1;\n"
         "\tst.global.b32 [%%rd1], %%f2;\n\tret;\n}\n", inputs[i]);

      /* a NaN is any NaN; the builder gives the canonical one */
      uint32_t want = host_sqrt(inputs[i]);

      want = (want & 0x7fffffff) > 0x7f800000 ? 0x7fffffff : want;
      bad += !eval_case(body, "k", want, &shown, "sqrt.rn.f32 of %08x", inputs[i]);
      ralloc_free(body);
   }
   check(bad == 0, "sqrt.rn.f32 of the instruction is the correctly rounded root", "%u are wrong", bad);
}

void
run_sqrtrn(void)
{
   test_sqrt_rn_values();
   test_sqrt_rn_kernel();
}
