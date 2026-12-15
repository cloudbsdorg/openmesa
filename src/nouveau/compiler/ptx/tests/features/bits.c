/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/bits.c: the feature test of libnvptx: prmt (every mode), shf
 * (left and right, clamp and wrap), bfi, bfind (and .shiftamt) and lop3,
 * each against a reference computed here from the text of the ISA: the
 * tables of prmt as the ISA prints them, the loops of bfi and bfind, the
 * 64-bit shift of shf, and the truth table of lop3 row by row.
 */

#include "features_test.h"

#define REGS "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<9>;\n\t.reg .b64 %%q<6>;\n"
#define HEAD ".visible .entry k(.param .u64 p)\n{\n" REGS \
             "\tld.param.u64 %%rd1, [p];\n"

/* A pseudo random word that does not depend on the platform. */
static uint32_t
mix32(uint32_t x)
{
   x ^= x >> 16;
   x *= 0x7feb352du;
   x ^= x >> 15;
   x *= 0x846ca68bu;
   return x ^ (x >> 16);
}

static uint64_t
mix64(uint64_t i)
{
   return ((uint64_t)mix32((uint32_t)i * 2 + 1) << 32) | mix32((uint32_t)i * 2);
}

/* A kernel that sets registers, runs one instruction and stores its result. */
static char *
kernel(void *ctx, const char *setup, const char *insn, bool wide)
{
   return ralloc_asprintf(ctx, HEAD "%s\t%s\n\tst.global.%s [%%rd1], %%%c5;\n"
                                   "\tret;\n}\n",
                          setup, insn, wide ? "b64" : "b32", wide ? 'q' : 'r');
}

/* ---- prmt ------------------------------------------------------------- */

/*
 * The tables of the ISA: for each mode and each value of c[1:0], the source
 * bytes of d.b3, d.b2, d.b1 and d.b0 (the order the ISA prints them in).
 */
static const char *const prmt_modes[] = { "f4e", "b4e", "rc8", "ecl", "ecr",
                                          "rc16" };
static const unsigned prmt_table[6][4][4] = {
   { { 3, 2, 1, 0 }, { 4, 3, 2, 1 }, { 5, 4, 3, 2 }, { 6, 5, 4, 3 } },
   { { 5, 6, 7, 0 }, { 6, 7, 0, 1 }, { 7, 0, 1, 2 }, { 0, 1, 2, 3 } },
   { { 0, 0, 0, 0 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 } },
   { { 3, 2, 1, 0 }, { 3, 2, 1, 1 }, { 3, 2, 2, 2 }, { 3, 3, 3, 3 } },
   { { 0, 0, 0, 0 }, { 1, 1, 1, 0 }, { 2, 2, 1, 0 }, { 3, 2, 1, 0 } },
   { { 1, 0, 1, 0 }, { 3, 2, 3, 2 }, { 1, 0, 1, 0 }, { 3, 2, 3, 2 } },
};

static uint8_t
byte_of(uint32_t a, uint32_t b, unsigned i)
{
   uint64_t t = ((uint64_t)b << 32) | a;

   return (uint8_t)(t >> (8 * i));
}

/* The generic form: a nibble per byte, the msb of it replicates the sign. */
static uint32_t
ref_prmt_generic(uint32_t a, uint32_t b, uint32_t c)
{
   uint32_t d = 0;
   unsigned i;

   for (i = 0; i < 4; i++) {
      unsigned ctl = (c >> (4 * i)) & 0xf;
      uint8_t v = byte_of(a, b, ctl & 7);

      if (ctl & 8)
         v = (v & 0x80) ? 0xff : 0;
      d |= (uint32_t)v << (8 * i);
   }
   return d;
}

static uint32_t
ref_prmt_mode(unsigned mode, uint32_t a, uint32_t b, uint32_t c)
{
   const unsigned *row = prmt_table[mode][c & 3];
   uint32_t d = 0;
   unsigned i;

   for (i = 0; i < 4; i++)
      d |= (uint32_t)byte_of(a, b, row[3 - i]) << (8 * i);
   return d;
}

