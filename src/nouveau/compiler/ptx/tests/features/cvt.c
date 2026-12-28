/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cvt.c: the feature test of libnvptx: the conversion of a register
 * wider than the type of the instruction, which the ISA reads in its low bits
 * (9.4.1).
 */

#include "features_test.h"
#include <math.h>

/* cvt of a 64-bit register to a 32-bit type: the low 32 bits. */
static void
test_cvt_wide(void)
{
   static const struct {
      uint64_t value;
      uint32_t want;
   } cases[] = {
      { 0, 0 },
      { 1, 1 },
      { 0xffffffffull, 0xffffffffu },
      { 0x100000000ull, 0 },
      { 0x123456789abcdef0ull, 0x9abcdef0u },
      { 0xffffffffffffffffull, 0xffffffffu },
   };
   unsigned i, n = 0, bad = 0;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      uint64_t got = 0;

      if (!eval_stored(ctx, ralloc_asprintf(ctx,
                       ".visible .entry k(.param .u64 p)\n{\n"
                       "\t.reg .b64 %%rd<3>;\n\t.reg .b32 %%r<3>;\n"
                       "\tld.param.u64 %%rd1, [p];\n"
                       "\tmov.b64 %%rd2, 0x%016llx;\n"
                       "\tcvt.u32.u64 %%r1, %%rd2;\n"
                       "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
                       (unsigned long long)cases[i].value), "k", &diag, &got) ||
          (uint32_t)got != cases[i].want) {
         if (bad++ < 5)
            printf("# cvt.u32.u64 of %016llx: got %08x want %08x (%s)\n",
                   (unsigned long long)cases[i].value, (uint32_t)got,
                   cases[i].want, diag.msg);
      }
      n++;
      ralloc_free(ctx);
   }

   check(bad == 0, "cvt of a wider register reads its low bits",
         "%u of %u cases are wrong", bad, n);
}

/*
 * cvt to a type narrower than its register (9.7.9.21, 9.4.1): the value is
 * chopped to the type and then sign-extended to the width of the register for
 * a signed type, zero-extended otherwise.  The reference is host arithmetic.
 */
struct narrow_form {
   const char *dtype;
   unsigned bits;
   bool is_signed;
};

static const struct narrow_form narrow_forms[] = {
   { "s8", 8, true }, { "u8", 8, false }, { "s16", 16, true }, { "u16", 16, false },
};

/* The register widths a type can be written to: its own and the next ones. */
static const unsigned narrow_regs[] = { 16, 32 };

static const uint32_t narrow_values[] = {
   0, 1, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x12345678, 0x80000000,
   0xffffff80, 0xffffffff,
};

/* The value of the register: the low bits of v, extended to the register. */
static uint32_t
narrow_reference(const struct narrow_form *f, unsigned reg_bits, uint32_t v)
{
   uint32_t chopped = v & ((1u << f->bits) - 1);
   uint32_t sign = 1u << (f->bits - 1);
   uint32_t reg_mask = reg_bits == 32 ? 0xffffffffu : (1u << reg_bits) - 1;

   if (f->is_signed && (chopped & sign))
      chopped |= ~((1u << f->bits) - 1);
   return chopped & reg_mask;
}

