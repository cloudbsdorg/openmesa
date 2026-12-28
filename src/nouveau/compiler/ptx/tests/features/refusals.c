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

/*
 * The refusals as rows of text: "name<TAB>instruction<TAB>message", one string
 * a row.  A table of structs is a copy of every other one to the detector of
 * copies; a row of text is one token.
 */
void
refused_rows(const char *const *rows, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      char *row = ralloc_strdup(NULL, rows[i]);
      char *insn = strchr(row, '\t');
      char *msg = insn ? strchr(insn + 1, '\t') : NULL;

      check(msg != NULL, rows[i], "the row has no two tabs");
      if (msg) {
         *insn++ = '\0';
         *msg++ = '\0';
         refused_insn(row, insn, msg);
      }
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

/* A refusal of a kernel of one instruction, with the registers the tests use. */
void
refused_insn(const char *name, const char *insn, const char *msg)
{
   char *body = ralloc_asprintf(
      NULL, ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<5>;\n"
            "\t.reg .pred %%p<3>;\n\t.reg .f32 %%f<3>;\n\t.reg .b64 %%q<3>;\n"
            "\t%s\n\tret;\n}\n", insn);

   refused(name, body, "k", msg);
   ralloc_free(body);
}
