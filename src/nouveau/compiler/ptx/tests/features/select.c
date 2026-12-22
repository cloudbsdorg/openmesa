/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/select.c: the feature test of libnvptx: selp and neg, against the
 * values the ISA gives them.
 */

#include "features_test.h"

/* The mask of the bits of a value of a width. */
static uint64_t
mask_of(unsigned bits)
{
   return bits == 64 ? ~0ull : (1ull << bits) - 1;
}

/*
 * selp.type d, a, b, p: d is a when the predicate holds and b when it does
 * not.  The predicate is a .pred register, which the builder keeps as a
 * 32-bit value of 0 or 1.
 */
static void
test_selp(void)
{
   static const uint64_t vals[] = { 0, 1, 0x80000000u, 0xffffffffu,
                                    0x3f800000u, 0xbf800000u, 0x12345678u,
                                    0x8000000000000001ull };
   static const struct {
      const char *ty;
      unsigned bits;
   } tys[] = {
      { "b32", 32 }, { "f32", 32 }, { "b64", 64 },
   };
   unsigned t, ai, bi, pi, ni, bad = 0, n = 0;

   for (t = 0; t < ARRAY_SIZE(tys); t++) {
      unsigned bits = tys[t].bits;
      uint64_t mask = mask_of(bits);

      for (ai = 0; ai < ARRAY_SIZE(vals); ai++) {
         for (bi = 0; bi < ARRAY_SIZE(vals); bi++) {
            for (pi = 0; pi < 2; pi++) {
             for (ni = 0; ni < 2; ni++) {
               bool negated = ni == 1;
               void *ctx = ralloc_context(NULL);
               struct ptx_diag diag;
               uint64_t a = vals[ai] & mask, b = vals[bi] & mask;
               /* A '!' predicate selects the other way round. */
               uint64_t want = (pi ^ negated) ? a : b;
               char *body = ralloc_asprintf(
                  ctx,
                  ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                  "\t.reg .b32 %%r<2>;\n\t.reg .b%u %%v<5>;\n\t.reg .pred %%p<2>;\n"
                  "\tld.param.u64 %%rd1, [p];\n"
                  "\tmov.b%u %%v1, %llu;\n\tmov.b%u %%v2, %llu;\n"
                  "\tmov.u32 %%r1, %u;\n\tsetp.ne.b32 %%p1, %%r1, 0;\n"
                  "\tselp.%s %%v4, %%v1, %%v2, %s%%p1;\n"
                  "\tst.global.b%u [%%rd1], %%v4;\n\tret;\n}\n",
                  bits, bits, (unsigned long long)a, bits,
                  (unsigned long long)b, pi, tys[t].ty, negated ? "!" : "",
                  bits);
               uint64_t got = 0;

               n++;
               if (!eval_stored(ctx, body, "k", &diag, &got) ||
                   (got & mask) != want) {
                  if (bad++ < 5)
                     printf("# selp.%s p=%u%s a=%#llx b=%#llx: got %#llx want %#llx (%s)\n",
                            tys[t].ty, pi, negated ? "!" : "",
                            (unsigned long long)a, (unsigned long long)b,
                            (unsigned long long)got, (unsigned long long)want,
                            diag.msg);
               }
               ralloc_free(ctx);
             }
            }
         }
      }
   }

   check(bad == 0, "selp takes a when the predicate holds and b when it does not",
         "%u of %u cases are wrong", bad, n);

   refused("selp with a predicate that is not a .pred register",
           ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
           "\tselp.b32 %r1, %r2, %r3, %r4;\n\tret;\n}\n", "k",
           "the operand %r4 of selp is a b32: selp takes a .pred register");
}

/* Flush a denormal float (as bits) to the zero of its sign. */
static uint32_t
flush_f32(uint32_t x)
{
   return (x & 0x7fffffffu) < 0x00800000u ? (x & 0x80000000u) : x;
}

/*
 * neg.type d, a: the negation.  A float is a sign flip (the ISA says neg
 * flips the sign bit, so a NaN keeps its payload and +0 becomes -0), an
 * integer is two's complement, which wraps.  .ftz is the form of the floats:
 * it flushes a denormal operand and result to the zero of its sign.
 */
