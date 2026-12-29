/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/paramwidth.c: the feature test of libnvptx: a .param object of a call that is stored whole and then read
 * with another width or at another offset (middle/paramscalar.c).  The program is valid PTX and its value is the bytes of
 * the object: the low half of the stored word at offset 0, the high half at offset 2.  The scalar objects of a call stay
 * variables (no scratch), and an object whose accesses differ is memory for every access of it, in the function that
 * declares it and in the function it is passed to.
 */

#include "features_test.h"

#define WORD 0x11223344u
#define LOW_HALF 0x3344u
#define HIGH_HALF 0x1122u

static const char whole_prefix[] =
   ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<4>;\n\t.reg .b16 %h<2>;\n"
   "\tld.param.u64 %rd1, [p];\n\tmov.b32 %r1, 0x11223344;\n";
static const char whole_suffix[] = "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n";

static void
test_param_widths(void)
{
   static const struct {
      const char *name;
      const char *access;
      uint32_t want;
      bool scalar;
   } rows[] = {
      { "a whole word is a variable", "st.param.b32 [q], %r1;\n\tld.param.b32 %r2, [q];", WORD, true },
      { "the low half of the stored word", "st.param.b32 [q], %r1;\n\tld.param.b16 %h1, [q];\n\tcvt.u32.u16 %r2, %h1;", LOW_HALF, false },
      { "the high half of the stored word", "st.param.b32 [q], %r1;\n\tld.param.b16 %h1, [q+2];\n\tcvt.u32.u16 %r2, %h1;", HIGH_HALF, false },
      { "two halves stored, the word read", "cvt.u16.u32 %h1, %r1;\n\tst.param.b16 [q], %h1;\n\tmov.b32 %r3, 0x1122;\n"
        "\tcvt.u16.u32 %h1, %r3;\n\tst.param.b16 [q+2], %h1;\n\tld.param.b32 %r2, [q];", WORD, false },
   };
   unsigned shown = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(ctx, "%s\t{\n\t.param .b32 q;\n\t%s\n\t}\n%s", whole_prefix, rows[i].access, whole_suffix);
      nir_shader *s;

      check(eval_case(body, "k", rows[i].want, &shown, "%s", rows[i].name), "an object that is stored and read back gives the bytes stored",
            "%s", rows[i].name);
      s = accepted(ctx, rows[i].name, body, "k");
      check(s && (count_intr(s, nir_intrinsic_store_scratch) == 0) == rows[i].scalar,
            "an object accessed whole is a variable and any other is memory", "%s", rows[i].name);
      ralloc_free(ctx);
   }
}

/* The callee reads or writes its formal with another width than the caller's object: the object is memory in both. */
static void
test_param_widths_through_calls(void)
{
   static const struct {
      const char *name;
      const char *func;
      const char *caller;
      uint32_t want;
   } rows[] = {
      { "the callee reads the low half of the argument",
        ".func (.param .b32 rv) f(.param .b32 a)\n{\n\t.reg .b32 %r<3>;\n\t.reg .b16 %h<2>;\n\tld.param.b16 %h1, [a];\n"
        "\tcvt.u32.u16 %r1, %h1;\n\tst.param.b32 [rv], %r1;\n\tret;\n}\n",
        "\t{\n\t.param .b32 q;\n\t.param .b32 r;\n\tst.param.b32 [q], %r1;\n\tcall.uni (r), f, (q);\n\tld.param.b32 %r2, [r];\n\t}\n",
        LOW_HALF },
      { "the callee reads the high half of the argument",
        ".func (.param .b32 rv) f(.param .b32 a)\n{\n\t.reg .b32 %r<3>;\n\t.reg .b16 %h<2>;\n\tld.param.b16 %h1, [a+2];\n"
        "\tcvt.u32.u16 %r1, %h1;\n\tst.param.b32 [rv], %r1;\n\tret;\n}\n",
        "\t{\n\t.param .b32 q;\n\t.param .b32 r;\n\tst.param.b32 [q], %r1;\n\tcall.uni (r), f, (q);\n\tld.param.b32 %r2, [r];\n\t}\n",
        HIGH_HALF },
      { "the caller reads the low half of the result",
        ".func (.param .b32 rv) f(.param .b32 a)\n{\n\t.reg .b32 %r<3>;\n\tld.param.b32 %r1, [a];\n"
        "\tst.param.b32 [rv], %r1;\n\tret;\n}\n",
        "\t{\n\t.param .b32 q;\n\t.param .b32 r;\n\tst.param.b32 [q], %r1;\n\tcall.uni (r), f, (q);\n"
        "\tld.param.b16 %h1, [r];\n\tcvt.u32.u16 %r2, %h1;\n\t}\n",
        LOW_HALF },
   };
   unsigned shown = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(ctx, "%s%s%s%s", rows[i].func, whole_prefix, rows[i].caller, whole_suffix);

      check(eval_case(body, "k", rows[i].want, &shown, "%s", rows[i].name), "an object passed to a call with another width gives the bytes stored",
            "%s", rows[i].name);
      ralloc_free(ctx);
   }
}

