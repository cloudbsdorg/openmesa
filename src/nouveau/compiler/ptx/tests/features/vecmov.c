/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/vecmov.c: the feature test of libnvptx: the vector forms of mov,
 * the unpack of a register into elements with the sink "_" (every read of
 * the high half of a half2) and the pack of elements into a register.
 */

#include "features_test.h"

/* One kernel: the body runs between the declarations and the store of %rs1/%r2. */
static char *
vecmov_body(void *ctx, const char *init, const char *insn, const char *store)
{
   return ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<6>;\n\t.reg .b16 %%rs<6>;\n\t.reg .b8 %%rb<6>;\n\t.reg .f32 %%f<4>;\n"
           "\tld.param.u64 %%rd1, [p];\n%s\t%s\n%s\tret;\n}\n", init, insn,
      store);
}

static void
vecmov_case(const char *name, const char *init, const char *insn,
            const char *store, uint64_t want, unsigned *shown, unsigned *bad)
{
   void *ctx = ralloc_context(NULL);
   char *body = vecmov_body(ctx, init, insn, store);

   if (!eval_case64(body, "k", want, shown, "%s", name))
      (*bad)++;
   ralloc_free(ctx);
}

static void
test_vecmov_values(void)
{
   unsigned shown = 0, bad = 0;
   const char *r1 = "\tmov.b32 %r1, 0xaabbccdd;\n";
   const char *rd2 = "\tmov.b64 %rd2, 0x1122334455667788;\n";
   const char *st16 = "\tst.global.b16 [%rd1], %rs1;\n";
   const char *st32 = "\tst.global.b32 [%rd1], %r2;\n";

   vecmov_case("b32 sink low, high half read", r1,
               "mov.b32 {_, %rs1}, %r1;", st16, 0xaabb, &shown, &bad);
   vecmov_case("b32 sink high, low half read", r1,
               "mov.b32 {%rs1, _}, %r1;", st16, 0xccdd, &shown, &bad);
   vecmov_case("b32 both halves, the second element is the high one", r1,
               "mov.b32 {%rs2, %rs1}, %r1;", st16, 0xaabb, &shown, &bad);
   vecmov_case("b64 sink low, high word read", rd2,
               "mov.b64 {_, %r2}, %rd2;", st32, 0x11223344, &shown, &bad);
   vecmov_case("b64 sink high, low word read", rd2,
               "mov.b64 {%r2, _}, %rd2;", st32, 0x55667788, &shown, &bad);
   vecmov_case("pack two halves, first lowest",
               "\tmov.b16 %rs1, 0x1234;\n\tmov.b16 %rs2, 0xabcd;\n",
               "mov.b32 %r2, {%rs1, %rs2};", st32, 0xabcd1234, &shown, &bad);
   vecmov_case("pack two words", "\tmov.b32 %r1, 0x11;\n\tmov.b32 %r3, 0x22;\n",
               "mov.b64 %rd2, {%r1, %r3};",
               "\tst.global.b64 [%rd1], %rd2;\n", 0x2200000011ull, &shown,
               &bad);
   vecmov_case("four sixteen bit parts of a b64, third", rd2,
               "mov.b64 {_, _, %rs1, _}, %rd2;", st16, 0x3344, &shown, &bad);

   vecmov_case("a pack of floats keeps the bits of a NaN",
               "\tmov.b32 %r1, 0x7fc01234;\n\tmov.b32 %r3, 0xffc05678;\n"
               "\tmov.b32 %f1, %r1;\n\tmov.b32 %f2, %r3;\n",
               "mov.b64 %rd2, {%f1, %f2};",
               "\tst.global.b64 [%rd1], %rd2;\n", 0xffc056787fc01234ull,
               &shown, &bad);
   vecmov_case("an unpack into float registers keeps the bits",
               "\tmov.b64 %rd2, 0xffc056787fc01234;\n",
               "mov.b64 {%f1, %f2}, %rd2;",
               "\tmov.b32 %r2, %f2;\n\tst.global.b32 [%rd1], %r2;\n",
               0xffc05678, &shown, &bad);
   /* PTX ISA 9.7.10.4: four 8-bit elements of a .b32 and two of a .b16, the first the lowest */
   vecmov_case("four bytes of a b32, the second", r1, "mov.b32 {%rb1, %rb2, %rb3, %rb4}, %r1;",
               "\tst.global.b8 [%rd1], %rb2;\n", 0xcc, &shown, &bad);
   vecmov_case("four bytes of a b32, packed back reversed",
               "\tmov.b32 %r1, 0xaabbccdd;\n\tmov.b32 {%rb1, %rb2, %rb3, %rb4}, %r1;\n",
               "mov.b32 %r2, {%rb4, %rb3, %rb2, %rb1};", st32, 0xddccbbaa, &shown, &bad);
   vecmov_case("two bytes of a b16", "\tmov.b16 %rs2, 0x1234;\n", "mov.b16 {%rb1, %rb2}, %rs2;",
               "\tst.global.b8 [%rd1], %rb2;\n", 0x12, &shown, &bad);
   vecmov_case("two bytes packed into a b16",
               "\tmov.b32 %r1, 0xaabbccdd;\n\tmov.b32 {%rb1, %rb2, %rb3, %rb4}, %r1;\n",
               "mov.b16 %rs1, {%rb1, %rb2};", st16, 0xccdd, &shown, &bad);
   vecmov_case("four sixteen bit parts of a b64, first",
               "\tmov.b64 %rd2, 0x1122334455667788;\n",
               "mov.b64 {%rs1, %rs2, %rs3, %rs4}, %rd2;",
               "\tst.global.b16 [%rd1], %rs1;\n", 0x7788, &shown, &bad);
   vecmov_case("four sixteen bit parts of a b64, packed back",
               "\tmov.b64 %rd2, 0x1122334455667788;\n"
               "\tmov.b64 {%rs1, %rs2, %rs3, %rs4}, %rd2;\n",
               "mov.b64 %rd3, {%rs4, %rs3, %rs2, %rs1};",
               "\tst.global.b64 [%rd1], %rd3;\n", 0x7788556633441122ull,
               &shown, &bad);
   /* Every 16-bit register keeps its value: a sink is no register. */
   vecmov_case("a vector of sinks only writes nothing",
               "\tmov.b32 %r1, 0xaabbccdd;\n\tmov.b16 %rs1, 0x1111;\n"
               "\tmov.b16 %rs2, 0x2222;\n\tmov.b16 %rs3, 0x3333;\n"
               "\tmov.b16 %rs4, 0x4444;\n",
               "mov.b32 {_, _}, %r1;",
               "\tmov.b64 %rd3, {%rs1, %rs2, %rs3, %rs4};\n"
               "\tst.global.b64 [%rd1], %rd3;\n", 0x4444333322221111ull,
               &shown, &bad);

   check(bad == 0, "mov of a vector: the values", "%u wrong", bad);
}

