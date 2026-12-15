/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/sqrt.c: the feature test of libnvptx: sqrt.rn, sqrt.rz, sqrt.rm,
 * sqrt.rp of f32 and f64, sqrt.approx and the flush to zero, against the
 * square root of the host in the same rounding mode.  The IEEE forms are
 * exact: every result is compared bit for bit (a NaN with any NaN).
 *
 * Two kinds of check.  The kernels of one instruction go through the whole
 * builder.  The builder function ptx_nir_sqrt is run on thousands of inputs
 * with the first approximation of the root exact, off by several ulps and off
 * by a part in 2^16 (f32) or 2^24 (f64), because the hardware's is never
 * exact and the rounded root must not depend on it.
 */

#include "features_test.h"

#include <fenv.h>

#define F32_SIGN 0x80000000u
#define F32_EXP 0x7f800000u
#define F64_EXP 0x7ff0000000000000ull

static const int host_mode[] = {
   [PTX_NIR_ROUND_RN] = FE_TONEAREST,
   [PTX_NIR_ROUND_RZ] = FE_TOWARDZERO,
   [PTX_NIR_ROUND_RM] = FE_DOWNWARD,
   [PTX_NIR_ROUND_RP] = FE_UPWARD,
};

static const char *const mode_name[] = {
   [PTX_NIR_ROUND_RN] = "rn", [PTX_NIR_ROUND_RZ] = "rz",
   [PTX_NIR_ROUND_RM] = "rm", [PTX_NIR_ROUND_RP] = "rp",
};

/* The square root of the host in the rounding mode, as bits. */
static uint32_t
host_sqrt32(uint32_t x, enum ptx_nir_round rnd)
{
   volatile float v = u2f(x), r;
   int saved = fegetround();

   fesetround(host_mode[rnd]);
   r = sqrtf(v);
   fesetround(saved);
   return f2u(r);
}

static uint64_t
host_sqrt64(uint64_t x, enum ptx_nir_round rnd)
{
   volatile double v = f64_to_double(x), r;
   int saved = fegetround();

   fesetround(host_mode[rnd]);
   r = sqrt(v);
   fesetround(saved);
   return double_to_f64(r);
}

static uint64_t
host_sqrt(uint64_t x, unsigned bits, enum ptx_nir_round rnd)
{
   return bits == MATH_WIDE ? host_sqrt64(x, rnd) : host_sqrt32(x, rnd);
}

static bool
is_nan_bits(uint64_t x, unsigned bits)
{
   return bits == MATH_WIDE ? (x & ~(1ull << 63)) > F64_EXP
                            : (uint32_t)(x & ~F32_SIGN) > F32_EXP;
}

/* The same result: the bits, or two NaNs (the ISA does not fix a payload). */
static bool
same_result(uint64_t got, uint64_t want, unsigned bits)
{
   if (is_nan_bits(got, bits) && is_nan_bits(want, bits))
      return true;
   return got == want;
}

/* Operands: the classes that matter, f32 first. */
static const uint32_t f32_ops[] = {
   0x00000000u, 0x80000000u, 0x00000001u, 0x80000001u, 0x007fffffu,
   0x00800000u, 0x00800001u, 0x1f7fffffu, 0x1f800000u, 0x1f800001u,
   0x3f800000u, 0x3f800001u, 0x3f7fffffu, 0x40000000u, 0x40400000u,
   0x40800000u, 0x3e800000u, 0x3eaaaaabu, 0x7f7fffffu, 0x7f7ffffeu,
   0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u, 0xbf800000u,
   0x80800000u, 0x4b7fffffu, 0x3fc90fdbu,
};

