/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/ops.c: the instruction forms of a module (frontend/ops.c).
 *
 * The list holds each form once, in the order of its first use, with the
 * count of its uses.  A module of many distinct forms must cost a lookup per
 * instruction, not a scan of the forms found so far.
 */

#include "parse_test.h"

#include <time.h>

/*
 * The distinct forms of the scale test: below the statements of one function
 * that the parser takes (65536), and enough that a scan of the forms found so
 * far per instruction (N*N/2 compares) takes seconds.
 */
#define OPS_SCALE_FORMS 60000u
/*
 * What the collection of them may take, in CPU time (a loaded machine does not
 * count against it): the table needs a few milliseconds, the scan of the forms
 * so far takes about ten seconds at this size.
 */
#define OPS_SCALE_BUDGET_MS 2000
#define MS_PER_SECOND 1000
#define NS_PER_MS 1000000
/* The room of one statement of the module of the test, in bytes of text. */
#define OPS_STMT_TEXT 24

static const char ops_header[] =
   ".version 9.0\n.target sm_120\n.address_size 64\n.visible .entry k()\n{\n"
   "\t.reg .b32 %r<2>;\n";

/* The module of OPS_SCALE_FORMS opcodes, each in one statement. */
static char *
scale_module(void *ctx, size_t *len)
{
   size_t cap = sizeof(ops_header) + OPS_SCALE_FORMS * OPS_STMT_TEXT, n;
   char *text = ralloc_size(ctx, cap);
   unsigned i;

   n = (size_t)snprintf(text, cap, "%s", ops_header);
   for (i = 0; i < OPS_SCALE_FORMS; i++)
      n += (size_t)snprintf(text + n, cap - n, "\top%u.u32 %%r1;\n", i);
   n += (size_t)snprintf(text + n, cap - n, "\tret;\n}\n");
   *len = n;
   return text;
}

static void
test_ops_scale(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   size_t len;
   char *text = scale_module(ctx, &len);
   struct ptx_module *m = parse_text(ctx, text, len, &diag);
   struct ptx_op_list *list;
   struct timespec t0, t1;
   long ms;
   unsigned i, bad = 0;

   check(m != NULL, "the module of many distinct forms parses", "%s",
         m ? "" : diag.msg);
   if (!m) {
      ralloc_free(ctx);
      return;
   }

   clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t0);
   list = ptx_ops_collect(ctx, m);
   clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t1);
   ms = (long)(t1.tv_sec - t0.tv_sec) * MS_PER_SECOND +
        (t1.tv_nsec - t0.tv_nsec) / NS_PER_MS;

   check(list->nforms == OPS_SCALE_FORMS + 1, "every distinct form is listed "
         "once (the forms and the ret)", "%u forms", list->nforms);
   for (i = 0; i < OPS_SCALE_FORMS && i < list->nforms; i++) {
      char want[32];

      snprintf(want, sizeof(want), "op%u.u32", i);
      if (strcmp(list->forms[i].name, want) || list->forms[i].count != 1)
         bad++;
   }
   check(bad == 0, "the forms stay in the order of their first use", "%u "
         "forms are wrong", bad);
   check(ms < OPS_SCALE_BUDGET_MS, "the forms of a large module are found "
         "without a scan per instruction", "%ld ms for %u forms", ms,
         OPS_SCALE_FORMS);
   ralloc_free(ctx);
}

/* A form used more than once is listed once, with its count and first line. */
static void
test_ops_counts(void)
{
   static const char body[] =
      ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
      "\tmov.u32 %r1, 1;\n\tadd.u32 %r1, %r1, 1;\n\tmov.u32 %r1, 2;\n"
      "\t{\n\tmov.u32 %r1, 3;\n\t}\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char text[256];
   struct ptx_module *m;
   struct ptx_op_list *list;

   snprintf(text, sizeof(text), ".version 9.0\n.target sm_120\n"
            ".address_size 64\n%s", body);
   m = parse_text(ctx, text, strlen(text), &diag);
   check(m != NULL, "the module with a repeated form parses", "%s", diag.msg);
   if (m) {
      list = ptx_ops_collect(ctx, m);
      check(list->nforms == 3 && !strcmp(list->forms[0].name, "mov.u32") &&
               list->forms[0].count == 3 &&
               !strcmp(list->forms[1].name, "add.u32") &&
               list->forms[1].count == 1 &&
               !strcmp(list->forms[2].name, "ret"),
            "a repeated form is listed once, in a scope too, with its count",
            "%u forms", list->nforms);
   }
   ralloc_free(ctx);
}

void
run_ops(void)
{
   test_ops_counts();
   test_ops_scale();
}