static void
test_cvt_narrow(void)
{
   unsigned n = 0, bad = 0, shown = 0;

   for (unsigned f = 0; f < ARRAY_SIZE(narrow_forms); f++) {
      for (unsigned r = 0; r < ARRAY_SIZE(narrow_regs); r++) {
         for (unsigned v = 0; v < ARRAY_SIZE(narrow_values); v++) {
            void *ctx = ralloc_context(NULL);
            const struct narrow_form *form = &narrow_forms[f];
            unsigned reg = narrow_regs[r];
            uint32_t want = narrow_reference(form, reg, narrow_values[v]);
            /* the register is read back whole: zero-extended to 32 bits */
            const char *body = ralloc_asprintf(ctx,
               ".visible .entry k(.param .u64 p)\n{\n"
               "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<3>;\n\t.reg .b%u %%w<2>;\n"
               "\tld.param.u64 %%rd1, [p];\n"
               "\tmov.b32 %%r1, 0x%x;\n"
               "\tcvt.%s.u32 %%w1, %%r1;\n"
               "\tcvt.u32.u%u %%r2, %%w1;\n"
               "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
               reg, narrow_values[v], form->dtype, reg);

            if (!eval_case(body, "k", want, &shown, "cvt.%s.u32 into b%u of %#x",
                           form->dtype, reg, narrow_values[v]))
               bad++;
            n++;
            ralloc_free(ctx);
         }
      }
   }

   check(bad == 0, "cvt to a narrow type extends to the register",
         "%u of %u cases are wrong", bad, n);
}

/*
 * cvt with an integer rounding (.rni, .rzi, .rmi, .rpi): float to integer,
 * and float to the float of the same type.  The reference is the arithmetic
 * of the host in double, whose rounding functions are exact; a float to an
 * integer is clamped to the range of the type, and NaN gives zero (a 32-bit
 * result of an f32), the one bit 1 << (width - 1) otherwise (the ISA).
 */
enum irnd { RNI, RZI, RMI, RPI };

/* A pair of types of a conversion, and the rounding that is run on it. */
struct irnd_form {
   const char *mode;      /* "rni" */
   enum irnd rounding;
   const char *dtype;     /* "s32" */
   unsigned dbits;        /* width of the result: the integer type, or the float */
   bool dsigned;
   bool dfloat;
   const char *atype;     /* "f32" */
   unsigned abits;
};

struct irnd_pair {
   const char *dtype;
   unsigned dbits;
   bool dsigned, dfloat;
   const char *atype;
   unsigned abits;
};

/* The pairs the ISA gives an integer rounding: a float to an integer, or to the float of its own type. */
static const struct irnd_pair irnd_pairs[] = {
   { "s32", 32, true, false, "f32", 32 }, { "u32", 32, false, false, "f32", 32 },
   { "s16", 16, true, false, "f32", 32 }, { "s64", 64, true, false, "f32", 32 },
   { "u64", 64, false, false, "f32", 32 }, { "s32", 32, true, false, "f64", 64 },
   { "u32", 32, false, false, "f64", 64 }, { "s16", 16, true, false, "f64", 64 },
   { "u16", 16, false, false, "f64", 64 }, { "s64", 64, true, false, "f64", 64 },
   { "u64", 64, false, false, "f64", 64 }, { "f32", 32, true, true, "f32", 32 },
   { "f64", 64, true, true, "f64", 64 },
};

static const struct {
   const char *mode;
   enum irnd rounding;
} irnd_modes[] = {
   { "rni", RNI }, { "rzi", RZI }, { "rmi", RMI }, { "rpi", RPI },
};

static const double irnd_values[] = {
   0.0, 0.4, 0.5, 0.6, 1.5, 2.5, 3.5, -0.4, -0.5, -0.6, -1.5, -2.5, 123.75, -123.75,
   32767.5, -32768.5, 70000.25, 3.0e9, -3.0e9, 1.0e30, -1.0e30, INFINITY, -INFINITY, NAN,
   9.3e18, -9.3e18, 1.0e19, 1.8446744073709552e19, -1.0e19, 4294967296.5,
};

static double
irnd_round(enum irnd mode, double x)
{
   switch (mode) {
   case RNI: return nearbyint(x); /* the default mode of the host: ties to even */
   case RZI: return trunc(x);
   case RMI: return floor(x);
   case RPI: return ceil(x);
   }
   return x;
}

