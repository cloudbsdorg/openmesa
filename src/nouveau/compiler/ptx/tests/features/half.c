/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/half.c: the feature test of libnvptx: the half types, the
 * conversions to and from f16 and bf16, and the packed f16x2 multiply.
 */

#include "features_test.h"

/* The declaration and the move width of the two registers of a direction. */
struct half_dir {
   const char *src_decl, *src_mov;
   const char *dst_decl, *dst_mov;
   const char *form;
};

/* The counters of one group of cases. */
struct half_count {
   unsigned shown, bad, n;
};

static const struct half_dir f16_fwd_dir = {
   ".b32", "b32", ".b16", "b16", "cvt.rn.f16.f32",
};
static const struct half_dir f16_rev_dir = {
   ".b16", "b16", ".f32", "b32", "cvt.f32.f16",
};
static const struct half_dir bf16_fwd_dir = {
   ".b32", "b32", ".b16", "b16", "cvt.rn.bf16.f32",
};
static const struct half_dir bf16_rev_dir = {
   ".b16", "b16", ".f32", "b32", "cvt.f32.bf16",
};
static const struct half_dir bf16_f16_dir = {
   ".b16", "b16", ".b16", "b16", "cvt.rn.f16.bf16",
};
static const struct half_dir f16_bf16_dir = {
   ".b16", "b16", ".b16", "b16", "cvt.rn.bf16.f16",
};
static const struct half_dir bf16_s32_dir = {
   ".b16", "b16", ".b32", "b32", "cvt.rzi.s32.bf16",
};

/*
 * One direction of a half conversion: the value, what it should be, and the
 * direction whose declaration and conversion the kernel takes.
 */
static void
check_half_cvt(const char *name, const struct half_dir *dir, uint32_t value,
               uint32_t want, struct half_count *count)
{
   void *ctx = ralloc_context(NULL);
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg %s %%s<2>;\n\t.reg %s %%d<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n"
           "\tmov.%s %%s1, %#x;\n"
           "\t%s %%d1, %%s1;\n"
           "\tst.global.%s [%%rd1], %%d1;\n\tret;\n}\n",
      dir->src_decl, dir->dst_decl, dir->src_mov, value, dir->form,
      dir->dst_mov);

   count->n++;
   if (!eval_case(body, "k", want, &count->shown, "%s %#x", name, value))
      count->bad++;
   ralloc_free(ctx);
}

/*
 * cvt.rn.{f16,bf16}.f32 and cvt.f32.{f16,bf16}: the round to nearest even of
 * the ISA, and the value the half has when it is read back.  The four tables
 * are the two directions of the two types.
 */
