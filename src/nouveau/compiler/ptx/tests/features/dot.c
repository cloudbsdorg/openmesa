/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/dot.c: the feature test of libnvptx: dp4a, the four-way byte dot
 * product of the ISA, against a reference computed here.
 */

#include "features_test.h"

/* The dot product of four bytes of a and of b, and c. */
static int64_t
ref_dot4(uint32_t a, uint32_t b, int64_t c, bool a_signed, bool b_signed)
{
   int64_t sum = c;
   unsigned i;

   for (i = 0; i < 4; i++) {
      int64_t av = (a >> (i * 8)) & 0xff, bv = (b >> (i * 8)) & 0xff;

      if (a_signed && (av & 0x80))
         av -= 0x100;
      if (b_signed && (bv & 0x80))
         bv -= 0x100;
      sum += av * bv;
   }
   return sum;
}

/*
 * dp4a.atype.btype d, a, b, c: the four byte products of a and b, summed
 * and added to c.  .s32 treats the bytes as signed, .u32 as unsigned; the
 * two forms that mix them are the same dot product with the operands the
 * other way round, which the builder takes.
 */
static void
test_dp4a(void)
{
   static const uint32_t as[] = { 0, 0x01010101u, 0x80808080u, 0x7f7f7f7fu,
                                  0xff00ff00u, 0x12345678u, 0x80000001u };
   static const uint32_t bs[] = { 0, 0x01010101u, 0x80808080u, 0x7f7f7f7fu,
                                  0x00ff00ffu, 0xfedcba98u, 0x7fffffffu };
   static const int32_t cs[] = { 0, 1, -1, 0x7fffffff, (int32_t)0x80000000 };
   static const struct {
      const char *form;
      bool a_signed, b_signed;
   } forms[] = {
      { "s32.s32", true, true }, { "u32.u32", false, false },
      { "s32.u32", true, false }, { "u32.s32", false, true },
   };
   unsigned f, ai, bi, ci, bad = 0, n = 0;

   for (f = 0; f < ARRAY_SIZE(forms); f++) {
      for (ai = 0; ai < ARRAY_SIZE(as); ai++) {
         for (bi = 0; bi < ARRAY_SIZE(bs); bi++) {
            for (ci = 0; ci < ARRAY_SIZE(cs); ci++) {
               void *ctx = ralloc_context(NULL);
               struct ptx_diag diag;
               int64_t want = ref_dot4(as[ai], bs[bi], cs[ci],
                                       forms[f].a_signed, forms[f].b_signed);
               char *body = ralloc_asprintf(
                  ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                       "\t.reg .b32 %%r<5>;\n\tld.param.u64 %%rd1, [p];\n"
                       "\tmov.u32 %%r2, %uu;\n\tmov.u32 %%r3, %uu;\n"
                       "\tmov.u32 %%r4, %uu;\n"
                       "\tdp4a.%s %%r1, %%r2, %%r3, %%r4;\n"
                       "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
                  as[ai], bs[bi], (uint32_t)cs[ci], forms[f].form);
               uint64_t got = 0;

               n++;
               if (!eval_stored(ctx, body, "k", &diag, &got) ||
                   (uint32_t)got != (uint32_t)want) {
                  if (bad++ < 5)
                     printf("# dp4a.%s a=%#x b=%#x c=%d: got %d want %lld (%s)\n",
                            forms[f].form, as[ai], bs[bi], cs[ci],
                            (int32_t)got, (long long)want, diag.msg);
               }
               ralloc_free(ctx);
            }
         }
      }
   }

   check(bad == 0, "dp4a is the four byte products of its operands and c",
         "%u of %u cases are wrong", bad, n);

   refused("dp4a with an untyped .b32 operand",
           ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
           "\tdp4a.b32.b32 %r1, %r2, %r3, %r4;\n\tret;\n}\n", "k",
           "the instruction dp4a takes a 32-bit integer type for each of its "
           "operands: .s32 or .u32");
}

void
run_dot(void)
{
   test_dp4a();
}