static void
test_prmt(void)
{
   static const uint32_t cs[] = { 0x3210, 0x7654, 0x0000, 0xffff, 0x7777,
                                  0x8888, 0x0123, 0x4567, 0xba98, 0x1b1b,
                                  0xabcd3210, 0xffff7654 };
   unsigned m, i, k, bad = 0, n = 0, shown = 0;

   for (i = 0; i < 40; i++) {
      uint32_t a = mix32(i * 3), b = mix32(i * 3 + 1);
      uint32_t c = i < ARRAY_SIZE(cs) ? cs[i] : mix32(i * 3 + 2);
      void *ctx = ralloc_context(NULL);
      char *setup = ralloc_asprintf(ctx, "\tmov.b32 %%r1, %u;\n\tmov.b32 %%r2, "
                                         "%u;\n\tmov.b32 %%r3, %u;\n", a, b, c);

      n++;
      if (!eval_case(kernel(ctx, setup, "prmt.b32 %r5, %r1, %r2, %r3;", false),
                     "k", ref_prmt_generic(a, b, c), &shown,
                     "prmt a=%#x b=%#x c=%#x", a, b, c))
         bad++;
      ralloc_free(ctx);
   }
   check(bad == 0, "prmt.b32 follows the selector of the ISA, sign included",
         "%u of %u cases are wrong", bad, n);

   for (m = 0; m < ARRAY_SIZE(prmt_modes); m++) {
      bad = n = 0;
      for (k = 0; k < 4; k++) {
         for (i = 0; i < 4; i++) {
            /* The garbage above the two low bits must not matter. */
            uint32_t a = mix32(m * 64 + k * 4 + i), b = mix32(m * 97 + i + 7);
            uint32_t c = k | (i & 1 ? 0xfffffff0u : 0x12345670u);
            void *ctx = ralloc_context(NULL);
            char *setup = ralloc_asprintf(
               ctx, "\tmov.b32 %%r1, %u;\n\tmov.b32 %%r2, %u;\n\tmov.b32 "
                    "%%r3, %u;\n", a, b, c);
            char *insn = ralloc_asprintf(ctx, "prmt.b32.%s %%r5, %%r1, %%r2, "
                                              "%%r3;", prmt_modes[m]);

            n++;
            if (!eval_case(kernel(ctx, setup, insn, false), "k",
                           ref_prmt_mode(m, a, b, c), &shown,
                           "prmt.%s a=%#x b=%#x c=%#x", prmt_modes[m], a, b, c))
               bad++;
            ralloc_free(ctx);
         }
      }
      {
         char *name = ralloc_asprintf(NULL, "prmt.b32.%s follows the table of "
                                            "the ISA", prmt_modes[m]);

         check(bad == 0, name, "%u of %u cases are wrong", bad, n);
         ralloc_free(name);
      }
   }
}

/* ---- shf -------------------------------------------------------------- */

static uint32_t
ref_shf(bool left, bool clamp, uint32_t a, uint32_t b, uint32_t c)
{
   uint64_t t = ((uint64_t)b << 32) | a;
   uint32_t n = clamp ? (c < 32 ? c : 32) : (c & 31);

   return left ? (uint32_t)((t << n) >> 32) : (uint32_t)(t >> n);
}

static void
test_shf(void)
{
   static const uint32_t amounts[] = { 0, 1, 2, 15, 16, 31, 32, 33, 63, 64,
                                       100, 0xffffffffu, 0x80000000u };
   unsigned d, ai, pi, bad = 0, n = 0, shown = 0;

   for (d = 0; d < 4; d++) {
      bool left = d & 1, clamp = d & 2;

      for (ai = 0; ai < ARRAY_SIZE(amounts); ai++) {
         for (pi = 0; pi < 3; pi++) {
            uint32_t a = mix32(ai * 7 + pi), b = mix32(ai * 11 + pi + 5);
            void *ctx = ralloc_context(NULL);
            char *setup = ralloc_asprintf(
               ctx, "\tmov.b32 %%r1, %u;\n\tmov.b32 %%r2, %u;\n\tmov.b32 "
                    "%%r3, %u;\n", a, b, amounts[ai]);
            char *insn = ralloc_asprintf(ctx, "shf.%c.%s.b32 %%r5, %%r1, %%r2, "
                                              "%%r3;", left ? 'l' : 'r',
                                         clamp ? "clamp" : "wrap");

            n++;
            if (!eval_case(kernel(ctx, setup, insn, false), "k",
                           ref_shf(left, clamp, a, b, amounts[ai]), &shown,
                           "%s a=%#x b=%#x c=%u", insn, a, b, amounts[ai]))
               bad++;
            ralloc_free(ctx);
         }
      }
   }
   check(bad == 0, "shf.{l,r}.{clamp,wrap}.b32 shift the pair, at the edges too",
         "%u of %u cases are wrong", bad, n);
}

/* ---- bfi -------------------------------------------------------------- */

#define BFI32 "bfi.b32 %r5, %r1, %r2, %r3, %r4;"
#define BFI64 "bfi.b64 %q5, %q1, %q2, %r3, %r4;"

