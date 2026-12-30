/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/ftzforms.c: the feature test of libnvptx: the forms of arithmetic
 * that take .ftz and the ones that do not.  The fast division flushes with
 * .ftz, the instructions that have no .ftz refuse it, the forms that name
 * two roundings or a modifier the builder does not model are refused, and a
 * bf16 is compared as the f32 it is.
 */

#include "features_test.h"

/*
 * One instruction on two f32 bit patterns in %f2 and %f3: the bits that
 * "result" (the lines after the instruction) stores at the start of the output.
 */
static void
check_f32_pair(const char *insn, const char *result, uint32_t a, uint32_t b,
               uint32_t want, const char *what)
{
   void *ctx = ralloc_context(NULL);
   unsigned shown = 0;
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<2>;\n\t.reg .f32 %%f<4>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%f2, %#x;\n"
           "\tmov.b32 %%f3, %#x;\n\t%s\n%s\tret;\n}\n", a, b, insn, result);

   check(eval_case(body, "k", want, &shown, "%s", insn), what, "%s of %#x by %#x",
         insn, a, b);
   ralloc_free(ctx);
}

/* One division of two bit patterns: the bits of the quotient. */
static void
check_div(const char *insn, uint32_t num, uint32_t den, uint32_t want,
          const char *what)
{
   char *line = ralloc_asprintf(NULL, "%s %%f1, %%f2, %%f3;", insn);

   check_f32_pair(line, "\tst.global.b32 [%rd1], %f1;\n", num, den, want, what);
   ralloc_free(line);
}

static void
test_fast_division_ftz(void)
{
   static const char *const forms[] = { "div.approx.ftz.f32",
                                        "div.full.ftz.f32" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(forms); i++) {
      /* A denormal numerator is flushed: 0 / 1.0. */
      check_div(forms[i], 0x00000001u, 0x3f800000u, 0x00000000u,
                ".ftz flushes a denormal numerator");
      /* A denormal denominator is flushed: 1.0 / 0 is infinity. */
      check_div(forms[i], 0x3f800000u, 0x00000001u, 0x7f800000u,
                ".ftz flushes a denormal denominator");
      /* A normal quotient that is denormal is flushed: 2^-100 / 2^30. */
      check_div(forms[i], 0x0d800000u, 0x4e800000u, 0x00000000u,
                ".ftz flushes a denormal quotient");
      check_div(forms[i], 0x40000000u, 0x40800000u, 0x3f000000u,
                ".ftz leaves a normal quotient (2 / 4)");
   }
}

/*
 * The named bits of the floats are the bits of the formats: the sign, the
 * magnitude and the smallest normal of an f16, an f32 and the two halves of an
 * f16x2.  The scope of a .sys fence is wider than the device.
 */
#include "middle/ptx_nir_insns.h"

_Static_assert(PTX_NIR_F16_SIGN == 0x8000u, "the sign of an f16");
_Static_assert(PTX_NIR_F16_MAGNITUDE == 0x7fffu, "the magnitude of an f16");
_Static_assert(PTX_NIR_F16_MIN_NORMAL == 0x0400u, "2^-14 as an f16");
_Static_assert(PTX_NIR_F32_SIGN == 0x80000000u, "the sign of an f32");
_Static_assert(PTX_NIR_F32_MAGNITUDE == 0x7fffffffu, "the magnitude of an f32");
_Static_assert(PTX_NIR_F32_MIN_NORMAL == 0x00800000u, "2^-126 as an f32");
_Static_assert(PTX_NIR_F16X2_SIGNS == 0x80008000u, "the two signs of an f16x2");
_Static_assert(PTX_NIR_F16X2_MAGNITUDES == 0x7fff7fffu,
               "the two magnitudes of an f16x2");
_Static_assert(SCOPE_CROSS_DEVICE > SCOPE_DEVICE,
               "the scope of a .sys fence is wider than the device");