static void
test_neg(void)
{
   static const uint64_t vals[] = { 0, 1, 0x7fffffff, 0x80000000u,
                                    0xffffffffu, 0x3f800000u, 0xbf800000u,
                                    0x00000001u, 0x80000001u, 0x7fc00001u,
                                    0x8000000000000001ull, 0x7fffffffffffffffull };
   static const struct {
      const char *ty;
      unsigned bits;
      bool is_float;
   } tys[] = {
      { "f32", 32, true }, { "s32", 32, false }, { "s64", 64, false },
   };
   unsigned t, xi, fi, bad = 0, n = 0;

   for (t = 0; t < ARRAY_SIZE(tys); t++) {
      unsigned bits = tys[t].bits;
      uint64_t mask = mask_of(bits);

      for (fi = 0; fi < (tys[t].is_float ? 2u : 1u); fi++) {
         bool ftz = fi == 1;

         for (xi = 0; xi < ARRAY_SIZE(vals); xi++) {
            void *ctx = ralloc_context(NULL);
            struct ptx_diag diag;
            uint64_t x = vals[xi] & mask, want, got = 0;
            char *body;

            if (tys[t].is_float) {
               uint32_t v = (uint32_t)x;

               /* A sign flip; .ftz flushes the operand and the result. */
               if (ftz)
                  v = flush_f32(v);
               v ^= 0x80000000u;
               if (ftz)
                  v = flush_f32(v);
               want = v;
            } else
               want = (0 - x) & mask;

            body = ralloc_asprintf(
               ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                    "\t.reg .b%u %%v<3>;\n\tld.param.u64 %%rd1, [p];\n"
                    "\tmov.b%u %%v1, %llu;\n\tneg.%s%s %%v2, %%v1;\n"
                    "\tst.global.b%u [%%rd1], %%v2;\n\tret;\n}\n",
               bits, bits, (unsigned long long)x, tys[t].ty,
               ftz ? ".ftz" : "", bits);

            n++;
            if (!eval_stored(ctx, body, "k", &diag, &got) ||
                (got & mask) != want) {
               if (bad++ < 5)
                  printf("# neg.%s%s %#llx: got %#llx want %#llx (%s)\n",
                         tys[t].ty, ftz ? ".ftz" : "", (unsigned long long)x,
                         (unsigned long long)got, (unsigned long long)want,
                         diag.msg);
            }
            ralloc_free(ctx);
         }
      }
   }

   check(bad == 0, "neg flips the sign of a float and wraps an integer",
         "%u of %u cases are wrong", bad, n);

   {
      static const struct ptx_refusal bad[] = {
         { "neg.ftz on an integer", "neg.ftz.s32 %r1, %r2;",
           "the modifier .ftz of neg is a form of f32 only" },
         { "neg.ftz on f64: the flush is the f32 one", "neg.ftz.f64 %q1, %q2;",
           "the modifier .ftz of neg is a form of f32 only" },
         { "selp.ftz.f32 drops no modifier: it is refused",
           "selp.ftz.f32 %r1, %r2, %r3, %p1;",
           "the instruction selp has no .ftz form" },
         { "selp.sat.s32 is refused", "selp.sat.s32 %r1, %r2, %r3, %p1;",
           "the modifier sat of the instruction selp is not supported" },
         { "neg of a bf16 would read its bits as a half", "neg.bf16 %r1, %r2;",
           "the instruction neg does not take the type bf16" },
         { "neg of a packed half is refused", "neg.f16x2 %r1, %r2;",
           "the instruction neg does not take the type f16x2" },
         { "selp of a bf16 is refused", "selp.bf16 %r1, %r2, %r3, %p1;",
           "the instruction selp does not take the type bf16" },
         { "setp of a bf16 is refused", "setp.lt.bf16 %p1, %r1, %r2;",
           "the instruction setp does not take the type bf16" },
         { "bfe with .ftz is refused", "bfe.u32.ftz %r1, %r2, 4, 8;",
           "the instruction bfe has no .ftz form" },
      };

      refused_table(bad, ARRAY_SIZE(bad));
   }
}

void
run_select_neg(void)
{
   test_selp();
   test_neg();
}
