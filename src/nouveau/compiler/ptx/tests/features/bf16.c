/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/bf16.c: the feature test of libnvptx: the conversions to and from
 * bf16 are built from the bits (NAK has no f2bf and no bf2f), and cvt to bf16
 * rounds once, to nearest even.  The expected values come from an exact
 * rational oracle (every bf16 is a rational: the nearest one, ties to even,
 * is found by comparing exact differences), not from the code under test.
 */

#include "features_test.h"

/* The input and the bf16 the ISA gives for it. */
struct bf16_case64 {
   uint64_t in;
   uint16_t want;
};

struct bf16_case32 {
   uint32_t in;
   uint16_t want;
};

/* The cases of f64 (the traps of a double rounding are among them). */
/* CPD-OFF -- the rows of a table of cases are data, not repeated code */
static const struct bf16_case64 f64_cases[] = {
   { 0x3ff0000000000000ull, 0x3f80 },
   { 0xc004000000000000ull, 0xc020 },
   { 0x3ff0100000001000ull, 0x3f81 },
   { 0x3ff00ffffffff000ull, 0x3f80 },
   { 0x3ff02ffffffff000ull, 0x3f81 },
   { 0x3ff0300000001000ull, 0x3f82 },
   { 0xbff02ffffffff000ull, 0xbf81 },
   { 0x7ff0000000000000ull, 0x7f80 },
   { 0xfff0000000000000ull, 0xff80 },
   { 0xfff8000000000001ull, 0xffc0 },
   { 0x7e37e43c8800759cull, 0x7f80 },
   { 0xfe37e43c8800759cull, 0xff80 },
   { 0x47efffffe0000000ull, 0x7f80 },
   { 0x37a0000000000000ull, 0x0001 },
   { 0x3790000000000000ull, 0x0000 },
   { 0x3780000000000000ull, 0x0000 },
   { 0x3810000000000000ull, 0x0080 },
   { 0x3808000000000000ull, 0x0060 },
   { 0x0000000000000000ull, 0x0000 },
   { 0x8000000000000000ull, 0x8000 },
   { 0x00000000000007e8ull, 0x0000 },
   { 0x3eaf2a7452e6b438ull, 0x3579 },
   { 0x3e4a6a3a6513270eull, 0x3253 },
   { 0x403d23f0128b2f33ull, 0x41e9 },
   { 0x4065d9dc1818e811ull, 0x432f },
   { 0x401e8e250ed90475ull, 0x40f4 },
   { 0x3e60999536f675ccull, 0x3305 },
   { 0x3e56b0d56f03675aull, 0x32b6 },
   { 0x4041738f3d9c1724ull, 0x420c },
   { 0x4150f21d6cad4a26ull, 0x4a88 },
   { 0x41d1fb1790c192cfull, 0x4e90 },
   { 0x3ff0100000000000ull, 0x3f80 },
   { 0x4009300000000000ull, 0x404a },
   { 0x47efd00000000000ull, 0x7f7e },
   { 0x37a8000000000000ull, 0x0002 },
   { 0x3810100000000000ull, 0x0080 },
   { 0x7ff8000000000001ull, 0x7fc0 }, /* NaN */
};
/* CPD-ON */

/* CPD-OFF -- the rows of a table of cases are data, not repeated code */
static const struct bf16_case32 f32_cases[] = {
   { 0x3f800000u, 0x3f80 },
   { 0xc0200000u, 0xc020 },
   { 0x7f61b1e6u, 0x7f62 },
   { 0x7f7fc99eu, 0x7f80 },
   { 0x000116c2u, 0x0001 },
   { 0x3f808000u, 0x3f80 },
   { 0x3f818000u, 0x3f82 },
   { 0x3f820000u, 0x3f82 },
   { 0x1f767c45u, 0x1f76 },
   { 0x4164d839u, 0x4165 },
   { 0x3d65c099u, 0x3d66 },
   { 0x5b48fbbcu, 0x5b49 },
   { 0x4b11ce37u, 0x4b12 },
   { 0x30411fdeu, 0x3041 },
   { 0x71446beau, 0x7144 },
   { 0x576d4330u, 0x576d },
   { 0x3d69fe29u, 0x3d6a },
   { 0x266b8c9eu, 0x266c },
};
/* CPD-ON */

/* CPD-OFF -- the rows of a table of cases are data, not repeated code */
static const struct bf16_case32 s32_cases[] = {
   { 0x00000000u, 0x0000 },
   { 0x00000001u, 0x3f80 },
   { 0xffffffffu, 0xbf80 },
   { 0x0000007fu, 0x42fe },
   { 0x00000080u, 0x4300 },
   { 0x000000ffu, 0x437f },
   { 0x00000101u, 0x4380 },
   { 0x7fffffffu, 0x4f00 },
   { 0x80000000u, 0xcf00 },
   { 0x01000001u, 0x4b80 },
   { 0x02000001u, 0x4c00 },
   { 0x01800001u, 0x4bc0 },
   { 0xfe7fffffu, 0xcbc0 },
   { 0x00ffffffu, 0x4b80 },
   { 0x40ffffffu, 0x4e82 },
   { 0x0b529b4au, 0x4d35 },
   { 0x1a9a80fdu, 0x4dd5 },
   { 0x56645fa9u, 0x4ead },
   { 0xbbfd1d33u, 0xce88 },
   { 0xf9f248b0u, 0xccc2 },
   { 0xa68ecc45u, 0xceb3 },
   { 0x22863a7fu, 0x4e0a },
   { 0x05ef3430u, 0x4cbe },
};
/* CPD-ON */

