/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/fmath.c: the feature test of libnvptx: the approximate functions
 * ex2, lg2, sin, cos, rsqrt and tanh, the flush to zero of the .ftz forms,
 * and testp.
 *
 * These forms are not IEEE: the PTX ISA gives each a bound on the error of
 * the hardware's result, and the builder maps each to the NIR operation NAK
 * gives to the hardware (so the builder adds no error of its own).  The
 * test computes the result on the host in double precision and holds the
 * builder's value to a bound that is looser than the ISA's (the constants
 * below), so that the check says what is certain: the right function, with
 * the right special values, flushing the right values.  The special values
 * (NaN, the infinities, the signed zeros) must match the host's exactly.
 */

#include "features_test.h"

#include <float.h>

/*
 * The error bounds the test enforces.  Each is looser than the ISA's figure
 * for the instruction (ex2 2^-22.5, lg2 2^-22.6, sin and cos 2^-20.9,
 * rsqrt 2^-22.9, tanh 2^-10.987), so a result the ISA allows is never
 * refused here and a wrong function always is.
 */
#define EX2_REL_ERR 0x1p-22
#define LG2_ERR 0x1p-21
#define SIN_COS_ABS_ERR 0x1p-20
#define RSQRT_REL_ERR 0x1p-22
#define TANH_REL_ERR 0x1p-10

/* A denormal result is correct to one step of the denormal grid. */
#define F32_DENORM_STEP 0x1p-149
#define F32_MIN_NORMAL 0x1p-126
#define F64_MIN_NORMAL 0x1p-1022

enum fn {
   FN_EX2,
   FN_LG2,
   FN_SIN,
   FN_COS,
   FN_RSQRT,
   FN_TANH,
};

static const struct {
   const char *name;
   double abs_err;
   double rel_err;
} fn_info[] = {
   [FN_EX2] = { "ex2", 0, EX2_REL_ERR },
   [FN_LG2] = { "lg2", LG2_ERR, LG2_ERR },
   [FN_SIN] = { "sin", SIN_COS_ABS_ERR, 0 },
   [FN_COS] = { "cos", SIN_COS_ABS_ERR, 0 },
   [FN_RSQRT] = { "rsqrt", 0, RSQRT_REL_ERR },
   [FN_TANH] = { "tanh", 0, TANH_REL_ERR },
};

static double
ref_fn(enum fn fn, double x)
{
   switch (fn) {
   case FN_EX2:
      return exp2(x);
   case FN_LG2:
      return log2(x);
   case FN_SIN:
      return sin(x);
   case FN_COS:
      return cos(x);
   case FN_RSQRT:
      return 1.0 / sqrt(x);
   default:
      return tanh(x);
   }
}

/* Flush a denormal double of the type's range to the zero of its sign. */
static double
flush_ref(double v, double min_normal)
{
   return fabs(v) < min_normal ? copysign(0.0, v) : v;
}

/* Is the result within the bound of the function (and the specials exact)? */
static bool
close_enough(enum fn fn, double got, double want, double denorm_step)
{
   double tol;

   if (isnan(want))
      return isnan(got);
   if (isnan(got) || isinf(want) || want == 0.0)
      return got == want && signbit(got) == signbit(want);

   tol = fn_info[fn].abs_err + fn_info[fn].rel_err * fabs(want) + denorm_step;
   /* The sine of a value is bounded by its absolute error only; lg2 either. */
   return fabs(got - want) <= tol;
}

/* The f32 operands as values; f2u gives their bits. */
static const float f32_vals[] = {
   0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 2.0f, 3.7f, -3.7f, 100.0f, -100.0f,
   1e-3f, 88.5f, -88.0f, 127.75f, -126.5f, -127.5f, -149.0f, -150.5f, 128.0f,
   0x1p-149f, -0x1p-149f, 0x1.fffffcp-127f, 0x1p-126f, FLT_MAX, -FLT_MAX,
   INFINITY, -INFINITY, NAN, -NAN, 10000.0f, 3.14159274f, 1.57079637f,
   0.785398185f,
};

static const uint64_t f64_ins[] = {
   0x0000000000000000ull, 0x8000000000000000ull, 0x3ff0000000000000ull,
   0x4000000000000000ull, 0x4010000000000000ull, 0x3fe0000000000000ull,
   0x0000000000000001ull, 0x000fffffffffffffull, 0x0010000000000000ull,
   0x7fefffffffffffffull, 0x7ff0000000000000ull, 0xfff0000000000000ull,
   0x7ff8000000000000ull, 0xbff0000000000000ull, 0x400921fb54442d18ull,
};

