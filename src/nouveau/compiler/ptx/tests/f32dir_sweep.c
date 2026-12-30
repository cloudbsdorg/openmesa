/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * f32dir_sweep.c: div, rcp and sqrt of f32 with .rz, .rm and .rp, with and without .ftz (Track #3063), over the whole domain.
 *
 * The sequence of middle/dirf32.c is evaluated in C, with the same operations in the same order (the result to nearest of the host, the
 * remainder as one fused multiply-add in double, the move of the bits by the mode), and compared with the host's own operation with its
 * rounding mode set.  rcp and sqrt are run for every one of the 2^32 inputs (stride 1), div for 2^32 pairs whose first operand is every
 * float and whose second is a function of it.  With a stride the inputs are every stride-th one.  The test of the NIR (features/dirf32.c)
 * shows that the NIR gives what the host gives on a sample, so the two meet.
 *
 * usage: f32dir_sweep [--jobs N] [--stride S]      exit status 0 when every result is right; the mismatches are printed (the first few)
 */

#include <fenv.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum op { OP_DIV, OP_RCP, OP_SQRT, OPS };
enum mode { M_RZ, M_RM, M_RP, MODES };
enum { MAX_JOBS = 12, MAX_SHOWN = 8, MAG = 0x7fffffff, SIGN = 0x80000000u, MIN_NORMAL = 0x00800000, ONE = 0x3f800000, MIX_SHIFT = 15 };

static const char *const op_name[OPS] = { "div", "rcp", "sqrt" };
static const char *const mode_name[MODES] = { "rz", "rm", "rp" };
static const int mode_fenv[MODES] = { FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD };

static float
u2f(uint32_t u)
{
   float f;

   memcpy(&f, &u, sizeof(f));
   return f;
}

static uint32_t
f2u(float f)
{
   uint32_t u;

   memcpy(&u, &f, sizeof(u));
   return u;
}

static uint32_t
flush(uint32_t x)
{
   return (x & MAG) < MIN_NORMAL ? (x & SIGN) : x;
}

/* The operation with the rounding mode set; the operands go through volatile so that nothing is folded. */
static uint32_t
compute(enum op op, uint32_t a, uint32_t b)
{
   volatile float x = u2f(a), y = u2f(b), r;

   r = op == OP_DIV ? x / y : op == OP_RCP ? 1.0f / x : sqrtf(x);
   return f2u(r);
}

/* The sequence of dirf32.c after the result to nearest q: the sign of the remainder moves the magnitude by one. */
static uint32_t
move(uint32_t q, uint32_t a, uint32_t b, enum op op, enum mode mode)
{
   double q64 = fabs((double)u2f(q));
   double p64 = op == OP_SQRT ? q64 : fabs((double)u2f(b));
   double rem = fma(-p64, q64, fabs((double)u2f(a)));
   bool neg = op != OP_SQRT && (q & SIGN) != 0;
   bool up = mode == M_RP ? !neg : mode == M_RM ? neg : false;
   bool down = mode == M_RZ ? true : mode == M_RP ? neg : !neg;
   uint32_t mag = (q & MAG) + (up && rem > 0.0) - (down && rem < 0.0);

   return mag | (q & SIGN);
}

static bool
same(uint32_t got, uint32_t want)
{
   return ((got & MAG) > 0x7f800000 && (want & MAG) > 0x7f800000) || got == want;
}

struct job {
   unsigned index, jobs;
   uint64_t stride;
   uint64_t bad;
   uint64_t total;
   pthread_mutex_t *lock;
};

static void
report(struct job *j, enum op op, enum mode m, bool ftz, uint32_t a, uint32_t b, uint32_t got, uint32_t want)
{
   static unsigned shown;

   j->bad++;
   pthread_mutex_lock(j->lock);
   if (shown++ < MAX_SHOWN)
      printf("%s.%s%s.f32 of %08x %08x: got %08x want %08x\n", op_name[op], mode_name[m], ftz ? ".ftz" : "", a, b, got, want);
   pthread_mutex_unlock(j->lock);
}

/* One input and one mode, with or without .ftz. */
static void
one(struct job *j, enum op op, enum mode m, bool ftz, uint32_t a, uint32_t b)
{
   uint32_t fa = ftz ? flush(a) : a, fb = ftz ? flush(b) : b, q, got, want;

   fesetround(FE_TONEAREST);
   q = compute(op, fa, fb);
   /* rcp is the quotient of 1 and the operand, as dirf32.c builds it */
   got = op == OP_RCP ? move(q, ONE, fa, OP_DIV, m) : move(q, fa, fb, op, m);
   fesetround(mode_fenv[m]);
   want = compute(op, fa, fb);
   fesetround(FE_TONEAREST);
   if (ftz) {
      got = flush(got);
      want = flush(want);
   }
   j->total++;
   if (!same(got, want))
      report(j, op, m, ftz, a, b, got, want);
}

/* The second operand of a pair: a function of the first that reaches every class of float. */
static uint32_t
partner(uint32_t a)
{
   uint32_t x = a * 2654435761u;

   return x ^ (x >> MIX_SHIFT) ^ (a << 1);
}

static void *
sweep(void *arg)
{
   struct job *j = arg;

   for (uint64_t i = j->index * j->stride; i <= UINT32_MAX; i += j->jobs * j->stride) {
      uint32_t a = (uint32_t)i;

      for (int m = 0; m < MODES; m++) {
         for (int ftz = 0; ftz < 2; ftz++) {
            one(j, OP_RCP, (enum mode)m, ftz, a, 0);
            one(j, OP_SQRT, (enum mode)m, ftz, a, 0);
            one(j, OP_DIV, (enum mode)m, ftz, a, partner(a));
         }
      }
   }
   return NULL;
}

int
main(int argc, char **argv)
{
   pthread_t th[MAX_JOBS];
   struct job jobs[MAX_JOBS];
   pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
   unsigned n = MAX_JOBS;
   uint64_t stride = 1, bad = 0, total = 0;

   for (int i = 1; i + 1 < argc; i += 2) {
      if (!strcmp(argv[i], "--jobs"))
         n = (unsigned)atoi(argv[i + 1]);
      else if (!strcmp(argv[i], "--stride"))
         stride = strtoull(argv[i + 1], NULL, 10);
   }
   if (n < 1 || n > MAX_JOBS || stride < 1) {
      fprintf(stderr, "f32dir_sweep: --jobs is 1 to %d, --stride is at least 1\n", MAX_JOBS);
      return 2;
   }
   for (unsigned i = 0; i < n; i++) {
      jobs[i] = (struct job){ .index = i, .jobs = n, .stride = stride, .lock = &lock };
      pthread_create(&th[i], NULL, sweep, &jobs[i]);
   }
   for (unsigned i = 0; i < n; i++) {
      pthread_join(th[i], NULL);
      bad += jobs[i].bad;
      total += jobs[i].total;
   }
   printf("f32dir_sweep: %llu results (rcp and sqrt of every %llu-th float, div of as many pairs; rz, rm, rp; with and without .ftz), "
          "%llu wrong\n", (unsigned long long)total, (unsigned long long)stride, (unsigned long long)bad);
   return bad ? 1 : 0;
}
