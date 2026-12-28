/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/video.c: the feature test of libnvptx: vsub4 and vset4, the SIMD
 * video instructions of the ISA, against a reference computed here.
 */

#include "features_test.h"

/* The bytes of the 32-bit words of the video instructions. */
#define VIDEO_BYTES 4
#define VIDEO_BYTE_BITS 8
#define VIDEO_BYTE_MASK 0xffu

/* The four byte differences of a and b, without a borrow between them. */
static uint32_t
ref_vsub4(uint32_t a, uint32_t b)
{
   uint32_t d = 0;
   unsigned i;

   for (i = 0; i < VIDEO_BYTES; i++) {
      uint32_t av = (a >> (i * VIDEO_BYTE_BITS)) & VIDEO_BYTE_MASK;
      uint32_t bv = (b >> (i * VIDEO_BYTE_BITS)) & VIDEO_BYTE_MASK;

      d |= ((av - bv) & VIDEO_BYTE_MASK) << (i * VIDEO_BYTE_BITS);
   }

   return d;
}

/* The four byte comparisons of a and b, one or zero per byte. */
static uint32_t
ref_vset4(uint32_t a, uint32_t b, bool eq)
{
   uint32_t d = 0;
   unsigned i;

   for (i = 0; i < VIDEO_BYTES; i++) {
      uint32_t av = (a >> (i * VIDEO_BYTE_BITS)) & VIDEO_BYTE_MASK;
      uint32_t bv = (b >> (i * VIDEO_BYTE_BITS)) & VIDEO_BYTE_MASK;

      if ((av == bv) == eq)
         d |= 1u << (i * VIDEO_BYTE_BITS);
   }

   return d;
}

/* vsub4.dtype.atype.btype d, a, b, c: the four byte differences. */
static void
test_vsub4(void)
{
   static const uint32_t as[] = { 0, 1, 0x01010101u, 0xffffffffu,
                                  0x80808080u, 0x04030201u, 0xdeadbeefu,
                                  0x7f7f7f7fu };
   static const uint32_t bs[] = { 0, 0x01010101u, 0xffffffffu, 0x01020304u,
                                  0x7f7f7f7fu, 0x01010101u, 0x12345678u,
                                  0x80808080u };
   unsigned ai, bi, bad = 0, n = 0;
   unsigned shown = 0;

   for (ai = 0; ai < ARRAY_SIZE(as); ai++) {
      for (bi = 0; bi < ARRAY_SIZE(bs); bi++) {
         void *ctx = ralloc_context(NULL);
         uint32_t want = ref_vsub4(as[ai], bs[bi]);
         char *body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                 "\t.reg .b32 %%r<5>;\n\tld.param.u64 %%rd1, [p];\n"
                 "\tmov.u32 %%r1, %uu;\n\tmov.u32 %%r2, %uu;\n"
                 "\tmov.u32 %%r3, 0;\n"
                 "\tvsub4.u32.u32.u32 %%r4, %%r1, %%r2, %%r3;\n"
                 "\tst.global.b32 [%%rd1], %%r4;\n\tret;\n}\n",
            as[ai], bs[bi]);

         n++;
         if (!eval_case(body, "k", want, &shown, "vsub4 a=%#x b=%#x", as[ai],
                        bs[bi]))
            bad++;
         ralloc_free(ctx);
      }
   }

   check(bad == 0, "vsub4 is the four byte differences of its operands",
         "%u of %u cases are wrong", bad, n);
}

/* vset4.atype.btype.cmp d, a, b, c: the four byte comparisons. */
static void
test_vset4(void)
{
   static const struct {
      const char *form;
      bool eq;
   } forms[] = {
      { "ne", false }, { "eq", true },
   };
   static const uint32_t as[] = { 0, 0x01020304u, 0xffffffffu, 0x00010203u,
                                  0x80808080u };
   static const uint32_t bs[] = { 0, 0x01020304u, 0x01020304u, 0x00010204u,
                                  0x7f7f7f7fu };
   unsigned fi, ai, bi, bad = 0, n = 0;
   unsigned shown = 0;

   for (fi = 0; fi < ARRAY_SIZE(forms); fi++) {
      for (ai = 0; ai < ARRAY_SIZE(as); ai++) {
         for (bi = 0; bi < ARRAY_SIZE(bs); bi++) {
            void *ctx = ralloc_context(NULL);
            uint32_t want = ref_vset4(as[ai], bs[bi], forms[fi].eq);
            char *body = ralloc_asprintf(
               ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                    "\t.reg .b32 %%r<5>;\n\tld.param.u64 %%rd1, [p];\n"
                    "\tmov.u32 %%r1, %uu;\n\tmov.u32 %%r2, %uu;\n"
                    "\tmov.u32 %%r3, 0;\n"
                    "\tvset4.u32.u32.%s %%r4, %%r1, %%r2, %%r3;\n"
                    "\tst.global.b32 [%%rd1], %%r4;\n\tret;\n}\n",
               as[ai], bs[bi], forms[fi].form);

            n++;
            if (!eval_case(body, "k", want, &shown, "vset4.%s a=%#x b=%#x",
                           forms[fi].form, as[ai], bs[bi]))
               bad++;
            ralloc_free(ctx);
         }
      }
   }

   check(bad == 0, "vset4 is the four byte comparisons of its operands",
         "%u of %u cases are wrong", bad, n);
}