/* The kernels of the f32 functions, each form with and without .ftz. */
static void
test_fmath_f32(enum fn fn, bool ftz)
{
   struct tally t = { 0, 0, 0 };
   char opcode[40], name[80];
   struct math_op op = { opcode, 32, 32, 1 };
   unsigned i;

   snprintf(opcode, sizeof(opcode), "%s.approx%s.f32", fn_info[fn].name,
            ftz ? ".ftz" : "");
   for (i = 0; i < ARRAY_SIZE(f32_vals); i++) {
      uint32_t x = f2u(f32_vals[i]);
      double in = f32_to_double(x), want, got_d;
      uint64_t got;
      char why[96] = "";

      if (ftz)
         in = flush_ref(in, F32_MIN_NORMAL);
      /* The result is an f32: it overflows to infinity and underflows as one. */
      want = (double)(float)ref_fn(fn, in);
      if (ftz)
         want = flush_ref(want, F32_MIN_NORMAL);

      t.n++;
      if (!eval_op(&op, x, 0, &got, why, sizeof(why))) {
         tally_fail(&t, "%s %#x: %s", opcode, x, why);
         continue;
      }
      got_d = f32_to_double((uint32_t)got);
      if (!close_enough(fn, got_d, want, ftz ? 0 : F32_DENORM_STEP))
         tally_fail(&t, "%s %#x: got %.9g want %.9g", opcode, x, got_d, want);
   }

   snprintf(name, sizeof(name), "%s within the bound of the ISA, specials "
            "exact", opcode);
   check(t.bad == 0, name, "%u of %u cases are wrong", t.bad, t.n);
}

/* rsqrt.approx.f64, and the .ftz form the ISA names for it. */
static void
test_rsqrt_f64(bool ftz)
{
   struct tally t = { 0, 0, 0 };
   char opcode[40], name[80];
   struct math_op op = { opcode, MATH_WIDE, MATH_WIDE, 1 };
   unsigned i;

   snprintf(opcode, sizeof(opcode), "rsqrt.approx%s.f64", ftz ? ".ftz" : "");
   for (i = 0; i < ARRAY_SIZE(f64_ins); i++) {
      double in = f64_to_double(f64_ins[i]), want;
      uint64_t got;
      char why[96] = "";

      if (ftz)
         in = flush_ref(in, F64_MIN_NORMAL);
      want = ref_fn(FN_RSQRT, in);
      t.n++;
      if (!eval_op(&op, f64_ins[i], 0, &got, why, sizeof(why)))
         tally_fail(&t, "%s %#llx: %s", opcode,
                    (unsigned long long)f64_ins[i], why);
      else if (!close_enough(FN_RSQRT, f64_to_double(got), want, 0))
         tally_fail(&t, "%s %#llx: got %.17g want %.17g", opcode,
                    (unsigned long long)f64_ins[i], f64_to_double(got), want);
   }

   snprintf(name, sizeof(name), "%s within the bound, specials exact", opcode);
   check(t.bad == 0, name, "%u of %u cases are wrong", t.bad, t.n);
}

/* ex2 of a result that is a denormal: kept without .ftz, flushed with it. */
static void
test_ex2_denormal_result(void)
{
   struct math_op plain = { "ex2.approx.f32", 32, 32, 1 };
   struct math_op flush = { "ex2.approx.ftz.f32", 32, 32, 1 };
   uint64_t a = 0, b = 0;
   char why[96] = "";
   bool ok_a = eval_op(&plain, f2u(-127.0f), 0, &a, why, sizeof(why));
   bool ok_b = eval_op(&flush, f2u(-127.0f), 0, &b, why, sizeof(why));

   check(ok_a && a == 0x00400000u, "ex2.approx.f32 of -127 is the denormal "
         "2^-127", "got %#llx (%s)", (unsigned long long)a, why);
   check(ok_b && b == 0, "ex2.approx.ftz.f32 of -127 is +0", "got %#llx (%s)",
         (unsigned long long)b, why);
}

/* The classes of testp, against the classification of the host. */
static bool
ref_testp32(const char *cls, float v)
{
   if (!strcmp(cls, "normal"))
      return isnormal(v);
   if (!strcmp(cls, "subnormal"))
      return fpclassify(v) == FP_SUBNORMAL;
   return false;
}

static bool
ref_testp(const char *cls, double v)
{
   if (!strcmp(cls, "finite"))
      return isfinite(v);
   if (!strcmp(cls, "infinite"))
      return isinf(v);
   if (!strcmp(cls, "number"))
      return !isnan(v);
   if (!strcmp(cls, "notanumber"))
      return isnan(v);
   if (!strcmp(cls, "normal"))
      return isnormal(v);
   return fpclassify(v) == FP_SUBNORMAL;
}