static void
test_half_cvt(void)
{
   static const struct {
      uint32_t f32;
      uint16_t h;
   } f16_fwd[] = {
      { 0x3f800000u, 0x3c00 }, /* 1.0 */
      { 0x3f000000u, 0x3800 }, /* 0.5 */
      { 0xc0000000u, 0xc000 }, /* -2.0 */
      { 0x00000000u, 0x0000 }, /* 0.0 */
      { 0x3f802000u, 0x3c01 }, /* 1 + 2^-10, exact */
      { 0x3f803000u, 0x3c02 }, /* 1 + 1.5 * 2^-10, rounds up */
      { 0x7f800000u, 0x7c00 }, /* infinity */
   };
   static const struct {
      uint32_t f32;
      uint16_t h;
   } f16_rev[] = {
      { 0x3f800000u, 0x3c00 }, /* 1.0 */
      { 0x3f000000u, 0x3800 }, /* 0.5 */
      { 0xc0000000u, 0xc000 }, /* -2.0 */
      { 0x00000000u, 0x0000 }, /* 0.0 */
      { 0x3f802000u, 0x3c01 }, /* 1 + 2^-10 */
      { 0x3f804000u, 0x3c02 }, /* 1 + 2^-9 */
      { 0x7f800000u, 0x7c00 }, /* infinity */
   };
   static const struct {
      uint32_t f32;
      uint16_t h;
   } bf16_fwd[] = {
      { 0x3f800000u, 0x3f80 }, /* 1.0 */
      { 0x3f000000u, 0x3f00 }, /* 0.5 */
      { 0xc0000000u, 0xc000 }, /* -2.0 */
      { 0x00000000u, 0x0000 }, /* 0.0 */
      { 0x3f802000u, 0x3f80 }, /* 1 + 2^-10 rounds back to 1.0 */
      { 0x3f810000u, 0x3f81 }, /* 1 + 2^-8 is representable */
   };
   static const struct {
      uint32_t f32;
      uint16_t h;
   } bf16_rev[] = {
      { 0x3f800000u, 0x3f80 }, /* 1.0 */
      { 0x3f000000u, 0x3f00 }, /* 0.5 */
      { 0xc0000000u, 0xc000 }, /* -2.0 */
      { 0x00000000u, 0x0000 }, /* 0.0 */
      { 0x3f810000u, 0x3f81 }, /* 1 + 2^-8 */
   };
   static const struct {
      const struct half_dir *dir;
      const char *name;
      uint32_t value, want;
   } cross[] = {
      { &bf16_f16_dir, "bf16 to f16", 0x3f80, 0x3c00 }, /* 1.0 */
      { &bf16_f16_dir, "bf16 to f16", 0xbf80, 0xbc00 }, /* -1.0 */
      { &f16_bf16_dir, "f16 to bf16", 0x3c00, 0x3f80 }, /* 1.0 */
      { &f16_bf16_dir, "f16 to bf16", 0xbc00, 0xbf80 }, /* -1.0 */
   };
   static const struct {
      uint32_t value, want;
   } bf16_s32[] = {
      { 0x3f80, 1 }, /* 1.0 */
      { 0xc000, (uint32_t)-2 }, /* -2.0 */
   };
   struct half_count count = { 0 };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(f16_fwd); i++)
      check_half_cvt("f32 to f16", &f16_fwd_dir, f16_fwd[i].f32,
                     f16_fwd[i].h, &count);
   for (i = 0; i < ARRAY_SIZE(f16_rev); i++)
      check_half_cvt("f16 to f32", &f16_rev_dir, f16_rev[i].h,
                     f16_rev[i].f32, &count);
   for (i = 0; i < ARRAY_SIZE(bf16_fwd); i++)
      check_half_cvt("f32 to bf16", &bf16_fwd_dir, bf16_fwd[i].f32,
                     bf16_fwd[i].h, &count);
   for (i = 0; i < ARRAY_SIZE(bf16_rev); i++)
      check_half_cvt("bf16 to f32", &bf16_rev_dir, bf16_rev[i].h,
                     bf16_rev[i].f32, &count);
   for (i = 0; i < ARRAY_SIZE(cross); i++)
      check_half_cvt(cross[i].name, cross[i].dir, cross[i].value,
                     cross[i].want, &count);
   for (i = 0; i < ARRAY_SIZE(bf16_s32); i++)
      check_half_cvt("bf16 to s32", &bf16_s32_dir, bf16_s32[i].value,
                     bf16_s32[i].want, &count);

   /* A bf16 midpoint: the even significand wins, as .rn says. */
   check_half_cvt("bf16 midpoint", &bf16_fwd_dir, 0x3f818000u, 0x3f82, &count);

   check(count.bad == 0, "the half conversions round to nearest even, and back",
         "%u of %u cases are wrong", count.bad, count.n);
}