static const uint64_t f64_ops[] = {
   0x0000000000000000ull, 0x8000000000000000ull, 0x0000000000000001ull,
   0x8000000000000001ull, 0x000fffffffffffffull, 0x0010000000000000ull,
   0x0010000000000001ull, 0x07afffffffffffffull, 0x07b0000000000000ull,
   0x07b0000000000001ull, 0x3ff0000000000000ull, 0x3ff0000000000001ull,
   0x3fefffffffffffffull, 0x4000000000000000ull, 0x4008000000000000ull,
   0x4010000000000000ull, 0x3fd0000000000000ull, 0x7fefffffffffffffull,
   0x7feffffffffffffeull, 0x7ff0000000000000ull, 0xfff0000000000000ull,
   0x7ff8000000000000ull, 0xfff8000000000000ull, 0xbff0000000000000ull,
   0x8010000000000000ull, 0x400921fb54442d18ull,
};

/* The kernels of one instruction, in every form of f32 and f64. */
static void
test_sqrt_kernels(void)
{
   struct tally t = { 0, 0, 0 };
   unsigned bits, m, i;

   for (bits = 32; bits <= MATH_WIDE; bits += 32) {
      unsigned n = bits == MATH_WIDE ? ARRAY_SIZE(f64_ops) : ARRAY_SIZE(f32_ops);

      for (m = 0; m < ARRAY_SIZE(mode_name); m++) {
         char opcode[32];
         struct math_op op = { opcode, bits, bits, 1 };

         snprintf(opcode, sizeof(opcode), "sqrt.%s.f%u", mode_name[m], bits);
         for (i = 0; i < n; i++) {
            uint64_t x = bits == MATH_WIDE ? f64_ops[i] : f32_ops[i], got;
            uint64_t want = host_sqrt(x, bits, m);
            char why[96] = "";

            t.n++;
            if (!eval_op(&op, x, 0, &got, why, sizeof(why)) ||
                !same_result(got, want, bits))
               tally_fail(&t, "%s %#llx: got %#llx want %#llx (%s)", opcode,
                          (unsigned long long)x, (unsigned long long)got,
                          (unsigned long long)want, why);
         }
      }
   }

   check(t.bad == 0, "sqrt.rn, rz, rm and rp of f32 and f64 are the host's "
         "rounded roots", "%u of %u cases are wrong", t.bad, t.n);
}

/* sqrt.rn.ftz.f32 reads a denormal as zero; sqrt.approx is the hardware's. */
static void
test_sqrt_ftz_approx(void)
{
   struct tally ftz = { 0, 0, 0 }, apx = { 0, 0, 0 };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(f32_ops); i++) {
      uint32_t x = f32_ops[i];
      bool flushed = (x & F32_EXP) == 0;
      uint64_t got, want;
      char why[96] = "";
      struct math_op rn = { "sqrt.rn.ftz.f32", 32, 32, 1 };
      struct math_op ap = { "sqrt.approx.f32", 32, 32, 1 };
      struct math_op apz = { "sqrt.approx.ftz.f32", 32, 32, 1 };

      /* The root of the flushed operand: a zero of the sign of x. */
      want = flushed ? (x & F32_SIGN) : host_sqrt32(x, PTX_NIR_ROUND_RN);
      ftz.n++;
      if (!eval_op(&rn, x, 0, &got, why, sizeof(why)) ||
          !same_result(got, want, 32))
         tally_fail(&ftz, "sqrt.rn.ftz.f32 %#x: got %#llx want %#llx (%s)", x,
                    (unsigned long long)got, (unsigned long long)want, why);

      /* approx: the evaluator's root is exact, so the bits are the host's. */
      want = host_sqrt32(x, PTX_NIR_ROUND_RN);
      apx.n++;
      if (!eval_op(&ap, x, 0, &got, why, sizeof(why)) ||
          !same_result(got, want, 32))
         tally_fail(&apx, "sqrt.approx.f32 %#x: got %#llx want %#llx (%s)", x,
                    (unsigned long long)got, (unsigned long long)want, why);

      want = flushed ? (x & F32_SIGN) : want;
      apx.n++;
      if (!eval_op(&apz, x, 0, &got, why, sizeof(why)) ||
          !same_result(got, want, 32))
         tally_fail(&apx, "sqrt.approx.ftz.f32 %#x: got %#llx want %#llx (%s)",
                    x, (unsigned long long)got, (unsigned long long)want, why);
   }

   check(ftz.bad == 0, "sqrt.rn.ftz.f32 flushes a denormal operand",
         "%u of %u cases are wrong", ftz.bad, ftz.n);
   check(apx.bad == 0, "sqrt.approx.f32 and .ftz are the hardware root",
         "%u of %u cases are wrong", apx.bad, apx.n);
}