/* The loop of the ISA, on 32 or 64 bits. */
static uint64_t
ref_bfi(unsigned bits, uint64_t a, uint64_t b, uint32_t c, uint32_t d)
{
   unsigned pos = c & 0xff, len = d & 0xff, i;
   uint64_t f = b;

   for (i = 0; i < len && pos + i <= bits - 1; i++)
      f = (f & ~(1ull << (pos + i))) | (((a >> i) & 1) << (pos + i));
   return f;
}

static void
test_bfi(void)
{
   static const uint32_t starts[] = { 0, 1, 5, 16, 31, 32, 33, 63, 64, 200,
                                      255, 259 };
   static const uint32_t lens[] = { 0, 1, 4, 8, 31, 32, 33, 63, 64, 255, 260 };
   unsigned w, si, li, bad = 0, n = 0, shown = 0;

   for (w = 0; w < 2; w++) {
      unsigned bits = w ? 64 : 32;

      for (si = 0; si < ARRAY_SIZE(starts); si++) {
         for (li = 0; li < ARRAY_SIZE(lens); li++) {
            uint64_t a = mix64(si * 13 + li), b = mix64(si * 5 + li * 3 + 1);
            void *ctx = ralloc_context(NULL);
            char *setup;
            uint64_t want;

            if (bits == 32) {
               a &= 0xffffffffu;
               b &= 0xffffffffu;
            }
            setup = ralloc_asprintf(
               ctx, "\tmov.b%u %%%c1, %llu;\n\tmov.b%u %%%c2, %llu;\n"
                    "\tmov.b32 %%r3, %u;\n\tmov.b32 %%r4, %u;\n", bits,
               w ? 'q' : 'r', (unsigned long long)a, bits, w ? 'q' : 'r',
               (unsigned long long)b, starts[si], lens[li]);
            want = ref_bfi(bits, a, b, starts[si], lens[li]);
            n++;
            if (!eval_case64(kernel(ctx, setup, w ? BFI64 : BFI32, w),
                             "k", want, &shown, "bfi.b%u start=%u len=%u", bits,
                             starts[si], lens[li]))
               bad++;
            ralloc_free(ctx);
         }
      }
   }
   check(bad == 0, "bfi.b32 and bfi.b64 follow the loop of the ISA",
         "%u of %u cases are wrong", bad, n);
}

/* ---- bfind ------------------------------------------------------------ */

static uint32_t
ref_bfind(unsigned bits, bool is_signed, bool shiftamt, uint64_t a)
{
   unsigned msb = bits - 1;
   uint32_t d = 0xffffffffu;
   int i;

   if (is_signed && ((a >> msb) & 1))
      a = ~a;
   for (i = msb; i >= 0; i--) {
      if ((a >> i) & 1) {
         d = i;
         break;
      }
   }
   if (shiftamt && d != 0xffffffffu)
      d = msb - d;
   return d;
}

static void
test_bfind(void)
{
   static const uint64_t vals[] = {
      0, 1, 2, 0x80000000ull, 0xffffffffull, 0x7fffffffull, 0x12345678ull,
      0xfffffffeull, 0x80000001ull, 0x100000000ull, 0xffffffff00000000ull,
      0x8000000000000000ull, 0xffffffffffffffffull, 0x123456789abcdef0ull,
      0xfffffffeffffffffull, 0x7fffffffffffffffull, 0x00000000ffff0000ull,
   };
   static const char *const types[] = { "u32", "s32", "u64", "s64" };
   unsigned t, v, sh, bad = 0, n = 0, shown = 0;

   for (t = 0; t < ARRAY_SIZE(types); t++) {
      unsigned bits = t < 2 ? 32 : 64;
      bool is_signed = t & 1;

      for (v = 0; v < ARRAY_SIZE(vals); v++) {
         for (sh = 0; sh < 2; sh++) {
            void *ctx = ralloc_context(NULL);
            uint64_t a = bits == 32 ? vals[v] & 0xffffffffu : vals[v];
            char *setup = ralloc_asprintf(ctx, "\tmov.b%u %%%c1, %llu;\n", bits,
                                          bits == 32 ? 'r' : 'q',
                                          (unsigned long long)a);
            char *insn = ralloc_asprintf(ctx, "bfind%s.%s %%r5, %%%c1;",
                                         sh ? ".shiftamt" : "", types[t],
                                         bits == 32 ? 'r' : 'q');

            n++;
            if (!eval_case(kernel(ctx, setup, insn, false), "k",
                           ref_bfind(bits, is_signed, sh, a), &shown,
                           "%s of %#llx", insn, (unsigned long long)a))
               bad++;
            ralloc_free(ctx);
         }
      }
   }
   check(bad == 0, "bfind.{u32,s32,u64,s64}{.shiftamt} find the msb non-sign bit",
         "%u of %u cases are wrong", bad, n);
}

