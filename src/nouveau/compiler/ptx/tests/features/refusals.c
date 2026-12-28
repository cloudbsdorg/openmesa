/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/refusals.c: the feature test of libnvptx: the helpers that check a
 * refusal: of a module, of one instruction, a table of them or rows of text.
 */

#include "features_test.h"

/* The module of the text is refused, by the parser, the build or the lowering. */
void
refused(const char *name, const char *body, const char *entry, const char *msg)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, body, entry, NULL, &diag);

   check(s == NULL && strstr(diag.msg, msg) != NULL, name,
         "expected '%s', got '%s'", msg, s ? "a shader" : diag.msg);
   ralloc_free(ctx);
}

/* A row of text "first<TAB>second<TAB>third" cut into its three parts; false when it has no two tabs. */
static bool
split_row(char *row, char **second, char **third)
{
   *second = strchr(row, '\t');
   *third = *second ? strchr(*second + 1, '\t') : NULL;
   if (!*third)
      return false;
   *(*second)++ = '\0';
   *(*third)++ = '\0';
   return true;
}

/*
 * The refusals as rows of text: "name<TAB>instruction<TAB>message", one string
 * a row, in a module that also names the target.  A table of structs is a copy
 * of every other one to the detector of copies; a row of text is one token.
 */
void
refused_rows_on(const char *target, const char *const *rows, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      char *row = ralloc_strdup(NULL, rows[i]), *insn, *msg;

      if (split_row(row, &insn, &msg))
         refused_insn_on(target, row, insn, msg);
      else
         check(false, rows[i], "the row has no two tabs");
      ralloc_free(row);
   }
}

void
refused_rows(const char *const *rows, unsigned n)
{
   refused_rows_on("", rows, n);
}

/* Rows "name<TAB>body<TAB>message" of whole kernels: the wrap builds the kernel of a body. */
void
refused_kernel_rows(char *(*wrap)(void *ctx, const char *body), const char *const *rows, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      char *row = ralloc_strdup(NULL, rows[i]), *body, *msg;

      if (split_row(row, &body, &msg))
         refused(row, wrap(row, body), "k", msg);
      else
         check(false, rows[i], "the row has no two tabs");
      ralloc_free(row);
   }
}

/* A table of refusals: each row is a kernel of one instruction. */
void
refused_table(const struct ptx_refusal *cases, unsigned n)
{
   for (unsigned i = 0; i < n; i++)
      refused_insn(cases[i].name, cases[i].insn, cases[i].msg);
}

/*
 * A refusal of a kernel of one instruction, with the registers the tests use,
 * in a module that also targets the given sm (a form that needs a newer
 * target is refused when the module names an older one).
 */
void
refused_insn_on(const char *target, const char *name, const char *insn, const char *msg)
{
   char *body = ralloc_asprintf(
      NULL, "%s\n.visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<5>;\n"
            "\t.reg .pred %%p<3>;\n\t.reg .f32 %%f<3>;\n\t.reg .b64 %%q<3>;\n"
            "\t%s\n\tret;\n}\n", target, insn);

   refused(name, body, "k", msg);
   ralloc_free(body);
}

/* A refusal of a kernel of one instruction, with the registers the tests use. */
void
refused_insn(const char *name, const char *insn, const char *msg)
{
   refused_insn_on("", name, insn, msg);
}