/* One conversion: the declaration and the move of the source, the form. */
static bool
bf16_case(const char *decl, const char *mov, uint64_t in, const char *form,
          uint16_t want, unsigned *shown)
{
   void *ctx = ralloc_context(NULL);
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg %s %%s<2>;\n\t.reg .b16 %%h<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n"
           "\tmov.%s %%s1, %#llx;\n"
           "\t%s %%h1, %%s1;\n"
           "\tst.global.b16 [%%rd1], %%h1;\n\tret;\n}\n",
      decl, mov, (unsigned long long)in, form);
   bool ok = eval_case(body, "k", want, shown, "%s %#llx", form,
                       (unsigned long long)in);

   ralloc_free(ctx);
   return ok;
}

static void
test_bf16_from_f64(void)
{
   unsigned shown = 0, bad = 0, i;

   for (i = 0; i < ARRAY_SIZE(f64_cases); i++) {
      if (!bf16_case(".b64", "b64", f64_cases[i].in, "cvt.rn.bf16.f64",
                     f64_cases[i].want, &shown))
         bad++;
   }
   check(bad == 0, "cvt.rn.bf16.f64 rounds once, to nearest even",
         "%u of %zu cases are wrong", bad, ARRAY_SIZE(f64_cases));
}

static void
test_bf16_from_f32_and_ints(void)
{
   unsigned shown = 0, bad = 0, i;

   for (i = 0; i < ARRAY_SIZE(f32_cases); i++) {
      if (!bf16_case(".b32", "b32", f32_cases[i].in, "cvt.rn.bf16.f32",
                     f32_cases[i].want, &shown))
         bad++;
   }
   check(bad == 0, "cvt.rn.bf16.f32 rounds to nearest even",
         "%u of %zu cases are wrong", bad, ARRAY_SIZE(f32_cases));

   bad = 0;
   for (i = 0; i < ARRAY_SIZE(s32_cases); i++) {
      if (!bf16_case(".b32", "b32", s32_cases[i].in, "cvt.rn.bf16.s32",
                     s32_cases[i].want, &shown))
         bad++;
   }
   check(bad == 0, "cvt.rn.bf16.s32 rounds once, to nearest even",
         "%u of %zu cases are wrong", bad, ARRAY_SIZE(s32_cases));
}

/* cvt.f32.bf16: the bits of the bf16 are the high half of the f32. */
static void
test_bf16_to_f32(void)
{
   static const uint16_t values[] = { 0x3f80, 0xc020, 0x7f80, 0x0001, 0x0000 };
   unsigned shown = 0, bad = 0, i;

   for (i = 0; i < ARRAY_SIZE(values); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .b16 %%h<2>;\n"
              "\t.reg .b32 %%r<2>;\n\tld.param.u64 %%rd1, [p];\n"
              "\tmov.b16 %%h1, %#x;\n\tcvt.f32.bf16 %%r1, %%h1;\n"
              "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", values[i]);

      if (!eval_case(body, "k", (uint32_t)values[i] << 16, &shown,
                     "cvt.f32.bf16 %#x", values[i]))
         bad++;
      ralloc_free(ctx);
   }
   check(bad == 0, "cvt.f32.bf16 is the shift of the bits",
         "%u of %zu cases are wrong", bad, ARRAY_SIZE(values));
}

/* No kernel with a bf16 conversion keeps an f2bf or a bf2f: NAK has none. */
static void
test_bf16_no_conversion_op(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s = accepted(
      ctx, "cvt.rn.bf16.f64 lowers",
      ".visible .entry k(.param .u64 p)\n{\n"
      "\t.reg .b64 %rd<3>;\n\t.reg .b16 %h<2>;\n"
      "\tld.param.u64 %rd1, [p];\n\tld.global.b64 %rd2, [%rd1];\n"
      "\tcvt.rn.bf16.f64 %h1, %rd2;\n"
      "\tst.global.b16 [%rd1], %h1;\n\tret;\n}\n", "k");
   bool found = false;

   if (s) {
      nir_foreach_function_impl(impl, s) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type == nir_instr_type_alu) {
                  nir_op op = nir_instr_as_alu(instr)->op;

                  found |= op == nir_op_f2bf || op == nir_op_bf2f;
               }
            }
         }
      }
   }
   check(s && !found, "a bf16 conversion makes no f2bf and no bf2f (NAK has "
         "neither)", "");
   ralloc_free(ctx);
}

static void
test_bf16_refusals(void)
{
   refused("a 64-bit integer to bf16 is refused",
           ".visible .entry k()\n{\n\t.reg .b64 %q<2>;\n\t.reg .b16 %h<2>;\n"
           "\tcvt.rn.bf16.s64 %h1, %q1;\n\tret;\n}\n", "k",
           "a conversion of a 64-bit integer to bf16 is not supported");
}

void
run_bf16(void)
{
   test_bf16_refusals();
   test_bf16_from_f64();
   test_bf16_from_f32_and_ints();
   test_bf16_to_f32();
   test_bf16_no_conversion_op();
}