/* The inputs of the builder test: every class, many of them hard. */
static unsigned
gen_inputs(uint64_t *v, unsigned cap, unsigned bits)
{
   uint64_t state = 0x9e3779b97f4a7c15ull ^ bits;
   unsigned n = 0, i, mant = bits == MATH_WIDE ? 52 : 23;
   uint64_t mask = bits == MATH_WIDE ? ~0ull : 0xffffffffull;
   uint64_t one = 1ull << mant, expmask = (bits == MATH_WIDE ? 0x7ffull : 0xffull) << mant;

   for (i = 0; i < (bits == MATH_WIDE ? ARRAY_SIZE(f64_ops) : ARRAY_SIZE(f32_ops)) && n < cap; i++)
      v[n++] = bits == MATH_WIDE ? f64_ops[i] : f32_ops[i];

   while (n + 8 <= cap) {
      uint64_t r = lcg_next(&state) & mask;
      uint64_t pos_normal = (r & (one - 1)) | (((r >> mant) % ((expmask >> mant) - 1) + 1) << mant);
      uint64_t denorm = r & (one - 1);
      /* A mantissa m with an exponent: the root of x = m*m, near a tie. */
      long double c = (long double)(one | (r & (one - 1)));
      long double mid = (c + 0.5L) * (long double)(1u << (i & 7));
      long double sq = mid * mid;
      uint64_t near_tie;

      if (bits == MATH_WIDE) {
         double d = (double)sq;

         near_tie = double_to_f64(d);
      } else {
         near_tie = f2u((float)sq);
      }
      v[n++] = pos_normal;
      v[n++] = pos_normal | (1ull << (bits - 1));
      v[n++] = denorm;
      v[n++] = near_tie;
      v[n++] = near_tie + 1;
      v[n++] = near_tie - 1;
      v[n++] = one * ((r >> 8) % ((expmask >> mant) - 1) + 1); /* a power of two */
      v[n++] = one * ((r >> 8) % ((expmask >> mant) - 1) + 1) - 1; /* just below */
      i++;
   }
   return n;
}

/* The approximations: exact, off by ulps, and off by a relative error. */
struct approx {
   int ulps;       /* bits added to the root */
   int rel_shift;  /* the relative error is 2^-rel_shift, or 0 for none */
   unsigned bits;
};

static nir_def *
approx_root(nir_builder *b, nir_def *x, void *data)
{
   const struct approx *a = data;
   nir_def *r = nir_fsqrt(b, x);

   if (a->rel_shift) {
      uint64_t one = a->bits == MATH_WIDE ? 0x3ff0000000000000ull : 0x3f800000u;
      unsigned mant = a->bits == MATH_WIDE ? 52 : 23;
      uint64_t err = one + (1ull << (mant - a->rel_shift)); /* 1 + 2^-rel */

      r = nir_fmul(b, r, nir_imm_intN_t(b, err, a->bits));
   }
   return nir_iadd_imm(b, r, a->ulps);
}

static const nir_shader_compiler_options sqrt_options = { 0 };

