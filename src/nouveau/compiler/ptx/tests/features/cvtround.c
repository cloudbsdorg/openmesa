/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cvtround.c: the feature test of libnvptx: cvt to and from bf16 with
 * every rounding of the ISA, the rounding to an integer (rni, rzi, rmi, rpi)
 * of a float and the instructions NAK has no form for.
 *
 * The reference of f32 to bf16 is the one the ISA words: the bits that the
 * conversion drops decide whether the magnitude stays or grows by one unit.
 */

#include "features_test.h"

/* The direction of a conversion: the registers and the form it writes. */
struct cvt_dir {
   unsigned src_bits, dst_bits; /* the width of each register, as .bN */
   const char *form;
};

static const struct cvt_dir f32_to_bf16 = { 32, 16, "cvt.%s.bf16.f32" };
static const struct cvt_dir f32_to_bf16_relu = { 32, 16, "cvt.%s.relu.bf16.f32" };
static const struct cvt_dir f32_to_bf16_sat = { 32, 16, "cvt.%s.satfinite.bf16.f32" };
static const struct cvt_dir f16_to_bf16 = { 16, 16, "cvt.%s.bf16.f16" };
static const struct cvt_dir bf16_to_f16 = { 16, 16, "cvt.%s.f16.bf16" };
static const struct cvt_dir bf16_to_s32 = { 16, 32, "cvt.%s.s32.bf16" };
static const struct cvt_dir f32_to_s32 = { 32, 32, "cvt.%s.s32.f32" };
static const struct cvt_dir f32_to_f32 = { 32, 32, "cvt.%s.f32.f32" };
static const struct cvt_dir f64_to_f64 = { 64, 64, "cvt.%s.f64.f64" };
static const struct cvt_dir u32_to_u16_wide = { 32, 32, "cvt.u16.u32%s" };
static const struct cvt_dir s32_to_s16_wide = { 32, 32, "cvt.s16.s32%s" };
static const struct cvt_dir f32_to_f16_wide = { 32, 32, "cvt.%s.f16.f32" };
static const struct cvt_dir s16_to_bf16 = { 16, 16, "cvt.%s.bf16.s16" };

/* The kernel of one conversion: the value in, the form, the value out. */
static char *
cvt_kernel(void *ctx, const struct cvt_dir *dir, const char *mode,
           uint64_t value)
{
   char form[64];

   snprintf(form, sizeof(form), dir->form, mode);
   return ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b%u %%s<2>;\n\t.reg .b%u %%d<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b%u %%s1, %#llx;\n"
           "\t%s %%d1, %%s1;\n\tst.global.b%u [%%rd1], %%d1;\n\tret;\n}\n",
      dir->src_bits, dir->dst_bits, dir->src_bits,
      (unsigned long long)value, form, dir->dst_bits);
}

/* One case: the conversion of a value gives the bits of the result. */
struct cvt_case {
   const struct cvt_dir *dir;
   const char *mode;
   uint64_t value, want;
};

static void
run_cases(const char *what, const struct cvt_case *cases, unsigned n)
{
   unsigned shown = 0, bad = 0, i;

   for (i = 0; i < n; i++) {
      void *ctx = ralloc_context(NULL);
      char *body = cvt_kernel(ctx, cases[i].dir, cases[i].mode, cases[i].value);

      if (!eval_case64(body, "k", cases[i].want, &shown, "%s %s of %#llx",
                       what, cases[i].mode,
                       (unsigned long long)cases[i].value))
         bad++;
      ralloc_free(ctx);
   }

   check(bad == 0, what, "%u of %u cases are wrong", bad, n);
}

/* The bf16 the ISA gives for the bits of an f32 and a rounding. */
static uint32_t
bf16_reference(uint32_t x, const char *mode)
{
   bool neg = x >> 31;
   uint32_t kept = x >> 16, dropped = x & 0xffff;
   bool up;

   if ((x & 0x7fffffff) > 0x7f800000)
      return 0x7fff; /* NaN: the canonical NaN */

   if (!strcmp(mode, "rn"))
      up = dropped > 0x8000 || (dropped == 0x8000 && (kept & 1));
   else if (!strcmp(mode, "rz"))
      up = false;
   else if (!strcmp(mode, "rm"))
      up = dropped && neg;
   else
      up = dropped && !neg; /* rp */

   return (kept + up) & 0xffff;
}

