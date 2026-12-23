/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/scope_util.c: the parser test of libnvptx: the helpers the tests of
 * scopes and of scoped modifiers share (a module to parse, a text to check
 * for what it prints), and the generated modules of the tests of limits.
 */

#include "parse_test.h"

/* The module of the text, or NULL with the failure checked and reported. */
struct ptx_module *
parse_scope_module(void *ctx, const char *source, size_t len, const char *what)
{
   struct ptx_diag diag = { 0 };
   struct ptx_module *m = parse_text(ctx, source, len, &diag);

   check(m != NULL, what, "%s at %u:%u", m ? "" : diag.msg, diag.line,
         diag.col);
   return m;
}

/* The module of the text with its arena; NULL, the arena freed, on a failure. */
struct ptx_module *
open_scope_module(void **ctx, const char *source, size_t len, const char *what)
{
   struct ptx_module *m;

   *ctx = ralloc_context(NULL);
   m = parse_scope_module(*ctx, source, len, what);
   if (!m)
      ralloc_free(*ctx);
   return m;
}

/* The text the printer writes holds every needle, and it parses again. */
void
check_printed(const struct ptx_module *m, const char *source, size_t len,
              const char *const *needles, unsigned nneedles, const char *what)
{
   char *text = NULL;
   size_t used = 0;
   bool all = true;
   unsigned i;

   print_to_string(m, &text, &used);
   for (i = 0; i < nneedles; i++)
      all = all && text && strstr(text, needles[i]);
   check(all, what, "got '%s'", text ? text : "");
   free(text);
   check_round_trip(what, source, len);
}

/*
 * The header of a generated module: the version, the target and the
 * address size.  Every generated module starts with it, so that the tests
 * do not repeat it.
 */
size_t
module_header(char *text, size_t size)
{
   return (size_t)snprintf(text, size,
                           ".version 9.0\n.target sm_120\n.address_size 64\n");
}

/*
 * A generated module: the header, then the body that the kind names.
 *
 * The count is the number of scopes, of functions, of declarations or of
 * parameters that the module holds.
 */
char *
module_generated(enum module_kind kind, unsigned count, size_t *used_out)
{
   size_t size = 1024 + (size_t)count * 40;
   char *text = malloc(size);
   size_t used = 0;
   unsigned i;

   if (!text)
      return NULL;

   used = module_header(text, size);

   switch (kind) {
   case MODULE_SCOPES:
      used += (size_t)snprintf(text + used, size - used,
                               ".visible .entry k()\n{\n");
      for (i = 0; i < count; i++)
         used += (size_t)snprintf(text + used, size - used, "{\n");
      used += (size_t)snprintf(text + used, size - used, "\tret;\n");
      for (i = 0; i < count; i++)
         used += (size_t)snprintf(text + used, size - used, "}\n");
      used += (size_t)snprintf(text + used, size - used, "}\n");
      break;

   case MODULE_FUNCTIONS:
      for (i = 0; i < count; i++)
         used += (size_t)snprintf(text + used, size - used,
                                  ".visible .entry f%u()\n{\n}\n", i);
      break;

   case MODULE_DECLS:
      for (i = 0; i < count; i++)
         used += (size_t)snprintf(text + used, size - used, ".global .b8 g%u;\n",
                                  i);
      break;

   case MODULE_PARAMS:
      used += (size_t)snprintf(text + used, size - used, ".visible .entry k(\n");
      for (i = 0; i < count; i++)
         used += (size_t)snprintf(text + used, size - used, ".param .u64 p%u%s",
                                  i, i + 1 == count ? "\n" : ",\n");
      used += (size_t)snprintf(text + used, size - used, ")\n{\n\tret;\n}\n");
      break;
   }

   *used_out = used;
   return text;
}
