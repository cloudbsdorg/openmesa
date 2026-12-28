/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/scopes.c: the parser test of libnvptx: unsized arrays, lookahead
 * errors, scopes that start with a digit and the scope depth.
 */

#include "parse_test.h"

/*
 * An array may have no size at all: the CUDA "extern __shared__" produces
 * ".extern .shared .align 16 .b8 smem[];", whose size is set at launch or at
 * link time.
 */
static void
test_unsized_array(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   char *text = NULL;
   size_t len = 0;
   static const char source[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".extern .shared .align 16 .b8 smem[];\n";

   m = parse_text(ctx, source, sizeof(source) - 1, &diag);
   if (!m) {
      check(false, "the module with the unsized array parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }
   check(true, "the module with the unsized array parses", "");

   check(m->ndecls == 1, "the unsized array is a module scope declaration",
         "got %u declarations", m->ndecls);
   if (m->ndecls == 1) {
      const struct ptx_decl *d = &m->decls[0];

      check(d->space == PTX_SPACE_SHARED, "the unsized array is shared",
            "got the space %u", (unsigned)d->space);
      check(d->align == 16, "the unsized array keeps its alignment",
            "got %u", d->align);
      check(d->unsized, "the unsized array has no size of its own", "");
      check(d->count == 0, "the unsized array has no element count",
            "got %u", d->count);
   }

   /* The printer writes the linkage and the empty marks back: the canonical
    * text of this module is the source itself.
    */
   print_to_string(m, &text, &len);
   check(len == sizeof(source) - 1 && memcmp(text, source, len) == 0,
         "the unsized array is printed back the way it was written",
         "got '%s'", text ? text : "");
   free(text);

   check_round_trip("the round trip of the unsized array", source,
                    sizeof(source) - 1);

   ralloc_free(ctx);
}

/*
 * The Review-open items of commit 355d79ed243 (Track #2426).
 */

/*
 * A lexical error must stop the parser.
 *
 * The lexer failed: no token comes any more.  A loop that reads the token
 * again without moving past it would run forever, so every loop that reads
 * a token stops when the token does not come.  Each case below is one of
 * the loops of the parser, and each one must be refused with the error of
 * the lexer.
 */
static void
test_lookahead_errors(void)
{
   /* The linkage loop of a module scope declaration. */
   check_refused("error: a hash after .visible",
                 ".version 9.0\n.visible #\n",
                 "unexpected character '#'", 2, 10);

   /* The same loop, with a second linkage word. */
   check_refused("error: a hash after two linkage words",
                 ".version 9.0\n.visible .visible #\n",
                 "unexpected character '#'", 2, 19);

   /* The loop that reads the numbers of a .loc line. */
   check_refused("error: a hash after the number of a .loc",
                 ".version 9.0\n.target sm_120\n.loc 1 #\n",
                 "unexpected character '#'", 3, 8);

   /* The loop that reads the attributes of a declaration. */
   check_refused("error: a hash after the type of a declaration",
                 ".version 9.0\n.target sm_120\n.shared .b32 #\n",
                 "unexpected character '#'", 3, 14);

   /* The loop that reads the list of the parameters. */
   check_refused("error: a hash after a comma in a parameter list",
                 ".version 9.0\n.target sm_120\n"
                 ".visible .entry f(.param .b32 a, #)\n{\n}\n",
                 "unexpected character '#'", 3, 34);

   /* The loop that reads the elements of a vector. */
   check_refused("error: a hash after a comma in a vector",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tmov.v2.b32 {%r1, #};\n}\n",
                 "unexpected character '#'", 5, 19);

   /* The loop that reads the modifiers of an instruction. */
   check_refused("error: a hash after a modifier",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tld.global #\n}\n",
                 "unexpected character '#'", 5, 12);

   /* The loop that reads the list of the targets. */
   check_refused("error: a hash after a comma in the target list",
                 ".version 9.0\n.target sm_120, #\n",
                 "unexpected character '#'", 2, 17);

   /* The loop that reads the numbers of a performance directive. */
   check_refused("error: a hash after a comma in .maxntid",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\t.maxntid 1, #\n}\n",
                 "unexpected character '#'", 5, 14);
}

/*
 * A scope that starts with a digit: the prefetch sizes of ld and cp.async
 * ("L2::64B", "L2::128B", "L2::256B"; PTX ISA).
 */
static void
test_scope_digit(void)
{
   static const char source[] =
      SCOPE_MODULE_HEAD
      "\tld.global.L2::256B.v4.b32 {%r1, %r2, %r3, %r4}, [p0];\n"
      "\tret;\n"
      "}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_module *m =
      parse_scope_module(ctx, source, sizeof(source) - 1,
                         "the module with a scope that starts with a digit "
                         "parses");
   const struct ptx_insn *insn;
   char *text = NULL;
   size_t len = 0;

   if (!m) {
      ralloc_free(ctx);
      return;
   }

   insn = find_insn_nth(m, "ld", 0);
   check(insn && insn->nmodifiers == 4 &&
         !strcmp(insn->modifiers[1], "L2::256B") &&
         !strcmp(insn->modifiers[2], "v4"),
         "ld.global.L2::256B.v4.b32 keeps the prefetch size whole",
         "got %u modifiers", insn ? insn->nmodifiers : 0);

   print_to_string(m, &text, &len);
   check(text && strstr(text, "ld.global.L2::256B.v4.b32"),
         "the printer writes the prefetch size back", "got '%s'",
         text ? text : "");
   free(text);
   check_round_trip("the round trip of a scope that starts with a digit",
                    source, sizeof(source) - 1);
   ralloc_free(ctx);
}

/*
 * The scopes of a body are nested a little.
 *
 * The parser reads a nested scope with a recursive call, so the depth of
 * the nesting is the depth of the C stack that the parse uses.  A module
 * that opens more scopes than the limit is refused with a named error
 * before the stack is used, and a module that opens exactly as many as the
 * limit is read.
 */
static void
test_scope_depth(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   char expect[128];
   size_t used = 0;
   char *text;

   /* A body with the scopes at the limit. */
   text = module_generated(MODULE_SCOPES, PTX_MAX_SCOPE_DEPTH, &used);
   if (!text) {
      check(false, "the module with the scopes at the limit is read",
            "cannot build the module");
      ralloc_free(ctx);
      return;
   }

   m = parse_text_timed(ctx, text, used, &diag);
   check(m != NULL, "the module with the scopes at the limit is read",
         "%s at %u:%u", diag.msg, diag.line, diag.col);
   free(text);

   /* One scope more: the parse must be refused, not crash. */
   text = module_generated(MODULE_SCOPES, PTX_MAX_SCOPE_DEPTH + 1, &used);
   if (!text) {
      check(false, "the module with one scope too many is refused",
            "cannot build the module");
      ralloc_free(ctx);
      return;
   }

   snprintf(expect, sizeof(expect), "the scopes are nested more than %u deep",
            PTX_MAX_SCOPE_DEPTH);
   m = parse_text_timed(ctx, text, used, &diag);
   if (m) {
      check(false, "the module with one scope too many is refused",
            "the parse succeeded");
   } else {
      /*
       * The scope that is one too many stands on the line after the last
       * scope that the limit allows: the body opens on the fifth line and
       * every scope opens on a line of its own.
       */
      check(strcmp(diag.msg, expect) == 0 &&
            diag.line == 5 + PTX_MAX_SCOPE_DEPTH + 1 && diag.col == 1,
            "the module with one scope too many is refused",
            "expected '%s' at %u:1, got '%s' at %u:%u", expect,
            5 + PTX_MAX_SCOPE_DEPTH + 1, diag.msg, diag.line, diag.col);
   }

   free(text);
   ralloc_free(ctx);
}

void
run_scopes(void)
{
   test_unsized_array();
   test_lookahead_errors();
   test_scope_digit();
   test_scope_depth();
}