static void
test_refused_forms(void)
{
   refused_insn("rcp.rn.approx names two forms", "rcp.rn.approx.f32 %f1, %f2;",
                "rcp.f32 names both a rounding and .approx: write one of them");
   refused_insn("selp.ftz has no ftz form", "selp.ftz.f32 %f1, %f2, %f1, %p1;",
                "the instruction selp has no .ftz form");
   refused_insn("bfe.ftz has no ftz form", "bfe.u32.ftz %r1, %r2, %r1, %r2;",
                "the instruction bfe has no .ftz form");
   refused_insn("add.ftz of an integer", "add.ftz.s32 %r1, %r2, %r3;",
                "the modifier ftz of the instruction add exists for the "
                "floats, not for s32");
   refused_insn("mul.ftz of an integer", "mul.lo.ftz.s32 %r1, %r2, %r3;",
                "the modifier ftz of the instruction mul exists for the "
                "floats, not for s32");
   refused_insn("selp with a modifier it has not", "selp.foo.u32 %r1, %r2, %r3, %p1;",
                "the modifier foo is not a form of the instruction selp");
   refused_insn("bfe with sat", "bfe.sat.u32 %r1, %r2, 4, 8;",
                "the modifier sat is not a form of the instruction bfe");
   refused_insn("setp with sat", "setp.lt.sat.f32 %p1, %f1, %f2;",
                "the modifier sat is not a form of the instruction setp");
   refused_insn("setp with abs", "setp.lt.abs.f32 %p1, %f1, %f2;",
                "the modifier abs is not a form of the instruction setp");
   refused_insn("not.ftz has no ftz form", "not.ftz.b32 %r1, %r2;",
                "the instruction not has no .ftz form");
   refused_insn("and.ftz has no ftz form", "and.ftz.b32 %r1, %r2, %r3;",
                "the instruction and has no .ftz form");
   refused_insn("shl.ftz has no ftz form", "shl.ftz.b32 %r1, %r2, 3;",
                "the instruction shl has no .ftz form");
   refused_insn("mad.ftz of an f64", "mad.rn.ftz.f64 %q1, %q2, %q1, %q2;",
                "the modifier ftz of the instruction mad needs the type f32");
   refused_insn("mad.ftz of a bf16", "mad.rn.ftz.bf16 %h1, %h1, %h1, %h1;",
                "the instruction mad is supported for f32 and f64 only");
   refused_insn("fma.ftz of a bf16", "fma.rn.ftz.bf16 %h1, %h1, %h1, %h1;",
                "the instruction fma is supported for f32 and f64 only");
   refused_insn("div.rn.ftz of an f64", "div.rn.ftz.f64 %q1, %q2, %q1;",
                "the modifier ftz of the instruction div exists for f32, not "
                "for .f64");
   refused_insn("neg.ftz of an f64", "neg.ftz.f64 %q1, %q2;",
                "neg.ftz exists for f32, f16 and f16x2, not for .f64");
   refused_insn("neg.ftz of a bf16", "neg.ftz.bf16 %r1, %r2;",
                "neg.ftz exists for f32, f16 and f16x2, not for .bf16");
   refused_insn("min.abs alone", "min.abs.f32 %f1, %f2, %f1;",
                "the modifier abs of min is not supported by this compiler");
   refused_insn("max.abs alone", "max.abs.f32 %f1, %f2, %f1;",
                "the modifier abs of max is not supported by this compiler");
}

/* One bf16 compare of two bit patterns: 1 when it holds. */
static void
check_bf16_setp(const char *cmp, unsigned a, unsigned b, unsigned want,
                const char *what)
{
   void *ctx = ralloc_context(NULL);
   unsigned shown = 0;
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<2>;\n\t.reg .b16 %%rs<3>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b16 %%rs1, %#x;\n"
           "\tmov.b16 %%rs2, %#x;\n\tsetp.%s.bf16 %%p1, %%rs1, %%rs2;\n"
           "\tselp.u32 %%r1, 1, 0, %%p1;\n"
           "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", a, b, cmp);

   check(eval_case(body, "k", want, &shown, "setp.%s.bf16", cmp), what,
         "setp.%s.bf16 of %#x and %#x", cmp, a, b);
   ralloc_free(ctx);
}

static void
test_bf16_compare(void)
{
   /* 2^122 < 2^127 as bf16s; as IEEE halves both bit patterns are NaN. */
   check_bf16_setp("lt", 0x7C80, 0x7F00, 1, "bf16 is compared as the f32 it is");
   check_bf16_setp("gt", 0x7C80, 0x7F00, 0, "bf16 gt of a smaller value");
   check_bf16_setp("eq", 0x3f80, 0x3f80, 1, "bf16 eq of one value");
   check_bf16_setp("ne", 0x3f80, 0xbf80, 1, "bf16 ne of two values");
   /* A NaN is not equal to itself and is unordered. */
   check_bf16_setp("eq", 0x7fc0, 0x7fc0, 0, "bf16 NaN is not equal to itself");
   check_bf16_setp("ne", 0x7fc0, 0x7fc0, 0, "bf16 ne is ordered: a NaN is false");
   check_bf16_setp("neu", 0x7fc0, 0x7fc0, 1, "bf16 neu is unordered: a NaN holds");
   check_bf16_setp("lt", 0x7fc0, 0x3f80, 0, "bf16 NaN is not less than 1.0");
}

