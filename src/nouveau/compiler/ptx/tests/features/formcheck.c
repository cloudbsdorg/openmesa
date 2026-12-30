/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/formcheck.c: the feature test of libnvptx: any instruction form that promises a rounding, against an exact result (Track #3063).
 *
 * The file named by PTX_FORM_CASES (made by tests/form_reference.py, with fractions of integers of any length) holds lines of two kinds,
 * the fields separated by tabs:
 *
 *   F  id  instruction  dreg  areg  breg  creg      a form: the text of the instruction, and the register type of each operand
 *                                                   ("-" when the form has no such operand); the registers are %d, %a, %b, %c
 *   C  id  a  b  c  want                            a case of the form: the operands and the wanted result, in hex; "nan" when
 *                                                   any NaN is right
 *
 * The kernel of each form is built once (the instruction lowered by the front end, the optimiser of the front end on) and evaluated
 * for every case of it.  A form the front end refuses is counted as refused, with its message: that is not a wrong result.  The line
 * A want of "zero" is a zero of either sign (what .sat makes of a negative result).  The line
 * "# FORM id accepted|refused cases N wrong M" is the row of the table that tests/nvptx_form_test.py prints.
 */

#include <stdlib.h>

#include "features_test.h"

enum { LINE_MAX_BYTES = 512, FIELDS_MAX = 8, FORMS_MAX = 2048, REG_WORDS_A = 10, REG_WORDS_B = 12, REG_WORDS_C = 14, MAX_SHOWN = 4, OPT_ROUNDS = 2 };

struct form {
   char id[48];
   char insn[160];
   char reg[4][8]; /* d, a, b, c */
   nir_shader *shader;
   nir_def *res;
   void *mem;
   bool accepted;
   char why[160];
   unsigned cases, bad, shown;
};

static unsigned
reg_bits(const char *t)
{
   if (t[0] == '-')
      return 0;
   if (!strcmp(t, "f16") || !strcmp(t, "b16") || !strcmp(t, "u16") || !strcmp(t, "s16"))
      return 16;
   if (strstr(t, "64"))
      return 64;
   return 32;
}

static bool
reg_is_float(const char *t)
{
   return t[0] == 'f';
}

static bool
is_nan_of(const char *t, uint64_t v)
{
   unsigned bits = reg_bits(t), mant = bits == 16 ? 10 : bits == 32 ? 23 : 52;
   uint64_t exp_mask = ((1ull << (bits - 1 - mant)) - 1) << mant, mant_mask = (1ull << mant) - 1;

   return reg_is_float(t) && (v & exp_mask) == exp_mask && (v & mant_mask) != 0;
}

static void
build_form(struct form *f)
{
   struct ptx_diag diag = { 0 };
   char decl[256] = "", load[256] = "";
   static const char names[3] = { 'a', 'b', 'c' };

   f->mem = ralloc_context(NULL);
   for (unsigned i = 0; i < 4; i++) {
      char one[96];
      char n = i == 0 ? 'd' : names[i - 1];

      if (f->reg[i][0] == '-')
         continue;
      snprintf(one, sizeof(one), ".reg .%s %%%c; ", f->reg[i], n);
      strcat(decl, one);
      if (i) {
         snprintf(one, sizeof(one), "ld.param.%s %%%c,[p%c]; ", f->reg[i], n, n);
         strcat(load, one);
      }
   }
   char *body = ralloc_asprintf(f->mem,
                                ".visible .entry k(.param .u64 po, .param .u64 pa, .param .u64 pb, .param .u64 pc)\n{\n"
                                ".reg .b64 %%rd; %s\nld.param.u64 %%rd,[po]; %s\n%s\nst.global.%s [%%rd],%%d;\nret;\n}\n",
                                decl, load, f->insn, f->reg[0]);
   f->shader = lower_full(f->mem, body, "k", NULL, &diag);
   f->accepted = f->shader != NULL;
   if (!f->accepted) {
      snprintf(f->why, sizeof(f->why), "%s", diag.msg);
      return;
   }
   /* What NAK runs on it before it makes code: the constant offsets of the parameters fold, and the algebra of the optimiser is tested too. */
   for (unsigned pass = 0; pass < OPT_ROUNDS; pass++) {
      nir_opt_algebraic(f->shader);
      nir_opt_constant_folding(f->shader);
      nir_opt_cse(f->shader);
      nir_opt_algebraic_late(f->shader);
      nir_opt_dce(f->shader);
   }
   f->res = find_intr(f->shader, nir_intrinsic_store_global, 0)->src[0].ssa;
}

static void
run_one(struct form *f, uint64_t a, uint64_t b, uint64_t c, const char *want_text)
{
   struct ev e = { 0 };
   unsigned bits = reg_bits(f->reg[0]);
   uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1, got, want = 0;
   bool want_nan = !strcmp(want_text, "nan"), want_zero = !strcmp(want_text, "zero"), ok;

   e.in[REG_WORDS_A] = (uint32_t)a;
   e.in[REG_WORDS_A + 1] = (uint32_t)(a >> 32);
   e.in[REG_WORDS_B] = (uint32_t)b;
   e.in[REG_WORDS_B + 1] = (uint32_t)(b >> 32);
   e.in[REG_WORDS_C] = (uint32_t)c;
   e.in[REG_WORDS_C + 1] = (uint32_t)(c >> 32);
   e.shader = f->shader;
   got = ev_def(&e, f->res) & mask;
   if (!want_nan && !want_zero)
      want = strtoull(want_text, NULL, 16) & mask;
   if (want_zero)
      ok = !e.bad && (got & (mask >> 1)) == 0; /* a zero of either sign */
   else
      ok = !e.bad && (want_nan ? is_nan_of(f->reg[0], got) : got == want);
   f->cases++;
   if (!ok && e.bad && getenv("PTX_FORM_DUMP") && !f->shown)
      nir_print_shader(f->shader, stdout);
   if (!ok) {
      f->bad++;
      if (f->shown++ < MAX_SHOWN)
         printf("# %s: a=%llx b=%llx c=%llx got %llx want %s%s\n", f->id, (unsigned long long)a, (unsigned long long)b,
                (unsigned long long)c, (unsigned long long)got, want_text, e.bad ? " (the value cannot be computed)" : "");
   }
}

static struct form *
find_form(struct form *forms, unsigned n, const char *id)
{
   for (unsigned i = 0; i < n; i++)
      if (!strcmp(forms[i].id, id))
         return &forms[i];
   return NULL;
}

static unsigned
split_tabs(char *line, char *fields[], unsigned max)
{
   unsigned n = 0;
   char *p = line;

   while (n < max) {
      fields[n++] = p;
      p = strchr(p, '\t');
      if (!p)
         break;
      *p++ = 0;
   }
   return n;
}

static void
report(struct form *forms, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      struct form *f = &forms[i];
      char name[200];

      if (f->accepted) {
         snprintf(name, sizeof(name), "%s is the exact result for every case", f->id);
         check(f->bad == 0, name, "%u of %u cases are wrong", f->bad, f->cases);
      }
      printf("# FORM %s %s cases %u wrong %u%s%s\n", f->id, f->accepted ? "accepted" : "refused", f->cases, f->bad,
             f->accepted ? "" : " why ", f->accepted ? "" : f->why);
      if (f->mem)
         ralloc_free(f->mem);
   }
}

