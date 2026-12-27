/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/counts.c: the feature test of libnvptx: clz, popc, bfind and prmt,
 * against a reference computed here (PTX ISA, 9.7.1.15 to 9.7.1.17 and
 * 9.7.10.7).
 *
 * The reference of prmt is written from the text of the manual: the eight
 * bytes of {b, a} go into an array and each of the four result bytes takes
 * the byte its mode and its control name, with the sign of the byte copied
 * only where the manual says it is.  It is not a copy of the code it checks
 * (middle/prmt.c), which builds the control of the permutation and lets NIR
 * do it.
 *
 * The counts are checked with one runner over a table of cases: the name of
 * the check, the kernel, the inputs and the function that gives the expected
 * value.
 */

#include "features_test.h"

/* The inputs of a case: the values of the source and the width and the
 * signedness of the type of the instruction. */
struct count_input {
   uint64_t value;
   uint64_t value2;
   uint64_t value3;
   unsigned bits;
   bool is_signed;
};

/* One case: what it checks, the kernel (with the values of the inputs), the
 * inputs and the function that gives the expected value. */
struct count_case {
   const char *what;
   const char *body;
   struct count_input in;
   uint32_t (*want)(const struct count_input *in);
};

/* The values the counts are checked on: the edges of the ISA. */
static const uint64_t count_fixed[] = {
   0, 1, 2, 0x7fffffffULL, 0x80000000ULL, 0xffffffffULL, 0x10000ULL,
   0x123456789abcdef0ULL, 0xffffffffffffffffULL, 0x8000000000000000ULL,
   0x0000000100000000ULL,
};

/* How many random values the counts are checked on. */
#define COUNT_RANDOM 64

/* The random values the counts and the permutation are checked on. */
static uint64_t
next_random(uint64_t *state)
{
   *state = *state * 6364136223846793005ULL + 1442695040888963407ULL;
   return *state >> 11;
}

/* The number of the leading zeros of a value. */
static uint32_t
ref_clz(const struct count_input *in)
{
   uint64_t x = in->value;
   uint32_t n = 0;

   while (n < in->bits && !(x & (1ULL << (in->bits - 1)))) {
      n++;
      x <<= 1;
   }
   return n;
}

/* The count of the one bits of a value. */
static uint32_t
ref_popc(const struct count_input *in)
{
   uint32_t n = 0;
   unsigned i;

   for (i = 0; i < in->bits; i++)
      if (in->value & (1ULL << i))
         n++;
   return n;
}

/* The position of the most significant non-sign bit, or 0xffffffff. */
static uint32_t
ref_bfind(const struct count_input *in)
{
   uint64_t x = in->value;
   uint32_t msb = in->bits == 32 ? 31 : 63;
   int i;

   if (in->is_signed && (x & (1ULL << msb)))
      x = ~x;
   for (i = (int)msb; i >= 0; i--)
      if (x & (1ULL << i))
         return (uint32_t)i;
   return 0xffffffffu;
}

/* The shift that moves the bit that was found to the top. */
static uint32_t
ref_bfind_shift(const struct count_input *in)
{
   uint32_t found = ref_bfind(in);

   if (found == 0xffffffffu)
      return found;
   return (in->bits == 32 ? 31 : 63) - found;
}

/* The kernels of the counts: the value in a register of the width of the
 * type, the instruction, and the result stored. */
#define BODY32(insn)                                                      \
   ".visible .entry k(.param .u64 p)\n{\n"                                \
   "\t.reg .b64 %%rd<3>;\n\t.reg .u32 %%r<4>;\n"                             \
   "\tld.param.u64 %%rd1, [p];\n"                                          \
   "\tmov.u32 %%r2, 0x%llx;\n"                                            \
   "\t" insn " %%r3, %%r2;\n"                                               \
   "\tst.global.b32 [%%rd1], %%r3;\n\tret;\n}\n"

#define BODY64(insn)                                                      \
   ".visible .entry k(.param .u64 p)\n{\n"                                \
   "\t.reg .b64 %%rd<3>;\n\t.reg .b64 %%r<4>;\n"                             \
   "\tld.param.u64 %%rd1, [p];\n"                                          \
   "\tmov.b64 %%r2, 0x%llx;\n"                                            \
   "\t" insn " %%r3, %%r2;\n"                                               \
   "\tst.global.b64 [%%rd1], %%r3;\n\tret;\n}\n"