/* Two blocks that name their object alike: the one that is accessed whole is a variable, the other is memory. */
static void
test_param_sibling_scopes(void)
{
   void *ctx = ralloc_context(NULL);
   char *body = ralloc_asprintf(ctx, "%s\t{\n\t.param .b32 q;\n\tst.param.b32 [q], %%r1;\n\tld.param.b16 %%h1, [q];\n\t}\n"
                                "\tcvt.u32.u16 %%r3, %%h1;\n\t{\n\t.param .b32 q;\n\tst.param.b32 [q], %%r3;\n\tld.param.b32 %%r2, [q];\n\t}\n%s",
                                whole_prefix, whole_suffix);
   unsigned shown = 0;
   nir_shader *s;

   check(eval_case(body, "k", LOW_HALF, &shown, "the second block is whole and the first is not"),
         "two blocks that name their object alike give the bytes stored", "");
   s = accepted(ctx, "two blocks with an object of one name", body, "k");
   check(s && count_intr(s, nir_intrinsic_store_scratch) == 1, "the object of the second block stays a variable",
         "%u stores to the scratch", s ? count_intr(s, nir_intrinsic_store_scratch) : 0);
   ralloc_free(ctx);
}

/* An access of the scratch at the largest offset: the model says it cannot compute it, and reads nothing outside its bytes. */
static void
test_scratch_model_bounds(void)
{
   void *ctx = ralloc_context(NULL);
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL, "scratch bounds");
   nir_def *at_end = nir_imm_int64(&b, UINT64_MAX);
   struct ev e = { 0 };

   nir_store_scratch(&b, nir_imm_intN_t(&b, 1, 8), at_end, .align_mul = 1, .write_mask = 1);
   nir_def *loaded = nir_load_scratch(&b, 1, 8, at_end, .align_mul = 1);
   nir_intrinsic_instr *load = nir_instr_as_intrinsic(nir_def_instr(loaded));

   e.shader = b.shader;
   ev_scratch_load(&e, load);
   check(e.bad, "a scratch access at the largest offset is not computed", "");
   ralloc_free(ctx);
   ralloc_free(b.shader);
}

/* An access wider than 64 bits (a vector of four words) is not computed either: the model keeps scalars of at most 64 bits. */
static void
test_scratch_model_wide(void)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL, "scratch wide");
   nir_def *at_zero = nir_imm_int(&b, 0);
   struct ev e = { 0 };

   nir_store_scratch(&b, nir_imm_ivec4(&b, 1, 2, 3, 4), at_zero, .align_mul = 4, .write_mask = 0xf);
   nir_def *loaded = nir_load_scratch(&b, 4, 32, at_zero, .align_mul = 4);

   e.shader = b.shader;
   ev_scratch_load(&e, nir_instr_as_intrinsic(nir_def_instr(loaded)));
   check(e.bad, "a scratch access of 128 bits is not computed", "");
   ralloc_free(b.shader);
}

void
run_paramwidth(void)
{
   test_param_widths();
   test_param_widths_through_calls();
   test_param_sibling_scopes();
   test_scratch_model_bounds();
   test_scratch_model_wide();
}