static void
test_f32_to_bf16(void)
{
   static const uint32_t inputs[] = {
      0x3f800000, /* 1.0 */
      0x3f808000, /* a tie, the even side is down */
      0x3f818000, /* a tie, the even side is up */
      0x3f808001, /* above a tie */
      0x3f807fff, /* below a tie */
      0xbf808000, 0xbf818000, 0xbf808001, 0xbf807fff, /* the same, negative */
      0x7f7fffff, /* the largest f32: rn overflows to infinity */
      0xff7fffff, 0x7f800000, 0xff800000, /* and infinities */
      0x7fc00000, 0x7f800001, /* NaN, quiet and signaling */
      0x00000001, 0x80000001, /* the smallest denormals */
      0x00000000, 0x80000000,
   };
   static const char *const modes[] = { "rn", "rz", "rm", "rp" };
   struct cvt_case cases[ARRAY_SIZE(inputs) * ARRAY_SIZE(modes)];
   unsigned i, m, n = 0;

   for (m = 0; m < ARRAY_SIZE(modes); m++) {
      for (i = 0; i < ARRAY_SIZE(inputs); i++) {
         cases[n++] = (struct cvt_case){
            &f32_to_bf16, modes[m], inputs[i],
            bf16_reference(inputs[i], modes[m]),
         };
      }
   }

   run_cases("f32 to bf16 rounds as rn, rz, rm and rp say", cases, n);
}

static void
test_table(void)
{
   static const struct cvt_case cases[] = {
      { &f32_to_bf16_relu, "rn", 0xbf800000, 0x0000 }, /* -1.0 to 0 */
      { &f32_to_bf16_relu, "rn", 0x3f800000, 0x3f80 }, /* 1.0 stays */
      { &f32_to_bf16_relu, "rn", 0x7fc00000, 0x7fff }, /* NaN stays NaN */
      { &f32_to_bf16_sat, "rn", 0x7f800000, 0x7f7f }, /* inf to the largest */
      { &f32_to_bf16_sat, "rn", 0xff800000, 0xff7f },
      { &f32_to_bf16_sat, "rn", 0x7f7fffff, 0x7f7f }, /* overflow clamps */
      { &f32_to_bf16_sat, "rn", 0x3f800000, 0x3f80 },
      { &f32_to_bf16_sat, "rn", 0x7fc00000, 0x7fff }, /* NaN stays NaN */
      { &f16_to_bf16, "rn", 0x3c00, 0x3f80 },   /* 1.0 */
      { &f16_to_bf16, "rn", 0x3c01, 0x3f80 },   /* 1 + 2^-10 rounds to 1 */
      { &f16_to_bf16, "rp", 0x3c01, 0x3f81 },   /* and up with rp */
      { &f16_to_bf16, "rn", 0x7e00, 0x7fff },   /* NaN */
      { &bf16_to_f16, "rn", 0x3f80, 0x3c00 },
      { &bf16_to_f16, "rn", 0xbf80, 0xbc00 },
      { &bf16_to_f16, "rz", 0x3f81, 0x3c08 },   /* exact: 1 + 2^-7 */
      /* a result register wider than the type takes the extended value */
      { &u32_to_u16_wide, "", 0x12345, 0x2345 },
      { &s32_to_s16_wide, "", 0x1fffe, 0xfffffffe },
      { &f32_to_f16_wide, "rn", 0xbf800000, 0xbc00 }, /* a float keeps its bits */
      { &s16_to_bf16, "rn", 3, 0x4040 },        /* 3.0 */
      { &s16_to_bf16, "rn", 0xfffd, 0xc040 },   /* -3.0 */
      { &s16_to_bf16, "rz", 0x0101, 0x4380 },   /* 257 rounds down to 256 */
      { &s16_to_bf16, "rp", 0x0101, 0x4381 },   /* and up with rp */
      /* bf16 1.5 and -1.5 to an integer */
      { &bf16_to_s32, "rni", 0x3fc0, 2 },
      { &bf16_to_s32, "rzi", 0x3fc0, 1 },
      { &bf16_to_s32, "rmi", 0x3fc0, 1 },
      { &bf16_to_s32, "rpi", 0x3fc0, 2 },
      { &bf16_to_s32, "rni", 0xbfc0, 0xfffffffe },
      { &bf16_to_s32, "rmi", 0xbfc0, 0xfffffffe },
      { &bf16_to_s32, "rpi", 0xbfc0, 0xffffffff },
      /* f32 2.5 and -2.5 to an integer: a tie goes to the even integer */
      { &f32_to_s32, "rni", 0x40200000, 2 },
      { &f32_to_s32, "rzi", 0x40200000, 2 },
      { &f32_to_s32, "rmi", 0x40200000, 2 },
      { &f32_to_s32, "rpi", 0x40200000, 3 },
      { &f32_to_s32, "rni", 0xc0200000, 0xfffffffe },
      { &f32_to_s32, "rzi", 0xc0200000, 0xfffffffe },
      { &f32_to_s32, "rmi", 0xc0200000, 0xfffffffd },
      { &f32_to_s32, "rpi", 0xc0200000, 0xfffffffe },
      { &f32_to_s32, "rni", 0x3f000000, 0 },     /* 0.5 ties to 0 */
      { &f32_to_s32, "rni", 0x3fc00000, 2 },     /* 1.5 ties to 2 */
      /* a float to the same float rounded to an integral value */
      { &f32_to_f32, "rzi", 0x402ccccd, 0x40000000 },  /* 2.7 to 2.0 */
      { &f32_to_f32, "rni", 0x40200000, 0x40000000 },  /* 2.5 to 2.0 */
      { &f32_to_f32, "rni", 0x40600000, 0x40800000 },  /* 3.5 to 4.0 */
      { &f32_to_f32, "rmi", 0xc0200000, 0xc0400000 },  /* -2.5 to -3.0 */
      { &f32_to_f32, "rpi", 0x400ccccd, 0x40400000 },  /* 2.2 to 3.0 */
      { &f64_to_f64, "rzi", 0x4005999999999999ull, 0x4000000000000000ull },
      { &f64_to_f64, "rpi", 0x4001999999999999ull, 0x4008000000000000ull },
   };

   run_cases("cvt: bf16 flags and types, and the rounding to an integer",
             cases, ARRAY_SIZE(cases));
}