/* The integer of the destination a rounded value gives, as the bits of the register. */
static uint64_t
irnd_to_integer(const struct irnd_form *f, double r)
{
   double lo = f->dsigned ? -ldexp(1.0, f->dbits - 1) : 0.0;
   double hi = ldexp(1.0, f->dsigned ? f->dbits - 1 : f->dbits); /* the first value over the range */
   uint64_t top = 1ull << (f->dbits - 1);
   uint64_t max = f->dsigned ? top - 1 : (f->dbits == 64 ? ~0ull : (1ull << f->dbits) - 1);
   uint64_t bits;

   if (isnan(r))
      bits = (f->abits == 64 || f->dbits == 64) ? top : 0; /* the most significant bit */
   else if (r >= hi)
      bits = max;
   else if (r < lo)
      bits = f->dsigned ? top : 0;
   else
      bits = f->dsigned ? (uint64_t)(int64_t)r : (uint64_t)r;
   /* a register of 32 bits: a 16-bit result is sign- or zero-extended to it */
   if (f->dbits == 16)
      return f->dsigned ? (uint32_t)(int32_t)(int16_t)bits : bits & 0xffffu;
   return f->dbits == 32 ? bits & 0xffffffffull : bits;
}

static uint64_t
irnd_reference(const struct irnd_form *f, double x)
{
   double r = irnd_round(f->rounding, x);

   if (!f->dfloat)
      return irnd_to_integer(f, r);
   if (f->dbits == 32) {
      float rf = (float)r;
      return isnan(rf) ? 0x7fc00000u : f2u(rf);
   }
   {
      uint64_t bits;

      if (isnan(r))
         return 0x7ff8000000000000ull;
      memcpy(&bits, &r, 8);
      return bits;
   }
}

static void
test_cvt_integer_rounding(void)
{
   unsigned n = 0, bad = 0, shown = 0;

   for (unsigned f = 0; f < ARRAY_SIZE(irnd_pairs) * ARRAY_SIZE(irnd_modes); f++) {
      const struct irnd_pair *pair = &irnd_pairs[f / ARRAY_SIZE(irnd_modes)];
      const struct irnd_form formed = {
         irnd_modes[f % ARRAY_SIZE(irnd_modes)].mode, irnd_modes[f % ARRAY_SIZE(irnd_modes)].rounding,
         pair->dtype, pair->dbits, pair->dsigned, pair->dfloat, pair->atype, pair->abits,
      };
      const struct irnd_form *form = &formed;

      for (unsigned v = 0; v < ARRAY_SIZE(irnd_values); v++) {
         void *ctx = ralloc_context(NULL);
         uint64_t abits = 0, want;
         double x = irnd_values[v];
         float xf = (float)x;
         bool wide = form->dbits == 64;

         if (form->abits == 32)
            abits = f2u(xf);
         else
            memcpy(&abits, &x, 8);
         if (form->abits == 32)
            x = (double)xf;
         want = irnd_reference(form, x);
         const char *body = ralloc_asprintf(ctx,
            ".visible .entry k(.param .u64 p)\n{\n"
            "\t.reg .b64 %%rd<2>;\n\t.reg .b%u %%a<2>;\n\t.reg .b%u %%d<2>;\n"
            "\tld.param.u64 %%rd1, [p];\n"
            "\tmov.b%u %%a1, 0x%llx;\n"
            "\tcvt.%s.%s.%s %%d1, %%a1;\n"
            "\tst.global.b%u [%%rd1], %%d1;\n\tret;\n}\n",
            form->abits, wide ? 64 : 32, form->abits, (unsigned long long)abits,
            form->mode, form->dtype, form->atype, wide ? 64 : 32);
         bool ok = wide ? eval_case64(body, "k", want, &shown, "cvt.%s.%s.%s of %g",
                                      form->mode, form->dtype, form->atype, x)
                        : eval_case(body, "k", want, &shown, "cvt.%s.%s.%s of %g",
                                    form->mode, form->dtype, form->atype, x);

         if (!ok)
            bad++;
         n++;
         ralloc_free(ctx);
      }
   }

   check(bad == 0, "cvt with an integer rounding rounds as the ISA says",
         "%u of %u cases are wrong", bad, n);
}

