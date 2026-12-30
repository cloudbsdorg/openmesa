/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/dirf32.c: the feature test of libnvptx: div, rcp and sqrt of f32 rounded toward zero, minus infinity and plus infinity, with
 * and without .ftz (Track #3063), against the operation of the host with its rounding mode set (fenv).  With .ftz the host's operands
 * are flushed first and its result after, as the instructions do.
 *
 * The NIR of ptx_nir_div_f32_directed, ptx_nir_rcp_f32_directed and ptx_nir_sqrt_f32_directed is evaluated; a few instructions are also
 * built whole from PTX (a program with the instruction in it) to see that the forms are accepted and give the same values.  Every
 * result is compared bit for bit (any NaN is a NaN).  The whole domain of rcp and sqrt (every one of the 2^32 inputs, every mode, with
 * and without .ftz) is run by tests/f32dir_sweep.c, which evaluates the same sequence in C.
 */

#include <fenv.h>
#include <math.h>

#include "features_test.h"

enum f32_op { F_DIV, F_RCP, F_SQRT, F_OPS };
enum { MODES = 3, SWEEP_STEP = 4099, MANTISSA_BITS = 23, RANDOM_CASES = 12000, MAX_INPUTS = 40000, F32_ONE = 0x3f800000 };

static const char *const op_names[F_OPS] = { "div", "rcp", "sqrt" };
static const char *const mode_names[MODES] = { "rz", "rm", "rp" };
static const enum ptx_round mode_round[MODES] = { PTX_ROUND_RZ, PTX_ROUND_RM, PTX_ROUND_RP };
static const int mode_fenv[MODES] = { FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD };

static uint64_t rng_state = 0x2545f4914f6cdd1dull;

static uint32_t
rng(void)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 7;
   rng_state ^= rng_state << 17;
   return (uint32_t)(rng_state >> 16);
}

static uint32_t
flushed(uint32_t x)
{
   return (x & 0x7fffffff) < 0x00800000 ? (x & 0x80000000) : x;
}

/* The host's result of an operation of the bits a and b (b is unused by rcp and sqrt) in a rounding mode. */
static uint32_t
host_result(enum f32_op op, int fenv_mode, bool ftz, uint32_t a, uint32_t b)
{
   volatile float x, y, r;
   int old = fegetround();

   if (ftz) {
      a = flushed(a);
      b = flushed(b);
   }
   x = u2f(a);
   y = u2f(b);
   fesetround(fenv_mode);
   r = op == F_DIV ? x / y : op == F_RCP ? 1.0f / x : sqrtf(x);
   fesetround(old);
   return ftz ? flushed(f2u(r)) : f2u(r);
}

static bool
same(uint32_t got, uint32_t want)
{
   if ((got & 0x7fffffff) > 0x7f800000 && (want & 0x7fffffff) > 0x7f800000)
      return true;
   return got == want;
}

/* One operand of the constant buffer: the first is at byte 0, the second at byte 4. */
static nir_def *
operand(nir_builder *b, unsigned byte)
{
   return nir_ldc_nv(b, 1, 32, nir_imm_int(b, 0), nir_imm_int(b, byte), .access = ACCESS_CAN_REORDER, .align_mul = 4,
                     .align_offset = 0);
}

static nir_shader *
build(enum f32_op op, enum ptx_round mode, bool ftz, nir_def **result)
{
   static const nir_shader_compiler_options options = { 0 };
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "dirf32");
   nir_def *x = operand(&b, 0);
   nir_def *y = operand(&b, 4);
   nir_def *r = op == F_DIV ? ptx_nir_div_f32_directed(&b, x, y, mode, ftz)
                : op == F_RCP ? ptx_nir_rcp_f32_directed(&b, x, mode, ftz)
                              : ptx_nir_sqrt_f32_directed(&b, x, mode, ftz);

   nir_store_global(&b, r, nir_imm_int64(&b, 0), .align_mul = 4, .align_offset = 0, .write_mask = 1);
   *result = find_intr(b.shader, nir_intrinsic_store_global, 0)->src[0].ssa;
   return b.shader;
}

static const uint32_t special[] = {
   0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000, 0x80800000, 0x3f800000, 0xbf800000,
   0x3fc00000, 0x40000000, 0x40490fdb, 0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7fc00000, 0xffc00001, 0x3f7fffff,
   0x3f800001, 0x407fffff, 0x40800000, 0x7e800000, 0x01000000, 0x00400000, 0x00000003, 0x34000000, 0x7f000000, 0x3fffffff,
};