/* The cases of the counts: the value, the instruction and the reference. */
static struct count_case count_cases[] = {
   { "clz.b32", BODY32("clz.b32"), { 0, 0, 0, 32, false }, ref_clz },
   { "clz.b64", BODY64("clz.b64"), { 0, 0, 0, 64, false }, ref_clz },
   { "popc.b32", BODY32("popc.b32"), { 0, 0, 0, 32, false }, ref_popc },
   { "popc.b64", BODY64("popc.b64"), { 0, 0, 0, 64, false }, ref_popc },
   { "bfind.u32", BODY32("bfind.u32"), { 0, 0, 0, 32, false }, ref_bfind },
   { "bfind.u64", BODY64("bfind.u64"), { 0, 0, 0, 64, false }, ref_bfind },
   { "bfind.s32", BODY32("bfind.s32"), { 0, 0, 0, 32, true }, ref_bfind },
   { "bfind.s64", BODY64("bfind.s64"), { 0, 0, 0, 64, true }, ref_bfind },
   { "bfind.shiftamt.u32", BODY32("bfind.shiftamt.u32"), { 0, 0, 0, 32, false },
     ref_bfind_shift },
   { "bfind.shiftamt.u64", BODY64("bfind.shiftamt.u64"), { 0, 0, 0, 64, false },
     ref_bfind_shift },
   { "bfind.shiftamt.s32", BODY32("bfind.shiftamt.s32"), { 0, 0, 0, 32, true },
     ref_bfind_shift },
   { "bfind.shiftamt.s64", BODY64("bfind.shiftamt.s64"), { 0, 0, 0, 64, true },
     ref_bfind_shift },
};

/* The runner of the cases: it builds the kernel of the case, evaluates it
 * and compares the value with the reference. */
static void
run_cases(struct count_case *cases, unsigned nc, const char *what)
{
   uint64_t state = 12345;
   unsigned i, v, n = 0, bad = 0;

   for (v = 0; v < ARRAY_SIZE(count_fixed) + COUNT_RANDOM; v++) {
      uint64_t x = v < ARRAY_SIZE(count_fixed) ? count_fixed[v]
                                              : next_random(&state);

      for (i = 0; i < nc; i++) {
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag;
         uint64_t got = 0;
         uint32_t want;
         bool stored, wrong;

         /* a 32-bit case uses the low 32 bits of the value, in the kernel
          * text and in the reference */
         cases[i].in.value = cases[i].in.bits == 32 ? (uint32_t)x : x;
         want = cases[i].want(&cases[i].in);
         stored = eval_stored(ctx, ralloc_asprintf(ctx, cases[i].body,
                            (unsigned long long)cases[i].in.value),
                            "k", &diag, &got);
         /* a 64-bit case compares all of the value it stored */
         wrong = !stored ||
                 (cases[i].in.bits == 32 ? (uint32_t)got != want
                                         : got != (uint64_t)want);
         if (wrong) {
            if (bad++ < 5)
               printf("# %s of %llu: got %llu want %u (%s)\n", cases[i].what,
                      (unsigned long long)cases[i].in.value,
                      (unsigned long long)got, want, diag.msg);
         }

         n++;
         ralloc_free(ctx);
      }
   }

   check(bad == 0, what, "%u of %u cases are wrong", bad, n);
}

/* clz, popc and bfind: the counts of the ISA. */
static void
test_counts(void)
{
   run_cases(count_cases, ARRAY_SIZE(count_cases),
             "clz, popc and bfind count the bits of the ISA");
}

/*
 * The tables of the manual (9.7.10.7): for each mode and each value of the
 * two low bits of the control, the bytes of {b, a} that d.b3, d.b2, d.b1 and
 * d.b0 take, in the order the manual prints them.  None of these modes copies
 * the sign of a byte.
 */
static const char *const prmt_table[6][4] = {
   { "3210", "4321", "5432", "6543" }, /* f4e */
   { "5670", "6701", "7012", "0123" }, /* b4e */
   { "0000", "1111", "2222", "3333" }, /* rc8 */
   { "3210", "3211", "3222", "3333" }, /* ecl */
   { "0000", "1110", "2210", "3210" }, /* ecr */
   { "1010", "3232", "1010", "3232" }, /* rc16 */
};

/* The names of the modes of prmt, in the order of the table. */
static const char *const prmt_modes[6] = {
   ".f4e", ".b4e", ".rc8", ".ecl", ".ecr", ".rc16",
};

/* The permutation of the bytes of a and b that the control asks for. */
static uint32_t
ref_prmt(uint32_t a, uint32_t b, uint32_t c, int mode)
{
   uint8_t src[8];
   uint32_t r = 0;
   unsigned i, col;

   /* the eight bytes of {b, a}: the four of a and the four of b */
   for (i = 0; i < 4; i++) {
      src[i] = (uint8_t)(a >> (8 * i));
      src[4 + i] = (uint8_t)(b >> (8 * i));
   }

   /* the four result bytes, from the top: d.b3, d.b2, d.b1, d.b0 */
   for (col = 0; col < 4; col++) {
      /* the default mode: four selectors of four bits, the three low bits
       * naming the byte of the source and the high bit asking for the sign
       * of that byte to be copied; the other modes read the table */
      uint32_t sel = mode < 0 ? (c >> (4 * (3 - col))) & 0xf
                              : (uint32_t)(prmt_table[mode][c & 3][col] - '0');
      uint8_t byte = src[sel & 7];

      if (sel & 8)
         byte = (uint8_t)(((int8_t)byte) >> 7);
      r |= (uint32_t)byte << (8 * (3 - col));
   }
   return r;
}

