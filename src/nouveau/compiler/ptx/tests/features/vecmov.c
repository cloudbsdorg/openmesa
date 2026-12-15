/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/vecmov.c: the feature test of libnvptx: mov between a register and
 * a vector of registers.
 *
 * "mov.b64 {%r1, %r2}, %rd1" splits a 64-bit register into two 32-bit ones,
 * the first element holding the low bits; "mov.b64 %rd1, {%r1, %r2}" packs
 * them back.  The same holds for a 32-bit register and two 16-bit ones, and
 * for a 64-bit register and four 16-bit ones.
 */

#include "features_test.h"

/* The kernel: the lines, then the store of the register the case reads. */
static char *
vec_kernel(void *ctx, const char *lines, const char *store)
{
   return ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<4>;\n"
           "\t.reg .b32 %%r<6>;\n\t.reg .b16 %%h<6>;\n"
           "\tld.param.u64 %%rd1, [p];\n%s%s\tret;\n}\n", lines, store);
}

/* One case: the lines, the store of the value to read, and its value. */
struct vec_case {
   const char *name, *lines, *store;
   uint64_t want;
   bool wide; /* compare all 64 bits of the stored value */
};

/* Run the cases: a 32-bit value is compared, or all 64 bits when wide. */
static void
run_vec_cases(const struct vec_case *cases, unsigned n)
{
   unsigned shown = 0, i;

   for (i = 0; i < n; i++) {
      void *ctx = ralloc_context(NULL);
      char *body = vec_kernel(ctx, cases[i].lines, cases[i].store);
      bool ok = cases[i].wide ? eval_case64(body, "k", cases[i].want, &shown, "%s",
                                   cases[i].name)
                     : eval_case(body, "k", cases[i].want, &shown, "%s",
                                 cases[i].name);

      check(ok, cases[i].name, "");
      ralloc_free(ctx);
   }
}

static void
test_unpack(void)
{
   static const struct vec_case cases[] = {
      { "the first element of a 64-bit split is the low half",
        "\tmov.b64 %rd2, 0x1122334455667788;\n\tmov.b64 {%r1, %r2}, %rd2;\n",
        "\tst.global.u32 [%rd1], %r1;\n", 0x55667788 },
      { "the second element of a 64-bit split is the high half",
        "\tmov.b64 %rd2, 0x1122334455667788;\n\tmov.b64 {%r1, %r2}, %rd2;\n",
        "\tst.global.u32 [%rd1], %r2;\n", 0x11223344 },
      { "a 32-bit register splits into two 16-bit ones",
        "\tmov.b32 %r1, 0xaabbccdd;\n\tmov.b32 {%h1, %h2}, %r1;\n",
        "\tcvt.u32.u16 %r2, %h2;\n\tst.global.u32 [%rd1], %r2;\n", 0xaabb },
      { "a 64-bit register splits into four 16-bit ones",
        "\tmov.b64 %rd2, 0x1122334455667788;\n"
        "\tmov.b64 {%h1, %h2, %h3, %h4}, %rd2;\n",
        "\tcvt.u32.u16 %r2, %h3;\n\tst.global.u32 [%rd1], %r2;\n", 0x3344 },
      { "the first of two 16-bit elements is the low half",
        "\tmov.b32 %r1, 0xaabbccdd;\n\tmov.b32 {%h1, %h2}, %r1;\n",
        "\tcvt.u32.u16 %r2, %h1;\n\tst.global.u32 [%rd1], %r2;\n", 0xccdd },
      { "the first of four 16-bit elements is the lowest quarter",
        "\tmov.b64 %rd2, 0x1122334455667788;\n"
        "\tmov.b64 {%h1, %h2, %h3, %h4}, %rd2;\n",
        "\tcvt.u32.u16 %r2, %h1;\n\tst.global.u32 [%rd1], %r2;\n", 0x7788 },
      { "the second of four 16-bit elements is the second quarter",
        "\tmov.b64 %rd2, 0x1122334455667788;\n"
        "\tmov.b64 {%h1, %h2, %h3, %h4}, %rd2;\n",
        "\tcvt.u32.u16 %r2, %h2;\n\tst.global.u32 [%rd1], %r2;\n", 0x5566 },
      { "the last of four 16-bit elements is the top quarter",
        "\tmov.b64 %rd2, 0x1122334455667788;\n"
        "\tmov.b64 {%h1, %h2, %h3, %h4}, %rd2;\n",
        "\tcvt.u32.u16 %r2, %h4;\n\tst.global.u32 [%rd1], %r2;\n", 0x1122 },
      { "an element that is a sink is skipped",
        "\tmov.b64 %rd2, 0x1122334455667788;\n\tmov.b64 {_, %r2}, %rd2;\n",
        "\tst.global.u32 [%rd1], %r2;\n", 0x11223344 },
   };
   run_vec_cases(cases, ARRAY_SIZE(cases));
}

static void
test_pack(void)
{
   static const struct vec_case cases[] = {
      { "two 32-bit registers pack into a 64-bit one, the first in the low half",
        "\tmov.b32 %r1, 0x55667788;\n\tmov.b32 %r2, 0x11223344;\n"
        "\tmov.b64 %rd2, {%r1, %r2};\n",
        "\tst.global.u64 [%rd1], %rd2;\n", 0x1122334455667788ull, true },
      { "four 16-bit registers pack into a 64-bit one",
        "\tmov.b16 %h1, 0x7788;\n\tmov.b16 %h2, 0x5566;\n"
        "\tmov.b16 %h3, 0x3344;\n\tmov.b16 %h4, 0x1122;\n"
        "\tmov.b64 %rd2, {%h1, %h2, %h3, %h4};\n",
        "\tst.global.u64 [%rd1], %rd2;\n", 0x1122334455667788ull, true },
      { "two 16-bit registers pack into a 32-bit one",
        "\tmov.b16 %h1, 0xccdd;\n\tmov.b16 %h2, 0xaabb;\n"
        "\tmov.b32 %r1, {%h1, %h2};\n",
        "\tst.global.u32 [%rd1], %r1;\n", 0xaabbccdd },
   };
   run_vec_cases(cases, ARRAY_SIZE(cases));
}

static void
test_refused(void)
{
   static const struct ptx_refusal cases[] = {
      { "a split into three elements is refused",
        "mov.b64 {%r1, %r2, %r3}, %q1;", "3 elements" },
      { "a split into registers of another width is refused",
        "mov.b64 {%r1, %q1}, %q2;", "holds 64 bits" },
      { "a vector on both sides is refused",
        "mov.b64 {%r1, %r2}, {%r3, %r4};", "one side" },
      { "a pack of an immediate element is refused",
        "mov.b64 %q1, {%r1, 5};", "is not a register" },
      { "a pack into a destination that is not a register is refused",
        "mov.b64 5, {%r1, %r2};", "destination of mov" },
      { "a pack into a sink is refused",
        "mov.b64 _, {%r1, %r2};", "destination of mov" },
      { "a vector of a non-vector width is refused",
        "mov.b32 {%r1, %r2}, %r3;", "holds 32 bits" },
   };

   refused_named(cases, ARRAY_SIZE(cases));
}

void
run_vecmov(void)
{
   test_unpack();
   test_pack();
   test_refused();
}
