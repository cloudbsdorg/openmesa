/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/tree.c: the parser test of libnvptx: the limits of the tree and the required directives.
 */

#include "parse_test.h"

/*
 * The tree of a module has a size.
 *
 * The limits above count the statements of one function and the operands
 * of the module.  The nodes of the tree of the whole module are counted
 * as well: a module with more functions, more module declarations or more
 * parameters than the budget is refused with a named error, before the
 * node that would pass the budget is allocated.
 */

/*
 * Check that a generated module is refused with the named error.
 *
 * The parse runs under the alarm of parse_text_timed, so that a parser
 * that loops on the module fails the case instead of waiting forever.
 */
static void
check_refused_generated(const char *name, const char *text, size_t len,
                        const char *msg)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text_timed(ctx, text, len, &diag);

   if (m) {
      check(false, name, "expected the error '%s', but the parse succeeded",
            msg);
   } else {
      check(strcmp(diag.msg, msg) == 0, name, "expected '%s', got '%s' at %u:%u",
            msg, diag.msg, diag.line, diag.col);
   }

   ralloc_free(ctx);
}

/* Check that a generated module is read. */
static void
check_parsed_generated(const char *name, const char *text, size_t len)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text_timed(ctx, text, len, &diag);

   check(m != NULL, name, "%s at %u:%u", diag.msg, diag.line, diag.col);

   ralloc_free(ctx);
}

static void
test_module_nodes(void)
{
   char expect[128];
   size_t len = 0;
   char *text;

   snprintf(expect, sizeof(expect), "the module holds more than %u nodes",
            PTX_MAX_MODULE_NODES);

   /* A module with as many functions as the budget holds is read. */
   text = module_generated(MODULE_FUNCTIONS, PTX_MAX_MODULE_NODES, &len);
   if (!text) {
      check(false, "the module with the functions at the budget is read",
            "cannot build the module");
   } else {
      check_parsed_generated("the module with the functions at the budget is "
                             "read",
                             text, len);
      free(text);
   }

   /* One function more: the module is refused. */
   text = module_generated(MODULE_FUNCTIONS, PTX_MAX_MODULE_NODES + 1, &len);
   if (!text) {
      check(false, "the module with one function too many is refused",
            "cannot build the module");
   } else {
      check_refused_generated("the module with one function too many is "
                              "refused",
                              text, len, expect);
      free(text);
   }

   /* One module declaration more: the module is refused. */
   text = module_generated(MODULE_DECLS, PTX_MAX_MODULE_NODES + 1, &len);
   if (!text) {
      check(false, "the module with one declaration too many is refused",
            "cannot build the module");
   } else {
      check_refused_generated("the module with one declaration too many is "
                              "refused",
                              text, len, expect);
      free(text);
   }

   /* One parameter more in one function: the module is refused. */
   text = module_generated(MODULE_PARAMS, PTX_MAX_MODULE_NODES + 1, &len);
   if (!text) {
      check(false, "the module with one parameter too many is refused",
            "cannot build the module");
   } else {
      check_refused_generated("the module with one parameter too many is "
                              "refused",
                              text, len, expect);
      free(text);
   }
}

/*
 * The tree of a module has a size.
 *
 * A module that holds more statements than the limit, or more operands
 * than the limit, is refused with a named error.
 */
