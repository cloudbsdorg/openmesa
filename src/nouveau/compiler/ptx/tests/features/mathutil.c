/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/mathutil.c: the feature test of libnvptx: what the tests of the
 * math forms (sqrt, ex2, popc and the rest) share: a kernel of one
 * instruction, the tally of a group of cases and the bits of the floats.
 */

#include "features_test.h"

#include <stdarg.h>

/*
 * The text of the kernel: the registers hold the bits, whatever the type of
 * the instruction says.  The destination is %r3 or %q3, the operands %r1
 * and %r2 or %q1 and %q2.
 */
static char *
kernel_text(void *ctx, const char *insns, unsigned in_bits, unsigned out_bits,
            uint64_t a, uint64_t b)
{
   char *movs;

   if (in_bits == MATH_WIDE) {
      movs = ralloc_asprintf(ctx, "\tmov.b64 %%q1, %#llx;\n"
                                  "\tmov.b64 %%q2, %#llx;\n",
                             (unsigned long long)a, (unsigned long long)b);
   } else {
      movs = ralloc_asprintf(ctx, "\tmov.b32 %%r1, %#x;\n"
                                  "\tmov.b32 %%r2, %#x;\n", (uint32_t)a,
                             (uint32_t)b);
   }

   return ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<8>;\n"
           "\t.reg .b64 %%q<8>;\n\t.reg .pred %%p<4>;\n"
           "\tld.param.u64 %%rd1, [p];\n%s\t%s\n"
           "\tst.global.b%u [%%rd1], %%%c3;\n\tret;\n}\n",
      movs, insns, out_bits, out_bits == MATH_WIDE ? 'q' : 'r');
}

bool
eval_insns(const char *insns, unsigned in_bits, unsigned out_bits, uint64_t a,
           uint64_t b, uint64_t *out, char *why, size_t why_len)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *body = kernel_text(ctx, insns, in_bits, out_bits, a, b);
   bool ok = eval_stored(ctx, body, "k", &diag, out);

   if (!ok && why)
      snprintf(why, why_len, "%s", diag.msg);
   if (ok && out_bits == 32)
      *out = (uint32_t)*out;
   ralloc_free(ctx);
   return ok;
}

bool
eval_op(const struct math_op *op, uint64_t a, uint64_t b, uint64_t *out,
        char *why, size_t why_len)
{
   void *ctx = ralloc_context(NULL);
   char in = op->in_bits == MATH_WIDE ? 'q' : 'r';
   char dst = op->out_bits == MATH_WIDE ? 'q' : 'r';
   char *insn = op->nargs == 2
      ? ralloc_asprintf(ctx, "%s %%%c3, %%%c1, %%%c2;", op->opcode, dst, in, in)
      : ralloc_asprintf(ctx, "%s %%%c3, %%%c1;", op->opcode, dst, in);
   bool ok = eval_insns(insn, op->in_bits, op->out_bits, a, b, out, why,
                        why_len);

   ralloc_free(ctx);
   return ok;
}

void
tally_fail(struct tally *t, const char *fmt, ...)
{
   va_list ap;

   t->bad++;
   if (t->shown++ >= PTX_TEST_MAX_FAILURES)
      return;

   printf("# ");
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
   printf("\n");
}

double
f32_to_double(uint32_t bits)
{
   return (double)u2f(bits);
}

double
f64_to_double(uint64_t bits)
{
   double d;

   memcpy(&d, &bits, sizeof(d));
   return d;
}

uint64_t
double_to_f64(double d)
{
   uint64_t bits;

   memcpy(&bits, &d, sizeof(bits));
   return bits;
}

uint64_t
lcg_next(uint64_t *state)
{
   /* Knuth's MMIX generator: the high bits are the good ones. */
   *state = *state * 6364136223846793005ull + 1442695040888963407ull;
   return *state >> 11 ^ *state << 17;
}

void
refuse_rows(const char *what, const char *const *rows, unsigned nrows)
{
   unsigned i;

   for (i = 0; i < nrows; i++) {
      const char *sep = strchr(rows[i], '|');
      char *insn = ralloc_strndup(NULL, rows[i], sep - rows[i]);
      char *name = ralloc_asprintf(NULL, "%s: %s", what, insn);

      refused_insn(name, insn, sep + 1);
      ralloc_free(name);
      ralloc_free(insn);
   }
}