/* mul.rn.f16x2: the two halves multiply as two halves. */
static void
test_mul_f16x2(void)
{
   static const struct {
      uint32_t a, b, want;
   } cases[] = {
      { 0x40004000u, 0x3c003c00u, 0x40004000u }, /* 2*1, 2*1 */
      { 0x3c003800u, 0x40004000u, 0x40003c00u }, /* 1*2, 0.5*2 */
      { 0x00000000u, 0x40004000u, 0x00000000u }, /* 0*2, 0*2 */
      { 0xbc00bc00u, 0x40004000u, 0xc000c000u }, /* -1*2, -1*2 */
      { 0x3c663c66u, 0x3d333d33u, 0x3db83db8u }, /* rounds up, not down */
   };
   unsigned i, bad = 0, n = 0, shown = 0;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<4>;\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tmov.b32 %%r1, %#x;\n"
              "\tmov.b32 %%r2, %#x;\n"
              "\tmul.rn.f16x2 %%r3, %%r1, %%r2;\n"
              "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n",
              cases[i].a, cases[i].b);

      n++;
      if (!eval_case(body, "k", cases[i].want, &shown, "f16x2 %#x * %#x",
                     cases[i].a, cases[i].b))
         bad++;
      ralloc_free(ctx);
   }

   check(bad == 0, "mul.rn.f16x2 multiplies the two halves of its operands",
         "%u of %u cases are wrong", bad, n);

   /* The same multiply through registers declared .f16x2. */
   {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .f16x2 %%q<4>;\n"
              "\t.reg .b32 %%r<2>;\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tmov.b32 %%q1, 0x40004000;\n"
              "\tmov.b32 %%q2, 0x3c003c00;\n"
              "\tmul.rn.f16x2 %%q3, %%q1, %%q2;\n"
              "\tmov.b32 %%r1, %%q3;\n"
              "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n");

      n++;
      if (!eval_case(body, "k", 0x40004000u, &shown, "f16x2 registers"))
         bad++;
      ralloc_free(ctx);
   }

   check(bad == 0, "mul.rn.f16x2 takes registers declared .f16x2 too",
         "%u of %u cases are wrong", bad, n);
}

/* The half forms the builder refuses, and why. */
static void
test_half_refusals(void)
{
   static const struct {
      const char *body, *msg;
   } bad[] = {
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
        "\tcvt.rn.f16x2.f32 %r1, %r2;\n\tret;\n}\n",
        "the packed half conversion of cvt is not supported yet" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
        "\tmul.f16x2 %r1, %r2, %r3;\n\tret;\n}\n",
        "mul.rn.f16x2 needs the rounding mode .rn" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
        "\tadd.rn.f16x2 %r1, %r2, %r3;\n\tret;\n}\n",
        "only mul.rn.f16x2 is" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
        "\tmul.rn.bf16x2 %r1, %r2, %r3;\n\tret;\n}\n",
        "convert the bf16 halves to f32" },
      { ".visible .entry k()\n{\n\t.reg .b16 %bs<2>;\n\t.reg .b16 %bs2<2>;\n"
        "\tmul.rn.bf16 %bs1, %bs2, %bs2;\n\tret;\n}\n",
        "convert the operand with cvt to f32" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
        "\tmul.rn.ftz.f16x2 %r1, %r2, %r3;\n\tret;\n}\n",
        "the modifier ftz of the instruction mul is not supported" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t.reg .b16 %bs<2>;\n"
        "\tcvt.ftz.f32.f16 %r1, %bs1;\n\tret;\n}\n",
        "the modifier ftz of a conversion to or from f16 is not supported" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t.reg .b16 %bs<2>;\n"
        "\tcvt.rn.ftz.bf16.f32 %bs1, %r1;\n\tret;\n}\n",
        "the modifier ftz of a conversion to or from bf16 is not supported" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t.reg .b16 %bs<2>;\n"
        "\tcvt.rn.bf16.s32 %bs1, %r1;\n\tret;\n}\n",
        "cvt to bf16 from s32 is not supported by this compiler: it would "
        "round twice" },
      { ".visible .entry k()\n{\n\t.reg .b64 %q<4>;\n\t.reg .b16 %bs<2>;\n"
        "\tcvt.rn.bf16.f64 %bs1, %q1;\n\tret;\n}\n",
        "cvt to bf16 from f64 is not supported by this compiler" },
      { ".visible .entry k()\n{\n\t.reg .f16 %h<2>;\n\t.reg .f32 %f<3>;\n"
        "\tadd.rn.f32 %f1, %h1, %f2;\n\tret;\n}\n",
        "the register %h1 is a f16: the instruction add needs the type f32" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      char name[96];

      snprintf(name, sizeof(name), "half refusal %u", i);
      refused(name, bad[i].body, "k", bad[i].msg);
   }
}

void
run_half(void)
{
   test_half_cvt();
   test_mul_f16x2();
   test_half_refusals();
}