static void
test_tree_limits(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   char expect[128];
   size_t size;
   size_t used;
   char *text;
   unsigned i;

   /* A function with one statement too many. */
   size = 1024 * 1024;
   text = malloc(size);
   if (!text) {
      check(false, "the module with too many statements is refused",
            "cannot build the module");
      ralloc_free(ctx);
      return;
   }

   used = module_header(text, size);
   used += (size_t)snprintf(text + used, size - used, ".visible .entry k()\n{\n");
   for (i = 0; i <= PTX_MAX_STMTS_PER_FUNC; i++)
      used += (size_t)snprintf(text + used, size - used, "\tret;\n");
   used += (size_t)snprintf(text + used, size - used, "}\n");

   snprintf(expect, sizeof(expect),
            "the function holds more than %u statements",
            PTX_MAX_STMTS_PER_FUNC);
   m = parse_text(ctx, text, used, &diag);
   if (m) {
      check(false, "the module with too many statements is refused",
            "the parse succeeded");
   } else {
      check(strcmp(diag.msg, expect) == 0,
            "the module with too many statements is refused",
            "expected '%s', got '%s' at %u:%u", expect, diag.msg, diag.line,
            diag.col);
   }
   free(text);

   /* A module with one operand too many. */
   size = 16 * 1024 * 1024;
   text = malloc(size);
   if (!text) {
      check(false, "the module with too many operands is refused",
            "cannot build the module");
      ralloc_free(ctx);
      return;
   }

   used = module_header(text, size);
   /*
    * Every instruction holds eight operands, so the module reaches the
    * limit in an eighth of the statements the limit of the statements
    * allows.
    */
   for (i = 0; i < PTX_MAX_OPERANDS_PER_MODULE / 8 + 1; i++) {
      used += (size_t)snprintf(text + used, size - used,
                               ".visible .entry k%u()\n{\n"
                               "\tadd.s64 %%r1, %%r2, %%r3, %%r4, %%r5, "
                               "%%r6, %%r7, %%r8;\n}\n",
                               i);
   }

   snprintf(expect, sizeof(expect),
            "the module holds more than %u operands",
            PTX_MAX_OPERANDS_PER_MODULE);
   m = parse_text(ctx, text, used, &diag);
   if (m) {
      check(false, "the module with too many operands is refused",
            "the parse succeeded");
   } else {
      check(strcmp(diag.msg, expect) == 0,
            "the module with too many operands is refused",
            "expected '%s', got '%s' at %u:%u", expect, diag.msg, diag.line,
            diag.col);
   }
   free(text);

   ralloc_free(ctx);
}

/*
 * The lists of the module copy their elements when they grow, and every
 * list of the tree is counted: the body of a function and the list of its
 * parameters as well as the lists of the module scope.
 */
static void
test_list_copies(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   char *text;
   size_t size = 64 * 1024;
   size_t used;
   unsigned i;

   /* A function with a body of five thousand statements. */
   text = malloc(size);
   if (!text) {
      check(false, "the copies of the body are counted",
            "cannot build the module");
      ralloc_free(ctx);
      return;
   }

   used = (size_t)snprintf(text, size,
                           ".version 9.0\n.target sm_120\n.address_size 64\n"
                           ".visible .entry k()\n{\n");
   for (i = 0; i < 5000; i++)
      used += (size_t)snprintf(text + used, size - used, "\tret;\n");
   used += (size_t)snprintf(text + used, size - used, "}\n");

   m = parse_text(ctx, text, used, &diag);
   if (!m) {
      check(false, "the copies of the body are counted",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
   } else {
      check(m->list_copies >= 5000,
            "the copies of the body are counted",
            "expected at least 5000 copies, got %llu",
            (unsigned long long)m->list_copies);
   }
   free(text);

   /* A function with five hundred parameters. */
   text = malloc(size);
   if (!text) {
      check(false, "the copies of the parameter list are counted",
            "cannot build the module");
      ralloc_free(ctx);
      return;
   }

   used = (size_t)snprintf(text, size,
                           ".version 9.0\n.target sm_120\n.address_size 64\n"
                           ".visible .entry k(");
   for (i = 0; i < 500; i++)
      used += (size_t)snprintf(text + used, size - used,
                               "%s.param .u32 p%u", i ? ", " : "", i);
   used += (size_t)snprintf(text + used, size - used, ")\n{\n\tret;\n}\n");

   m = parse_text(ctx, text, used, &diag);
   if (!m) {
      check(false, "the copies of the parameter list are counted",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
   } else {
      check(m->list_copies >= 500,
            "the copies of the parameter list are counted",
            "expected at least 500 copies, got %llu",
            (unsigned long long)m->list_copies);
   }
   free(text);

   ralloc_free(ctx);
}

/*
 * A module names its version and its target: without them it is not a
 * module.
 */
static void
test_required_directives(void)
{
   check_refused("error: a module without a .version",
                 ".target sm_120\n",
                 "the module has no .version directive", 2, 1);

   check_refused("error: a module without a .target",
                 ".version 9.0\n",
                 "the module has no .target directive", 2, 1);
}

void
run_tree(void)
{
   test_tree_limits();
   test_module_nodes();
   test_list_copies();
   test_required_directives();
}