/* One cvt of a value, the bits of its result at the start of the output. */
static void
check_cvt(const char *insn, const char *src_decl, const char *dst_decl,
          uint64_t value, uint64_t want)
{
   void *ctx = ralloc_context(NULL);
   unsigned shown = 0;
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg %s %%s<2>;\n\t.reg %s %%d<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.%s %%s1, %#llx;\n"
           "\t%s %%d1, %%s1;\n\tst.global.%s [%%rd1], %%d1;\n\tret;\n}\n",
      src_decl, dst_decl, src_decl + 1, (unsigned long long)value, insn,
      dst_decl + 1);

   check(eval_case(body, "k", want, &shown, "%s %#llx", insn,
                   (unsigned long long)value),
         "cvt gives the result the flush of its form",
         "%s of %#llx", insn, (unsigned long long)value);
   ralloc_free(ctx);
}

/* One setp of two bit patterns: 1 when it holds. */
static void
check_setp(const char *insn, uint32_t a, uint32_t b, unsigned want,
           const char *what)
{
   char *line = ralloc_asprintf(NULL, "%s %%p1, %%f2, %%f3;", insn);

   check_f32_pair(line, "\tselp.u32 %r1, 1, 0, %p1;\n"
                        "\tst.global.b32 [%rd1], %r1;\n", a, b, want, what);
   ralloc_free(line);
}

static void
test_setp_ftz(void)
{
   /* A denormal is zero under .ftz: 2^-149 > 0 does not hold, 2^-149 == 0 does. */
   check_setp("setp.gt.f32", 0x00000001u, 0x00000000u, 1, "setp keeps a denormal");
   check_setp("setp.gt.ftz.f32", 0x00000001u, 0x00000000u, 0,
              "setp.ftz flushes a denormal operand");
   check_setp("setp.eq.ftz.f32", 0x00000001u, 0x80000001u, 1,
              "setp.ftz flushes both denormals to zero");
   check_setp("setp.gt.ftz.f32", 0x3f800000u, 0x00000001u, 1,
              "setp.ftz of a normal against a denormal");
}

static void
test_cvt_ftz(void)
{
   /* 2^-20 is an f32 normal and an f16 denormal (0x0010). */
   check_cvt("cvt.rn.f16.f32", ".b32", ".b16", 0x35800000u, 0x0010);
   check_cvt("cvt.rn.ftz.f16.f32", ".b32", ".b16", 0x35800000u, 0x0000);
   check_cvt("cvt.rn.ftz.f16.f32", ".b32", ".b16", 0xb5800000u, 0x8000);
   check_cvt("cvt.rn.ftz.f16.f32", ".b32", ".b16", 0x3f800000u, 0x3c00);
   check_cvt("cvt.f32.f16", ".b16", ".b32", 0x0010, 0x35800000u);
   check_cvt("cvt.rn.ftz.f32.f32", ".b32", ".b32", 0x00000001u, 0);
   refused_insn("cvt.ftz of two integers", "cvt.ftz.s32.s16 %r1, %r2;",
                "cvt.ftz is the form of an f32 source");
   refused_insn("cvt.ftz of an f64 to an f16", "cvt.rn.ftz.f16.f64 %r1, %q1;",
                "cvt.ftz is the form of an f32 source");
   refused_insn("cvt.ftz of an f16 to an f32", "cvt.ftz.f32.f16 %r1, %r2;",
                "cvt.ftz is the form of an f32 source");
   refused_insn("setp.ftz of an integer", "setp.gt.ftz.s32 %p1, %r1, %r2;",
                "setp.ftz exists for f32 and f16");
   refused_insn("setp.ftz of a bf16", "setp.gt.ftz.bf16 %p1, %r1, %r2;",
                "setp.ftz exists for f32 and f16");
}

void
run_ftzforms(void)
{
   test_cvt_ftz();
   test_setp_ftz();
   test_fast_division_ftz();
   test_refused_forms();
   test_bf16_compare();
}