/* The forms the builder refuses, and why. */
static void
test_video_refusals(void)
{
   static const char *const bad[] = {
      "vsub4.u32.u32.u32.sat %r1, %r2, %r3, %r4;|drop .sat",
      "vsub4.u32.u32.u32.b0 %r1, %r2, %r3, %r4;|is a byte mask",
      "vsub4.u32.u32.u32.add %r1, %r2, %r3, %r4;|accumulate form",
      "vsub4.u32.u32.u32.foo %r1, %r2, %r3, %r4;|is not a modifier",
      "vsub4.u32.u32.u32.asel %r1, %r2, %r3, %r4;|operand selector",
      "vset4.u32.u32.lt %r1, %r2, %r3, %r4;|only .eq and .ne are supported",
      "vset4.u32.u32 %r1, %r2, %r3, %r4;|takes two types and one comparison",
      "vset4.u32.u32.eq.ne %r1, %r2, %r3, %r4;|takes two types and one comparison",
      "vset4.s32.u32.eq %r1, %r2, %r3, %r4;|mix .s32 and .u32",
      "vset4.u32.u32.u32.eq %r1, %r2, %r3, %r4;|takes 2 types",
      "vsub4.u32.u32 %r1, %r2, %r3, %r4;|takes 3 types, as in vsub4.u32.u32.u32",
      "vsub4.u32.u32.u32.u32 %r1, %r2, %r3, %r4;|takes 3 types",
      "vsub4.u32.u32.u32 %p1, %r1, %r2, %r3;|needs a 32-bit integer destination",
      "vsub4.b32.u32.u32 %r1, %r2, %r3, %r4;|the type .b32",
      "vsub4.u32.u32.u32 %r1, %p1, %r2, %r3;|needs a 32-bit integer operand",
      "vsub4.u32.u32.u32 %r1, 0x01010101, %r2, %r3;|with mov first",
      "vsub4.u32.u32.u32 %r1, [%rd1], %r2, %r3;|with ld first",
      "vsub4.u32.u32.u32 %r1, %r9, %r2, %r3;|declare it with .reg",
      "vset4.u32.u32.ne %r1, %f1, %r2, %r3;|needs a 32-bit integer operand",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      char *row = ralloc_strdup(NULL, bad[i]);
      char *sep = row ? strchr(row, '|') : NULL;
      char name[160];

      if (!sep) {
         check(false, bad[i], "the row has no '|'");
      } else {
         *sep = '\0';
         snprintf(name, sizeof(name), "%s is refused", row);
         refused_insn(name, row, sep + 1);
      }
      ralloc_free(row);
   }
}

/*
 * A golden case of the ISA's own value, independent of the reference sweep:
 * the operands and the merge source are given as literals.
 */
static void
check_golden(const char *name, const char *insn, uint32_t a, uint32_t b,
             uint32_t c, uint32_t want)
{
   void *ctx = ralloc_context(NULL);
   unsigned shown = 0;
   char *body = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<5>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %uu;\n\tmov.u32 %%r2, %uu;\n\tmov.u32 %%r3, %uu;\n"
           "\t%s %%r4, %%r1, %%r2, %%r3;\n"
           "\tst.global.b32 [%%rd1], %%r4;\n\tret;\n}\n",
      a, b, c, insn);

   check(eval_case(body, "k", want, &shown, "%s", name), name, "%s", insn);
   ralloc_free(ctx);
}

void
run_video(void)
{
   test_vsub4();
   test_vset4();
   test_video_refusals();

   check_golden("vsub4 of 0x01020304 and 0x04030201 is 0xfdff0103",
                "vsub4.u32.u32.u32", 0x01020304u, 0x04030201u, 0,
                0xfdff0103u);
   check_golden("vset4.eq of equal words is 0x01010101, and c is unused",
                "vset4.u32.u32.eq", 0, 0, 0xffffffffu, 0x01010101u);
   check_golden("vset4.ne of 0x01020304 and 0x01020305 is 0x00000001",
                "vset4.u32.u32.ne", 0x01020304u, 0x01020305u, 0,
                0x00000001u);
   check_golden("vsub4.s32.s32.s32 of 0x01020304 and 0x04030201 is 0xfdff0103",
                "vsub4.s32.s32.s32", 0x01020304u, 0x04030201u, 0,
                0xfdff0103u);
   check_golden("vset4.s32.s32.ne of 0x01020304 and 0x01020305 is 0x00000001",
                "vset4.s32.s32.ne", 0x01020304u, 0x01020305u, 0,
                0x00000001u);
}
