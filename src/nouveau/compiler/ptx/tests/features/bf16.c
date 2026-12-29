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

/*
 * The cases: one row for each, "form input expected" in hexadecimal.  The form is f64, f32 or s32 (the type converted to bf16); the
 * rows of f64 are the traps of a double rounding.  A table of rows in one string is data: nothing repeats in the code.
 */
static const char bf16_cases[] =
   "f64 3ff0000000000000 3f80\n"
   "f64 c004000000000000 c020\n"
   "f64 3ff0100000001000 3f81\n"
   "f64 3ff00ffffffff000 3f80\n"
   "f64 3ff02ffffffff000 3f81\n"
   "f64 3ff0300000001000 3f82\n"
   "f64 bff02ffffffff000 bf81\n"
   "f64 7ff0000000000000 7f80\n"
   "f64 fff0000000000000 ff80\n"
   "f64 fff8000000000001 ffc0\n"
   "f64 7e37e43c8800759c 7f80\n"
   "f64 fe37e43c8800759c ff80\n"
   "f64 47efffffe0000000 7f80\n"
   "f64 37a0000000000000 0001\n"
   "f64 3790000000000000 0000\n"
   "f64 3780000000000000 0000\n"
   "f64 3810000000000000 0080\n"
   "f64 3808000000000000 0060\n"
   "f64 0000000000000000 0000\n"
   "f64 8000000000000000 8000\n"
   "f64 00000000000007e8 0000\n"
   "f64 3eaf2a7452e6b438 3579\n"
   "f64 3e4a6a3a6513270e 3253\n"
   "f64 403d23f0128b2f33 41e9\n"
   "f64 4065d9dc1818e811 432f\n"
   "f64 401e8e250ed90475 40f4\n"
   "f64 3e60999536f675cc 3305\n"
   "f64 3e56b0d56f03675a 32b6\n"
   "f64 4041738f3d9c1724 420c\n"
   "f64 4150f21d6cad4a26 4a88\n"
   "f64 41d1fb1790c192cf 4e90\n"
   "f64 3ff0100000000000 3f80\n"
   "f64 4009300000000000 404a\n"
   "f64 47efd00000000000 7f7e\n"
   "f64 37a8000000000000 0002\n"
   "f64 3810100000000000 0080\n"
   "f64 7ff8000000000001 7fc0\n"
   "f32 3f800000 3f80\n"
   "f32 c0200000 c020\n"
   "f32 7f61b1e6 7f62\n"
   "f32 7f7fc99e 7f80\n"
   "f32 000116c2 0001\n"
   "f32 3f808000 3f80\n"
   "f32 3f818000 3f82\n"
   "f32 3f820000 3f82\n"
   "f32 1f767c45 1f76\n"
   "f32 4164d839 4165\n"
   "f32 3d65c099 3d66\n"
   "f32 5b48fbbc 5b49\n"
   "f32 4b11ce37 4b12\n"
   "f32 30411fde 3041\n"
   "f32 71446bea 7144\n"
   "f32 576d4330 576d\n"
   "f32 3d69fe29 3d6a\n"
   "f32 266b8c9e 266c\n"
   "s32 00000000 0000\n"
   "s32 00000001 3f80\n"
   "s32 ffffffff bf80\n"
   "s32 0000007f 42fe\n"
   "s32 00000080 4300\n"
   "s32 000000ff 437f\n"
   "s32 00000101 4380\n"
   "s32 7fffffff 4f00\n"
   "s32 80000000 cf00\n"
   "s32 01000001 4b80\n"
   "s32 02000001 4c00\n"
   "s32 01800001 4bc0\n"
   "s32 fe7fffff cbc0\n"
   "s32 00ffffff 4b80\n"
   "s32 40ffffff 4e82\n"
   "s32 0b529b4a 4d35\n"
   "s32 1a9a80fd 4dd5\n"
   "s32 56645fa9 4ead\n"
   "s32 bbfd1d33 ce88\n"
   "s32 f9f248b0 ccc2\n"
   "s32 a68ecc45 ceb3\n"
   "s32 22863a7f 4e0a\n"
   "s32 05ef3430 4cbe\n";

/* The rows of one form: its input and the bf16 it gives. */
struct bf16_case {
   uint64_t in;
   uint16_t want;
};

/* The cases of a form (a copy of the rows read from the table), and how many. */
static unsigned
cases_of(const char *form, struct bf16_case *out, unsigned max)
{
   const char *line = bf16_cases;
   unsigned n = 0;

   while (*line && n < max) {
      char kind[8];
      unsigned long long in;
      unsigned want, used = 0;

      if (sscanf(line, "%7s %llx %x%n", kind, &in, &want, &used) == 3 && !strcmp(kind, form))
         out[n++] = (struct bf16_case){ in, (uint16_t)want };
      line = strchr(line, '\n');
      line = line ? line + 1 : "";
      (void)used;
   }
   return n;
}

#define MAX_CASES 64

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
   struct bf16_case cases[MAX_CASES];
   unsigned shown = 0, bad = 0, i, n = cases_of("f64", cases, MAX_CASES);

   for (i = 0; i < n; i++) {
      if (!bf16_case(".b64", "b64", cases[i].in, "cvt.rn.bf16.f64", cases[i].want, &shown))
         bad++;
   }
   check(bad == 0 && n > 0, "cvt.rn.bf16.f64 rounds once, to nearest even",
         "%u of %u cases are wrong", bad, n);
}

static void
test_bf16_from_f32_and_ints(void)
{
   struct bf16_case cases[MAX_CASES];
   unsigned shown = 0, bad = 0, i, n = cases_of("f32", cases, MAX_CASES);

   for (i = 0; i < n; i++) {
      if (!bf16_case(".b32", "b32", cases[i].in, "cvt.rn.bf16.f32", cases[i].want, &shown))
         bad++;
   }
   check(bad == 0 && n > 0, "cvt.rn.bf16.f32 rounds to nearest even",
         "%u of %u cases are wrong", bad, n);

   bad = 0;
   n = cases_of("s32", cases, MAX_CASES);
   for (i = 0; i < n; i++) {
      if (!bf16_case(".b32", "b32", cases[i].in, "cvt.rn.bf16.s32", cases[i].want, &shown))
         bad++;
   }
   check(bad == 0 && n > 0, "cvt.rn.bf16.s32 rounds once, to nearest even",
         "%u of %u cases are wrong", bad, n);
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