/* Does the NIR of a kernel hold an operation NAK has no instruction for? */
static bool
has_op(nir_shader *s, nir_op op)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               return true;
         }
      }
   }
   return false;
}

static void
test_no_nak_gaps(void)
{
   static const struct {
      const struct cvt_dir *dir;
      const char *mode;
   } dirs[] = {
      { &f32_to_bf16, "rn" }, { &f16_to_bf16, "rn" }, { &bf16_to_f16, "rn" },
      { &bf16_to_s32, "rni" }, { &s16_to_bf16, "rn" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(dirs); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = cvt_kernel(ctx, dirs[i].dir, dirs[i].mode, 0x3f80);
      nir_shader *s = accepted(ctx, "a bf16 conversion builds", body, "k");

      check(s && !has_op(s, nir_op_f2bf) && !has_op(s, nir_op_bf2f),
            "a bf16 conversion has no f2bf or bf2f, which NAK cannot compile",
            "form %s", dirs[i].dir->form);
      ralloc_free(ctx);
   }

   /* The backward direction of the bf16 reads: bf16 to f32 is a shift. */
   {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
              "\t.reg .b16 %%h<2>;\n\t.reg .b32 %%r<2>;\n"
              "\tld.param.u64 %%rd1, [p];\n\tmov.b16 %%h1, 0x3f80;\n"
              "\tcvt.f32.bf16 %%r1, %%h1;\n\tst.global.b32 [%%rd1], %%r1;\n"
              "\tret;\n}\n");
      nir_shader *s = accepted(ctx, "cvt.f32.bf16 builds", body, "k");

      check(s && !has_op(s, nir_op_bf2f),
            "cvt.f32.bf16 has no bf2f, which NAK cannot compile", "");
      ralloc_free(ctx);
   }
}

static void
test_refused(void)
{
   static const struct ptx_refusal cases[] = {
      { "a modifier that is no type, rounding or flag is refused",
        "cvt.rn.tf32.f32 %r1, %f1;", "modifier tf32" },
      { "bf16 from f64 is refused: it would round twice",
        "cvt.rn.bf16.f64 %r1, %q1;", "bf16 from a 64-bit float" },
      { "bf16 from a 32-bit integer is refused: it would round twice",
        "cvt.rn.bf16.s32 %r1, %r2;", "bf16 from a 32-bit integer" },
   };

   static const struct ptx_refusal half_cases[] = {
      { "f16 from bf16 with a downward rounding is refused",
        "cvt.rm.f16.bf16 %h1, %h2;", "rounding rm" },
      { "bf16 rounded to an integral bf16 is refused",
        "cvt.rni.bf16.bf16 %h1, %h2;", "rounding rni" },
      { "bf16 rounded to an integral f32 is refused",
        "cvt.rzi.f32.bf16 %h1, %h2;", "rounding rzi" },
      { "round half away from zero is refused, not truncated",
        "cvt.rna.s32.f32 %h1, %h2;", "modifier rna" },
      { "flush to zero is refused, not ignored",
        "cvt.ftz.f32.f16 %h1, %h2;", "modifier ftz" },
   };
   unsigned i;

   refused_named(cases, ARRAY_SIZE(cases));
   for (i = 0; i < ARRAY_SIZE(half_cases); i++) {
      char *body = ralloc_asprintf(
         NULL, ".visible .entry k()\n{\n\t.reg .b16 %%h<3>;\n\t%s\n\tret;\n}\n",
         half_cases[i].insn);

      refused(half_cases[i].name, body, "k", half_cases[i].msg);
      ralloc_free(body);
   }
}

void
run_cvtround(void)
{
   test_f32_to_bf16();
   test_table();
   test_no_nak_gaps();
   test_refused();
}