/* A shader that takes the root of the operand in the constant buffer. */
static nir_shader *
sqrt_shader(unsigned bits, enum ptx_nir_round rnd, const struct approx *a,
            nir_def **result)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE,
                                                  &sqrt_options, "sqrt");
   nir_def *x = nir_ldc_nv(&b, 1, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
                           .access = ACCESS_CAN_REORDER, .align_mul = 4,
                           .align_offset = 0);
   nir_def *r;

   if (bits == MATH_WIDE) {
      nir_def *hi = nir_ldc_nv(&b, 1, 32, nir_imm_int(&b, 0),
                               nir_imm_int(&b, 4), .access = ACCESS_CAN_REORDER,
                               .align_mul = 4, .align_offset = 0);

      x = nir_pack_64_2x32_split(&b, x, hi);
   }
   r = ptx_nir_sqrt(&b, x, bits, rnd, approx_root, (void *)a);
   nir_store_global(&b, r, nir_imm_int64(&b, 0), .align_mul = 4,
                    .align_offset = 0, .write_mask = 1);

   /* What NAK runs on it before it makes code. */
   nir_opt_algebraic(b.shader);
   nir_opt_constant_folding(b.shader);
   nir_opt_cse(b.shader);
   nir_opt_algebraic_late(b.shader);
   nir_opt_dce(b.shader);
   *result = find_intr(b.shader, nir_intrinsic_store_global, 0)->src[0].ssa;
   return b.shader;
}

static void
test_sqrt_builder(void)
{
   static const struct approx variants[] = {
      { 0, 0 }, { 1, 0 }, { -1, 0 }, { 3, 0 }, { -3, 0 },
      { 0, 16 },
   };
   enum { CAP = 1200 };
   uint64_t *in = malloc(CAP * sizeof(*in));
   unsigned bits, m, v, i;

   for (bits = 32; bits <= MATH_WIDE; bits += 32) {
      unsigned n = gen_inputs(in, CAP, bits);

      for (m = 0; m < ARRAY_SIZE(mode_name); m++) {
         struct tally t = { 0, 0, 0 };
         char name[96];

         for (v = 0; v < ARRAY_SIZE(variants); v++) {
            struct approx a = variants[v];
            nir_def *res;
            nir_shader *s;

            a.bits = bits;
            if (a.rel_shift == 16 && bits == MATH_WIDE)
               a.rel_shift = 24;
            s = sqrt_shader(bits, m, &a, &res);
            for (i = 0; i < n; i++) {
               struct ev e = { .in = { (uint32_t)in[i], in[i] >> 32 } };
               uint64_t got = ev_def(&e, res), want = host_sqrt(in[i], bits, m);

               t.n++;
               if (e.bad || !same_result(bits == 32 ? (uint32_t)got : got,
                                         want, bits))
                  tally_fail(&t, "sqrt.%s f%u %#llx (ulps %d, rel %d): got "
                             "%#llx want %#llx", mode_name[m], bits,
                             (unsigned long long)in[i], a.ulps, a.rel_shift,
                             (unsigned long long)got, (unsigned long long)want);
            }
            ralloc_free(s);
         }
         snprintf(name, sizeof(name), "sqrt.%s.f%u is the host's rounded root "
                  "for any first approximation", mode_name[m], bits);
         check(t.bad == 0, name, "%u of %u cases are wrong", t.bad, t.n);
      }
   }
   free(in);
}

/* The forms the builder refuses, and why. */
static void
test_sqrt_refusals(void)
{
   static const char *const rows[] = {
      "sqrt.f32 %f1, %f2;|sqrt needs a form",
      "sqrt.approx.f64 %q1, %q2;|sqrt.approx is a form of f32 only",
      "sqrt.rn.ftz.f64 %q1, %q2;|the modifier ftz of sqrt is a form of f32",
      "sqrt.rn.f16 %r1, %r2;|sqrt takes f32 or f64",
      "sqrt.rn.s32 %r1, %r2;|sqrt takes f32 or f64",
      "sqrt.rn.rz.f32 %f1, %f2;|sqrt has no modifier but its type",
      "sqrt.rn.f32 %f1, %f2, %f2;|takes 2 operands, not 3",
   };

   refuse_rows("sqrt refusal", rows, ARRAY_SIZE(rows));
}

void
run_sqrt(void)
{
   test_sqrt_kernels();
   test_sqrt_ftz_approx();
   test_sqrt_builder();
   test_sqrt_refusals();
}