static void
test_vecmov_refusals(void)
{
   refused_insn("a vector of five elements", "mov.b64 {_, _, _, _, _}, %q1;",
                "too many elements in a vector");
   refused_insn("a vector of one element", "mov.b32 {%r1}, %r2;",
                "a 1-element vector: mov.b32 takes 2 elements of 16 bits or 4 elements of 8 bits");
   refused_insn("three elements of a b32", "mov.b32 {_, _, _}, %r1;",
                "a 3-element vector: mov.b32 takes 2 elements of 16 bits or 4 elements of 8 bits");
   refused_insn("three elements of a b64", "mov.b64 {%r1, %r2, %r3}, %q1;",
                "mov.b64 takes 2 elements of 32 bits or 4 elements of 16 bits");
   refused("a vector of two 16-bit registers of a 16-bit type",
           ".visible .entry k()\n{\n\t.reg .b16 %rs<4>;\n"
           "\tmov.b16 {%rs1, %rs2}, %rs3;\n\tret;\n}\n", "k",
           "use a register of 8 bits");
   refused("a vector of an 8-bit type",
           ".visible .entry k()\n{\n\t.reg .b8 %rb<4>;\n"
           "\tmov.b8 {%rb1, %rb2}, %rb3;\n\tret;\n}\n", "k",
           "the vector form of mov takes .b16 or .b32 or .b64, not 8 bits");
   refused_insn("a b128 vector", "mov.b128 {%q1, %q2}, %q3;",
                "does not name the type of its operands");
   refused_insn("the v2 qualifier", "mov.v2.b32 {%r1, %r2}, %r3;",
                "vector-qualified mov.v2 is not supported");
   refused_insn("the v4 qualifier", "mov.v4.b32 {%r1, %r2}, %r3;",
                "vector-qualified mov.v4 is not supported");
   refused_insn("an element register of the wrong width",
                "mov.b32 {%r1, %r2}, %r3;", "use a register of 16 bits");
   refused_insn("a pack into a register of the wrong width",
                "mov.b32 %q1, {%f1, %f2};", "the register %q1 holds 64 bits: "
                "mov.b32 moves 32 bits; use a register of 32 bits");
   refused_insn("an unpack from a register of the wrong width",
                "mov.b32 {%f1, %f2}, %q1;", "the register %q1 holds 64 bits: "
                "mov.b32 moves 32 bits; use a register of 32 bits");
   refused_insn("an immediate element of a pack", "mov.b64 %q1, {1, 2};",
                "is not a declared register");
   refused_insn("a sink in a pack", "mov.b64 %q1, {_, %r1};",
                "the sink _ is only for the destination vector of an unpack: a "
                "pack reads registers; name a register of 32 bits");
   refused_insn("an immediate source of an unpack", "mov.b64 {%r1, %r2}, 5;",
                "needs a register on the other side");
   refused_insn("a vector on both sides", "mov.b64 {%r1, %r2}, {%r3, %r4};",
                "needs a register on the other side");
   refused_insn("a special register element of a pack",
                "mov.b64 %q1, {%tid.x, %tid.y};", "is not a declared register");
}

void
run_vecmov(void)
{
   test_vecmov_values();
   test_vecmov_refusals();
}