/* prmt: the permutation of the bytes, in every mode. */
static void
test_prmt(void)
{
   uint64_t state = 6789;
   unsigned i, m, n = 0, bad = 0;

   for (i = 0; i < 64; i++) {
      uint32_t a = (uint32_t)next_random(&state);
      uint32_t b = (uint32_t)next_random(&state);
      uint32_t c = (uint32_t)next_random(&state);

      for (m = 0; m < 7; m++) {
         const char *mode = m == 0 ? "" : prmt_modes[m - 1];
         uint32_t want = ref_prmt(a, b, c, (int)m - 1);
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag;
         uint64_t got = 0;

         if (!eval_stored(ctx, ralloc_asprintf(ctx,
                          ".visible .entry k(.param .u64 p)\n{\n"
                          "\t.reg .b64 %%rd<3>;\n\t.reg .b32 %%r<5>;\n"
                          "\tld.param.u64 %%rd1, [p];\n"
                          "\tmov.u32 %%r1, %uu;\n"
                          "\tmov.u32 %%r2, %uu;\n"
                          "\tmov.u32 %%r3, %uu;\n"
                          "\tprmt.b32%s %%r4, %%r1, %%r2, %%r3;\n"
                          "\tst.global.b32 [%%rd1], %%r4;\n\tret;\n}\n",
                          a, b, c, mode), "k", &diag, &got) ||
             (uint32_t)got != want) {
            if (bad++ < 5)
               printf("# prmt.b32%s of %u %u %u: got %u want %u (%s)\n", mode,
                      a, b, c, (uint32_t)got, want, diag.msg);
         }
         n++;
         ralloc_free(ctx);
      }
   }

   check(bad == 0, "prmt permutes the bytes of the ISA", "%u of %u cases are wrong",
         bad, n);
}

/*
 * The forms the ISA does not have: the widths the counts do not take, the
 * .shiftamt of bfind alone, the type of prmt and the destination of a float
 * register.
 */
static void
test_forms(void)
{
   /* the widths the ISA does not give the counts (9.7.1.15 to 9.7.1.17) */
   refused_insn("clz of a 16-bit source", "clz.b16 %r1, %r2;",
                "takes a 32-bit or a 64-bit source");
   refused_insn("popc of a 16-bit source", "popc.b16 %r1, %r2;",
                "takes a 32-bit or a 64-bit source");
   refused_insn("bfind of a 16-bit source", "bfind.u16 %r1, %r2;",
                "takes a 32-bit or a 64-bit source");

   /* .shiftamt is a form of bfind alone */
   refused_insn("clz with a shiftamt", "clz.shiftamt.b32 %r1, %r2;",
                "the modifier shiftamt is not a form of the instruction clz");
   refused_insn("popc with a shiftamt", "popc.shiftamt.b32 %r1, %r2;",
                "the modifier shiftamt is not a form of the instruction popc");

   /* the count is an integer: a float register cannot take it */
   refused_insn("clz into a float register", "clz.b32 %f1, %r2;",
                "the destination %f1 is a f32");
   refused_insn("prmt of an integer type into a float register",
                "prmt.u32 %f1, %r2, %r3, %r4;", "the destination %f1 is a f32");

   /* the result of prmt has the type of the instruction: the bits of the
    * permutation may go into a register of any type of that width, the rule
    * of the ISA for a bit-size type */
   {
      void *ctx = ralloc_context(NULL);

      accepted(ctx, "prmt into a float register",
               ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
               "\t.reg .f32 %f<2>;\n\tprmt.b32 %f1, %r1, %r2, %r3;\n"
               "\tret;\n}\n",
               "k");
      ralloc_free(ctx);
   }

   /* the type of prmt: the one that was given and the one that is accepted */
   refused_insn("prmt of a float type", "prmt.f32 %r1, %r2, %r3, %r4;",
                "the type f32 is not one of its forms");
   refused_insn("prmt of a signed type", "prmt.s32 %r1, %r2, %r3, %r4;",
                "the type s32 is not one of its forms");
   refused_insn("prmt of a 64-bit type", "prmt.b64 %r1, %r2, %r3, %r4;",
                "the type b64 is not one of its forms");
}

void
run_counts(void)
{
   test_counts();
   test_prmt();
   test_forms();
}