/* The operand pairs: the special values against each other, a sweep of the mantissas against a few divisors, random bits. */
static unsigned
make_inputs(uint32_t *a, uint32_t *b)
{
   unsigned n = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(special); i++) {
      for (unsigned j = 0; j < ARRAY_SIZE(special); j++) {
         a[n] = special[i];
         b[n++] = special[j];
      }
   }
   for (uint32_t m = 0; m < (1u << MANTISSA_BITS); m += SWEEP_STEP) {
      a[n] = F32_ONE + m;
      b[n++] = 0x40400000 + (m ^ 0x2aaaaa);
      a[n] = 0x40000000 + m;
      b[n++] = F32_ONE + m;
      a[n] = m;
      b[n++] = 0x4b000000 + m;
   }
   for (unsigned i = 0; i < RANDOM_CASES; i++) {
      a[n] = (rng() << 1) ^ rng();
      b[n++] = (rng() << 1) ^ rng();
   }
   return n;
}

static void
test_values(void)
{
   uint32_t *a = malloc(MAX_INPUTS * sizeof(*a)), *b = malloc(MAX_INPUTS * sizeof(*b));
   unsigned n = make_inputs(a, b);
   char name[128];

   for (int op = 0; op < F_OPS; op++) {
      for (int m = 0; m < MODES; m++) {
         for (int ftz = 0; ftz < 2; ftz++) {
            nir_def *res;
            nir_shader *s = build((enum f32_op)op, mode_round[m], ftz, &res);
            unsigned bad = 0, shown = 0;

            for (unsigned i = 0; i < n; i++) {
               struct ev e = { .in = { a[i], b[i] } };
               uint32_t got = (uint32_t)ev_def(&e, res), want = host_result((enum f32_op)op, mode_fenv[m], ftz, a[i], b[i]);

               if (e.bad || !same(got, want)) {
                  bad++;
                  if (shown++ < PTX_TEST_MAX_FAILURES)
                     printf("# %s.%s%s.f32 of %08x %08x: got %08x want %08x\n", op_names[op], mode_names[m], ftz ? ".ftz" : "", a[i],
                            b[i], got, want);
               }
            }
            snprintf(name, sizeof(name), "%s.%s%s.f32 is the host's result in that rounding", op_names[op], mode_names[m],
                     ftz ? ".ftz" : "");
            check(bad == 0, name, "%u of %u results are wrong", bad, n);
            ralloc_free(s);
         }
      }
   }
   free(a);
   free(b);
}

/* The instruction built whole from PTX gives the same value. */
static void
test_instructions(void)
{
   static const struct {
      const char *insn;
      enum f32_op op;
      int mode;
      bool ftz;
   } rows[] = {
      { "div.rz.f32 %f3, %f1, %f2;", F_DIV, 0, false },     { "div.rm.f32 %f3, %f1, %f2;", F_DIV, 1, false },
      { "div.rp.ftz.f32 %f3, %f1, %f2;", F_DIV, 2, true },  { "div.rz.ftz.f32 %f3, %f1, %f2;", F_DIV, 0, true },
      { "rcp.rm.f32 %f3, %f1;", F_RCP, 1, false },          { "rcp.rp.ftz.f32 %f3, %f1;", F_RCP, 2, true },
      { "sqrt.rz.f32 %f3, %f1;", F_SQRT, 0, false },        { "sqrt.rp.f32 %f3, %f1;", F_SQRT, 2, false },
      { "sqrt.rm.ftz.f32 %f3, %f1;", F_SQRT, 1, true },
   };
   static const uint32_t as[] = { 0x3f800000, 0x40490fdb, 0x007fffff, 0x00000001, 0x7f7fffff, 0x80000000, 0x7f800000, 0xbf800000 };
   static const uint32_t bs[] = { 0x40400000, 0x3f800001, 0x7f7fffff, 0x00800000, 0x3f000000, 0x7f800000, 0x00000000, 0x007fffff };
   unsigned bad = 0, shown = 0;

   for (unsigned r = 0; r < ARRAY_SIZE(rows); r++) {
      for (unsigned i = 0; i < ARRAY_SIZE(as); i++) {
         uint32_t want = host_result(rows[r].op, mode_fenv[rows[r].mode], rows[r].ftz, as[i], bs[i]);
         char *body = ralloc_asprintf(NULL,
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .f32 %%f<4>;\n"
            "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n\tmov.b32 %%f2, 0x%x;\n\t%s\n"
            "\tst.global.b32 [%%rd1], %%f3;\n\tret;\n}\n", as[i], bs[i], rows[r].insn);

         want = (want & 0x7fffffff) > 0x7f800000 ? 0x7fffffff : want;
         bad += !eval_case(body, "k", want, &shown, "%s of %08x %08x", rows[r].insn, as[i], bs[i]);
         ralloc_free(body);
      }
   }
   check(bad == 0, "div, rcp and sqrt of f32 with .rz, .rm and .rp (and .ftz) built from PTX give the host's values", "%u are wrong", bad);
}

