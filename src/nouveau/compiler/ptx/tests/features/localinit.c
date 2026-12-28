/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/localinit.c: the feature test of libnvptx: the initializers of
 * .local objects.  The ISA zero fills the elements an initializer leaves out,
 * and scratch memory holds whatever it held, so every element is stored; the
 * values are bits, so a float element keeps a NaN payload; a half table is
 * written in bits and refuses a literal.
 */

#include "features_test.h"

/* The scratch stores of the shader: the value and the offset of each, in order. */
static bool
scratch_stores(nir_shader *s, unsigned n, const uint64_t *value,
               const uint64_t *offset)
{
   unsigned i;
   bool ok = s && count_intr(s, nir_intrinsic_store_scratch) == n;

   for (i = 0; ok && i < n; i++) {
      nir_intrinsic_instr *st = find_intr(s, nir_intrinsic_store_scratch, i);
      struct ev e = { 0 };

      ok = st && ev_def(&e, st->src[0].ssa) == value[i] &&
           ev_def(&e, st->src[1].ssa) == offset[i] && !e.bad;
   }

   return ok;
}

static void
test_short_initializer(void)
{
   static const uint64_t value[] = { 7, 8, 0, 0 }, offset[] = { 0, 4, 8, 12 };
   static const uint64_t wide[] = { 1, 0, 0 }, wide_offset[] = { 0, 8, 16 };
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = accepted(ctx, "a short local initializer lowers",
                ".visible .entry k()\n{\n\t.local .align 4 .u32 a[4] = {7, 8};"
                "\n\tret;\n}\n", "k");
   check(scratch_stores(s, 4, value, offset),
         "a short local initializer stores every element, the omitted ones "
         "as zero", "");

   s = accepted(ctx, "a short 64-bit local initializer lowers",
                ".visible .entry k()\n{\n\t.local .align 8 .u64 a[3] = {1};"
                "\n\tret;\n}\n", "k");
   check(scratch_stores(s, 3, wide, wide_offset),
         "a short 64-bit local initializer stores every element", "");
   ralloc_free(ctx);
}

static void
test_float_bits(void)
{
   static const uint64_t value[] = { 0x7fc00123, 0x3f800000 };
   static const uint64_t offset[] = { 0, 4 };
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = accepted(ctx, "a local float table lowers",
                ".visible .entry k()\n{\n\t.local .align 4 .f32 f[2] = "
                "{0f7FC00123, 0f3F800000};\n\tret;\n}\n", "k");
   check(scratch_stores(s, 2, value, offset),
         "a local float element keeps every bit, a NaN payload included", "");
   ralloc_free(ctx);
}

static void
test_scalar(void)
{
   static const uint64_t value[] = { 5 }, offset[] = { 0 };
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = accepted(ctx, "a scalar local initializer lowers",
                ".visible .entry k()\n{\n\t.local .u32 x = 5;\n\tret;\n}\n",
                "k");
   check(scratch_stores(s, 1, value, offset),
         "a scalar local initializer is one store of its value", "");
   ralloc_free(ctx);
}

/* The limits are on the bytes (64 KiB) and on the elements (16384). */
static void
test_big_table(void)
{
   void *ctx = ralloc_context(NULL);

   refused("a local initializer of a million elements is refused",
           ".visible .entry k()\n{\n\t.local .align 4 .u32 a[1000000] = {1};"
           "\n\tret;\n}\n", "k",
           "takes at most 65536 bytes and 16384 elements");
   accepted(ctx, "a local initializer at the limit lowers",
            ".visible .entry k()\n{\n\t.local .align 4 .u32 a[16384] = {1};"
            "\n\tret;\n}\n", "k");
   ralloc_free(ctx);
   refused("a local byte table over the element limit is refused",
           ".visible .entry k()\n{\n\t.local .u8 a[16385] = {1};"
           "\n\tret;\n}\n", "k", "takes 16385 bytes and 16385 elements");
   refused("a local table over the byte limit is refused",
           ".visible .entry k()\n{\n\t.local .align 8 .u64 a[8193] = {1};"
           "\n\tret;\n}\n", "k", "takes 65544 bytes and 8193 elements");
}

static void
test_half_tables(void)
{
   refused("a scalar half with an integer is refused",
           ".visible .entry k()\n{\n\t.local .align 2 .f16 h = 1;"
           "\n\tret;\n}\n", "k", "a half value is written in bits");
   refused("two halves with integers are refused",
           ".visible .entry k()\n{\n\t.local .align 4 .f16x2 h = {1};"
           "\n\tret;\n}\n", "k", "the object is f16x2");
   refused("a global f16 table with integers is refused",
           ".global .align 2 .f16 h[2] = {1, 2};\n.visible .entry k()\n{\n"
           "\tret;\n}\n", "k", "the object is f16, and a half value");
   refused("a const bf16 table with integers is refused",
           ".const .align 2 .bf16 h[1] = {0x3f80};\n.visible .entry k()\n{\n"
           "\tret;\n}\n", "k", "the object is bf16, and a half value");
   refused("an integer in an f16 table is refused",
           ".visible .entry k()\n{\n\t.local .align 2 .f16 h[2] = {1, 2};"
           "\n\tret;\n}\n", "k",
           "the object is f16, and a half value is written in bits: declare "
           "it .b16 (.b32 for two halves) and write the values as integers");
   refused("an integer in a bf16 table is refused",
           ".visible .entry k()\n{\n\t.local .align 2 .bf16 h[1] = {0x3f80};"
           "\n\tret;\n}\n", "k", "the object is bf16, and a half value");
   refused("a float literal in an f16 table is refused",
           ".visible .entry k()\n{\n\t.local .align 2 .f16 h[1] = "
           "{0f3F800000};\n\tret;\n}\n", "k",
           "the object is f16, and a half value is written in bits");
}

void
run_localinit(void)
{
   test_short_initializer();
   test_float_bits();
   test_half_tables();
   test_scalar();
   test_big_table();
}