static void
test_testp(void)
{
   static const char *const classes[] = {
      "finite", "infinite", "number", "notanumber", "normal", "subnormal",
   };
   struct tally t = { 0, 0, 0 };
   unsigned c, i, bits;

   for (c = 0; c < ARRAY_SIZE(classes); c++) {
      for (bits = 32; bits <= MATH_WIDE; bits += 32) {
         unsigned n = bits == MATH_WIDE ? ARRAY_SIZE(f64_ins) : ARRAY_SIZE(f32_vals);

         for (i = 0; i < n; i++) {
            uint64_t x = bits == MATH_WIDE ? f64_ins[i] : f2u(f32_vals[i]), got;
            double v = bits == MATH_WIDE ? f64_to_double(x)
                                         : f32_to_double((uint32_t)x);
            /* A denormal f32 is a normal double: classify it as an f32. */
            bool want = bits == MATH_WIDE ||
                        (strcmp(classes[c], "normal") &&
                         strcmp(classes[c], "subnormal"))
               ? ref_testp(classes[c], v)
               : ref_testp32(classes[c], u2f((uint32_t)x));
            char insn[96], why[96] = "";

            snprintf(insn, sizeof(insn), "testp.%s.f%u %%p1, %%%c1;\n"
                     "\tselp.u32 %%r3, 1, 0, %%p1;", classes[c], bits,
                     bits == MATH_WIDE ? 'q' : 'r');
            t.n++;
            if (!eval_insns(insn, bits, 32, x, 0, &got, why, sizeof(why)) ||
                got != want)
               tally_fail(&t, "testp.%s.f%u %#llx: got %llu want %d (%s)",
                          classes[c], bits, (unsigned long long)x,
                          (unsigned long long)got,
                          want, why);
         }
      }
   }

   check(t.bad == 0, "testp tells the six classes of f32 and f64 apart",
         "%u of %u cases are wrong", t.bad, t.n);
}

/* tanh.approx.f32 needs sm_75: an older target is refused, as ptxas does. */
static void
test_tanh_target(void)
{
   const char *kernel =
      ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n"
      "\ttanh.approx.f32 %r1, %r2;\n\tret;\n}\n";
   static const char *const targets[] = { "sm_70", "sm_75" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(targets); i++) {
      void *ctx = ralloc_context(NULL);
      char *text = ralloc_asprintf(ctx, ".version 9.0\n.target %s\n"
                                        ".address_size 64\n%s", targets[i],
                                   kernel);
      struct ptx_diag diag = { 0 };
      struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
      nir_shader *s = m ? ptx_to_nak_nir(ctx, m, "k", NULL, NULL, &diag) : NULL;
      bool refused_it = s == NULL && strstr(diag.msg, "needs sm_75") != NULL;
      char name[80];

      snprintf(name, sizeof(name), "tanh.approx.f32 on %s is %s", targets[i],
               i == 0 ? "refused" : "built");
      check(i == 0 ? refused_it : s != NULL, name, "got '%s'",
            s ? "a shader" : diag.msg);
      ralloc_free(ctx);
   }
}

/* The forms the builder refuses, and why. */
static void
test_fmath_refusals(void)
{
   static const char *const rows[] = {
      "ex2.f32 %f1, %f2;|ex2 needs the form .approx",
      "sin.approx.f64 %q1, %q2;|sin.approx takes f32",
      "lg2.approx.f16 %r1, %r2;|lg2.approx takes f32",
      "rsqrt.approx.s32 %r1, %r2;|rsqrt.approx takes f32 or f64",
      "tanh.approx.ftz.f32 %f1, %f2;|tanh has no .ftz form",
      "cos.approx.rn.f32 %f1, %f2;|cos has no modifier but .approx, .ftz",
      "ex2.approx.f32 %f1, %f2, %f2;|takes 2 operands, not 3",
      "testp.f32 %p1, %f1;|testp needs a test",
      "testp.finite.f16 %p1, %r1;|testp takes f32 or f64",
      "testp.finite.ftz.f32 %p1, %f1;|testp has no modifier but its test",
   };

   refuse_rows("fmath refusal", rows, ARRAY_SIZE(rows));
}

void
run_fmath(void)
{
   enum fn fn;

   for (fn = FN_EX2; fn <= FN_TANH; fn++) {
      test_fmath_f32(fn, false);
      if (fn != FN_TANH)
         test_fmath_f32(fn, true);
   }
   test_rsqrt_f64(false);
   test_rsqrt_f64(true);
   test_ex2_denormal_result();
   test_testp();
   test_tanh_target();
   test_fmath_refusals();
}