struct line_stats {
   unsigned lines, malformed, over_limit;
};

/* One line of the file: a form (F) or a case (C) of a form that was declared before it.  False for a line that is neither. */
static bool
read_line(struct form *forms, unsigned *n, char *line, char *fields[], bool *over_limit)
{
   unsigned nf = split_tabs(line, fields, FIELDS_MAX);
   struct form *f;

   if (line[0] == 'F' && nf == 7) {
      if (*n >= FORMS_MAX) {
         *over_limit = true;
         return false;
      }
      f = &forms[(*n)++];
      snprintf(f->id, sizeof(f->id), "%s", fields[1]);
      snprintf(f->insn, sizeof(f->insn), "%s", fields[2]);
      for (unsigned i = 0; i < 4; i++)
         snprintf(f->reg[i], sizeof(f->reg[i]), "%s", fields[3 + i]);
      build_form(f);
      return true;
   }
   if (line[0] != 'C' || nf != 6)
      return false;
   f = find_form(forms, *n, fields[1]);
   if (!f)
      return false;
   if (f->accepted)
      run_one(f, strtoull(fields[2], NULL, 16), strtoull(fields[3], NULL, 16), strtoull(fields[4], NULL, 16), fields[5]);
   else
      f->cases++;
   return true;
}

void
run_formcheck(void)
{
   const char *path = getenv("PTX_FORM_CASES");
   static struct form forms[FORMS_MAX];
   unsigned n = 0;
   char line[LINE_MAX_BYTES], *fields[FIELDS_MAX];
   struct line_stats stats = { 0, 0, 0 };
   FILE *file;

   if (!path || !*path)
      return;
   file = fopen(path, "r");
   if (!file) {
      check(false, "the cases of the forms can be read", "%s is not readable", path);
      return;
   }
   memset(forms, 0, sizeof(forms));
   while (fgets(line, sizeof(line), file)) {
      line[strcspn(line, "\n")] = 0;
      if (line[0] == 0)
         continue;
      stats.lines++;
      bool over_limit = false;

      if (!read_line(forms, &n, line, fields, &over_limit)) {
         stats.malformed++;
         stats.over_limit += over_limit;
      }
   }
   /* a read error is no end of the file: the lines after it were not checked */
   check(!ferror(file), "the cases of the forms were read to the end", "the read of %s failed after %u lines", path, stats.lines);
   fclose(file);
   check(stats.malformed == 0, "every line of the cases of the forms is a form or a case of a form",
         "%u of %u lines are not (no F record for the case, the wrong number of fields, or more than %u forms: %u of them)",
         stats.malformed, stats.lines, (unsigned)FORMS_MAX, stats.over_limit);
   check(n > 0, "the cases of the forms hold a form", "no F record");
   report(forms, n);
}