/* ---- lop3 ------------------------------------------------------------- */

/* The table, row by row: the row is (a, b, c) as bits 2, 1 and 0. */
static uint32_t
ref_lop3(uint32_t a, uint32_t b, uint32_t c, unsigned lut)
{
   uint32_t d = 0;
   unsigned i;

   for (i = 0; i < 32; i++) {
      unsigned row = (((a >> i) & 1) << 2) | (((b >> i) & 1) << 1) |
                     ((c >> i) & 1);

      d |= (uint32_t)((lut >> row) & 1) << i;
   }
   return d;
}

static void
test_lop3(void)
{
   unsigned lut, k, bad = 0, n = 0, shown = 0;

   for (lut = 0; lut < 256; lut++) {
      for (k = 0; k < 3; k++) {
         /* a, b and c are the constants of the ISA's table on the first. */
         uint32_t a = k ? mix32(lut * 3 + k) : 0xf0f0f0f0u;
         uint32_t b = k ? mix32(lut * 5 + k) : 0xccccccccu;
         uint32_t c = k ? mix32(lut * 7 + k) : 0xaaaaaaaau;
         void *ctx = ralloc_context(NULL);
         char *setup = ralloc_asprintf(
            ctx, "\tmov.b32 %%r1, %u;\n\tmov.b32 %%r2, %u;\n\tmov.b32 %%r3, "
                 "%u;\n", a, b, c);
         char *insn = ralloc_asprintf(ctx, "lop3.b32 %%r5, %%r1, %%r2, %%r3, "
                                           "%u;", lut);

         n++;
         /* On the constants of the ISA the result is the table itself. */
         if (!eval_case(kernel(ctx, setup, insn, false), "k",
                        k ? ref_lop3(a, b, c, lut) : (uint32_t)lut * 0x01010101u,
                        &shown, "lop3 table %#x pattern %u", lut, k))
            bad++;
         ralloc_free(ctx);
      }
   }
   check(bad == 0, "lop3.b32 follows each of the 256 tables",
         "%u of %u cases are wrong", bad, n);
}

/* ---- refusals --------------------------------------------------------- */

/* An instruction the builder refuses, and the words of the reason. */
struct bit_refusal {
   const char *insn;
   const char *msg;
};

static void
test_bit_refusals(void)
{
   static const struct bit_refusal r[] = {
      { "prmt.b32.xyz %r1, %r2, %r3, %r4;", "the modifier xyz" },
      { "prmt.b32.f4e.rc8 %r1, %r2, %r3, %r4;", "one mode" },
      { "prmt %r1, %r2, %r3, %r4;", "needs the type" },
      { "prmt.b32 %r1, %r2, %r3;", "takes 4 operands" },
      { "prmt.b32 %q1, %r2, %r3, %r4;", "needs an integer register of 32 bits" },
      { "shf.clamp.b32 %r1, %r2, %r3, %r4;", "needs one direction" },
      { "shf.l.r.clamp.b32 %r1, %r2, %r3, %r4;", "needs one direction" },
      { "shf.l.b32 %r1, %r2, %r3, %r4;", "one mode" },
      { "shf.l.wrap.b64 %q1, %q2, %q1, %r4;", "modifier b64" },
   };
   static const struct bit_refusal r2[] = {
      { "bfi.b16 %r1, %r2, %r3, %r4, %r1;", "modifier b16" },
      { "bfi.b64 %r1, %q1, %q2, %r3, %r4;", "needs an integer register of 64" },
      { "bfind.f32 %r1, %f1;", "modifier f32" },
      { "bfind.u32 %q1, %r1;", "needs an integer register of 32 bits" },
      { "lop3.b32 %r1, %r2, %r3, %r4, %r1;", "not a constant" },
      { "lop3.b32 %r1, %r2, %r3, %r4, 256;", "not a constant of 0 to 255" },
      { "lop3.or.b32 %r1, %r2, %r3, %r4, 12, %p1;", "no other modifier" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(r); i++)
      refused_insn(r[i].insn, r[i].insn, r[i].msg);
   for (i = 0; i < ARRAY_SIZE(r2); i++)
      refused_insn(r2[i].insn, r2[i].insn, r2[i].msg);
}

void
run_bits(void)
{
   test_prmt();
   test_shf();
   test_bfi();
   test_bfind();
   test_lop3();
   test_bit_refusals();
}
