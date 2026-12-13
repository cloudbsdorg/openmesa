/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/bitfield.c: the feature test of libnvptx: bfe, the bit field
 * extract of the ISA, against a reference computed here.
 */

#include "features_test.h"

/* The field of bits starting at off, of the length, sign-extended when asked. */
static int64_t
ref_bfe(uint32_t x, unsigned off, unsigned bits, bool is_signed)
{
   uint32_t mask, v;

   if (bits == 0)
      return 0;
   mask = bits >= 32 ? 0xffffffffu : ((1u << bits) - 1);
   v = (x >> off) & mask;
   if (is_signed && bits < 32 && (v & (1u << (bits - 1))))
      return (int64_t)(int32_t)(v | ~mask);
   return v;
}

/* bfe.s32 and bfe.u32: the field of a, at a position and of a length. */
static void
test_bfe(void)
{
   static const uint32_t xs[] = { 0, 1, 0x80000000u, 0xffffffffu,
                                  0x12345678u, 0xdeadbeefu, 0x00ff00ffu };
   static const struct {
      unsigned off, bits;
   } fields[] = {
      { 0, 1 }, { 0, 32 }, { 1, 31 }, { 3, 4 }, { 2, 2 }, { 4, 2 },
      { 7, 8 }, { 16, 16 }, { 31, 1 }, { 12, 20 }, { 5, 0 },
   };
   unsigned xi, fi, si, bad = 0, n = 0;

   for (xi = 0; xi < ARRAY_SIZE(xs); xi++) {
      for (fi = 0; fi < ARRAY_SIZE(fields); fi++) {
         for (si = 0; si < 2; si++) {
            void *ctx = ralloc_context(NULL);
            struct ptx_diag diag;
            bool is_signed = si == 0;
            int64_t want = ref_bfe(xs[xi], fields[fi].off, fields[fi].bits,
                                   is_signed);
            char *body = ralloc_asprintf(
               ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                    "\t.reg .b32 %%r<3>;\n\tld.param.u64 %%rd1, [p];\n"
                    "\tmov.u32 %%r2, %uu;\n\tbfe.%s %%r1, %%r2, %u, %u;\n"
                    "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
               xs[xi], is_signed ? "s32" : "u32", fields[fi].off,
               fields[fi].bits);
            uint64_t got = 0;

            n++;
            if (!eval_stored(ctx, body, "k", &diag, &got) ||
                (uint32_t)got != (uint32_t)want) {
               if (bad++ < 5)
                  printf("# bfe.%s %#x at %u of %u: got %d want %lld (%s)\n",
                         is_signed ? "s32" : "u32", xs[xi], fields[fi].off,
                         fields[fi].bits, (int32_t)got, (long long)want,
                         diag.msg);
            }
            ralloc_free(ctx);
         }
      }
   }

   check(bad == 0, "bfe extracts the field of the ISA", "%u of %u cases are wrong",
         bad, n);

   /* The builder has no lowering of a field whose position is not constant:
    * NIR keeps the field as a value, and the ISA's field runs past the width
    * when the position is not known. */
   refused("bfe with a field that runs past the register",
           ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n"
           "\tbfe.u32 %r1, %r2, 28, 8;\n\tret;\n}\n", "k",
           "the bit field of bfe is not supported yet");
   refused("bfe with a position that overflows the sum",
           ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n"
           "\tbfe.u32 %r1, %r2, 9223372036854775807, 1;\n\tret;\n}\n", "k",
           "the bit field of bfe is not supported yet");
   refused("bfe with a position that is not constant",
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
           "\t.reg .b32 %r<5>;\n\tld.param.u64 %rd1, [p];\n"
           "\tbfe.u32 %r1, %r2, %r3, %r4;\n\tret;\n}\n", "k",
           "the bit field of bfe is not constant");
}

void
run_bitfield(void)
{
   test_bfe();
}