static void
test_refusals(void)
{
   refused("sqrt.f32 without a form is refused",
           ".visible .entry k()\n{\n\t.reg .f32 %f<3>;\n\tsqrt.f32 %f2, %f1;\n\tret;\n}\n", "k", "sqrt needs a form");
   refused("rcp.rz.approx.f32 names two forms",
           ".visible .entry k()\n{\n\t.reg .f32 %f<3>;\n\trcp.rz.approx.f32 %f2, %f1;\n\tret;\n}\n", "k",
           "names both a rounding and .approx");
   refused("sqrt.rz.rm.f32 names two roundings",
           ".visible .entry k()\n{\n\t.reg .f32 %f<3>;\n\tsqrt.rz.rm.f32 %f2, %f1;\n\tret;\n}\n", "k", "names 2 roundings");
   refused("add.rz.f32 stays refused (only div, rcp and sqrt have the directed roundings built here)",
           ".visible .entry k()\n{\n\t.reg .f32 %f<4>;\n\tadd.rz.f32 %f3, %f1, %f2;\n\tret;\n}\n", "k", "");
}

/*
 * sqrt.approx.f32 is the unit (NIR's fsqrt) and nothing else: the evaluator's host root stands for it, and .ftz flushes before and after.
 * Whether the card's unit is within the ISA's bound is for a card row (measured; the bound is not asserted here).  tanh.approx is
 * refused with its reason (#3068).
 */
static void
test_approx_forms(void)
{
   static const uint32_t xs[] = { 0x3f800000, 0x40490fdb, 0x00000001, 0x007fffff, 0x7f7fffff, 0x80000000, 0x7f800000, 0xbf800000, 0x7fc00000 };
   unsigned bad = 0, shown = 0;

   for (unsigned ftz = 0; ftz < 2; ftz++) {
      for (unsigned i = 0; i < ARRAY_SIZE(xs); i++) {
         char *body = ralloc_asprintf(NULL,
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .f32 %%f<3>;\n"
            "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f1, 0x%x;\n\tsqrt.approx%s.f32 %%f2, %%f1;\n"
            "\tst.global.b32 [%%rd1], %%f2;\n\tret;\n}\n", xs[i], ftz ? ".ftz" : "");
         uint32_t want = host_result(F_SQRT, FE_TONEAREST, ftz, xs[i], 0);

         want = (want & 0x7fffffff) > 0x7f800000 ? 0x7fc00000 : want; /* the unit's NaN is the evaluator's host NaN */
         bad += !eval_case(body, "k", want, &shown, "sqrt.approx%s of %08x", ftz ? ".ftz" : "", xs[i]);
         ralloc_free(body);
      }
   }
   check(bad == 0, "sqrt.approx.f32 (and .ftz) is the unit's root", "%u are wrong", bad);
   refused("sqrt.approx.f64 is refused",
           ".visible .entry k()\n{\n\t.reg .f64 %d<3>;\n\tsqrt.approx.f64 %d2, %d1;\n\tret;\n}\n", "k", "exists for f32 only");
   refused("sqrt.approx.rn.f32 names a rounding and .approx",
           ".visible .entry k()\n{\n\t.reg .f32 %f<3>;\n\tsqrt.approx.rn.f32 %f2, %f1;\n\tret;\n}\n", "k", "names both a rounding and .approx");
   refused("tanh.approx.f32 is refused with its reason",
           ".visible .entry k()\n{\n\t.reg .f32 %f<3>;\n\ttanh.approx.f32 %f2, %f1;\n\tret;\n}\n", "k", "has no operation for the tanh of the unit");
}

void
run_dirf32(void)
{
   test_approx_forms();
   test_values();
   test_instructions();
   test_refusals();
}