/* The forms of an integer rounding that are illegal: refused with a message. */
static void
test_cvt_integer_rounding_refused(void)
{
   static const char *const cases[] = {
      "rni of an integer source\tcvt.rni.s32.s32 %r1, %r2;\tan integer rounding",
      "rni of an integer to a float\tcvt.rni.f32.s32 %f1, %r2;\tan integer rounding",
      "rni of a float to another float\tcvt.rni.f32.f64 %f1, %d1;\tan integer rounding",
      "two integer roundings\tcvt.rni.rmi.s32.f32 %r1, %f1;\tthe instruction cvt names 2 roundings",
      "the same integer rounding twice\tcvt.rni.rni.s32.f32 %r1, %f1;\tthe instruction cvt names 2 roundings",
      "two roundings of a float\tcvt.rn.rzi.f32.f32 %f1, %f2;\tthe instruction cvt names 2 roundings",
      "a float and an integer rounding\tcvt.rn.rni.s32.f32 %r1, %f1;\tthe instruction cvt names 2 roundings",
      "rna is not built\tcvt.rna.f32.f64 %f1, %d1;\tthe modifier rna of the instruction cvt is not supported yet",
      "rs is not built\tcvt.rs.f32.f64 %f1, %d1;\tthe modifier rs of the instruction cvt is not supported yet",
      "relu is not dropped\tcvt.rn.relu.f32.f64 %f1, %d1;\tthe modifier relu of the instruction cvt is not supported yet",
      "satfinite is not dropped\tcvt.rn.satfinite.f32.f64 %f1, %d1;\tthe modifier satfinite of the instruction cvt is not supported yet",
      "a modifier cvt does not know\tcvt.rn.scaled.f32.f64 %f1, %d1;\tthe modifier scaled of the instruction cvt is not supported yet",
      "a rounding on a load\tld.rzi.u32 %r1, [%rd1];\tthe modifier rzi of the instruction ld is not supported yet",
      "a rounding on a store\tst.rna.u32 [%rd1], %r1;\tthe modifier rna of the instruction st is not supported yet",
      "a saturation on a move\tmov.sat.u32 %r1, %r2;\tthe modifier sat of the instruction mov is not supported yet",
      "two roundings of an add\tadd.rn.rn.f32 %f1, %f2, %f3;\tthe instruction add names 2 roundings",
      "two different roundings of an add\tadd.rn.rz.f32 %f1, %f2, %f3;\tthe instruction add names 2 roundings",
      "an integer rounding on an add\tadd.rzi.s32 %r1, %r2, %r3;\tthe modifier rzi of the instruction add is not supported yet",
      "a rounding of the other family on an add\tadd.rni.f32 %f1, %f2, %f3;\tthe modifier rni of the instruction add is not supported yet",
   };

   refused_rows(cases, ARRAY_SIZE(cases));
}

/* cvt has no bit types, and a result wider than its register is refused. */
static void
test_cvt_refusals(void)
{
   static const char *const cases[] = {
      "cvt.b8.b16 has no bit types\tcvt.b8.b16 %r1, %r2;\tcvt has no bit types (.b8 to .b64): write the .u or .s type of the same width",
      "cvt.u32.b32 has no bit types\tcvt.u32.b32 %r1, %r2;\tcvt has no bit types (.b8 to .b64): write the .u or .s type of the same width",
      "a 64-bit result in a 32-bit register\tcvt.u64.u32 %r1, %r2;\ta result of 64 bits does not fit the register %r1 of 32 bits",
   };

   refused_rows(cases, ARRAY_SIZE(cases));
}

void
run_cvt(void)
{
   test_cvt_wide();
   test_cvt_narrow();
   test_cvt_refusals();
   test_cvt_integer_rounding();
   test_cvt_integer_rounding_refused();
}
