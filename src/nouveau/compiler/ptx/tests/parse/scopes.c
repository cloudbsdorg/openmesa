/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/scopes.c: the parser test of libnvptx: unsized arrays, lookahead errors, scope modifiers and the scope depth.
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

/* The head of a module of one kernel with two pointers and four registers. */
#define SCOPE_MODULE_HEAD \
      ".version 9.0\n" \
      ".target sm_120\n" \
      ".address_size 64\n" \
      ".visible .entry k(\n" \
      ".param .u64 .ptr .align 1 p0,\n" \
      ".param .u64 .ptr .align 1 p1\n" \
      ")\n" \
      "{\n" \
      "\t.reg .b32 %r<5>;\n"

/* The module of the text, or NULL with the failure checked and reported. */
static struct ptx_module *
parse_scope_module(void *ctx, const char *source, size_t len, const char *what)
{
   struct ptx_diag diag = { 0 };
   struct ptx_module *m = parse_text(ctx, source, len, &diag);

   check(m != NULL, what, "%s at %u:%u", m ? "" : diag.msg, diag.line,
         diag.col);
   return m;
}

/* The module of the text with its arena; NULL, the arena freed, on a failure. */
static struct ptx_module *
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
static void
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
 * The address of a tensor instruction: "[tensorMap, {c0, c1}]" names the
 * tensor map and the coordinates (PTX ISA, cp.async.bulk.tensor).
 */
static void
test_tensor_address(void)
{
   static const char source[] =
      SCOPE_MODULE_HEAD
      "\tcp.async.bulk.tensor.2d.shared::cluster.global.tile "
      "[p0], [p1, {%r1, %r2}], [p0];\n"
      "\tcp.async.bulk.tensor.1d.shared::cluster.global.tile "
      "[p0], [p1+8, %r1], [p0];\n"
      "\tret;\n"
      "}\n";
   static const char *const needles[] = { "[p1, {%r1, %r2}]", "[p1+8, %r1]" };
   void *ctx;
   struct ptx_module *m = open_scope_module(&ctx, source, sizeof(source) - 1,
                                            "the module with tensor addresses "
                                            "parses");
   const struct ptx_insn *insn;

   if (!m)
      return;

   insn = find_insn_nth(m, "cp", 0);
   check(insn && insn->noperands == 3 &&
         insn->operands[1].kind == PTX_OPERAND_ADDRESS &&
         insn->operands[1].nelems == 1 &&
         insn->operands[1].elems[0].kind == PTX_OPERAND_VECTOR &&
         insn->operands[1].elems[0].nelems == 2 &&
         insn->operands[0].nelems == 0 && insn->operands[2].nelems == 0,
         "the address of a tensor map keeps its coordinates", "");
   insn = find_insn_nth(m, "cp", 1);
   check(insn && insn->operands[1].offset == 8 &&
         insn->operands[1].nelems == 1 &&
         insn->operands[1].elems[0].kind == PTX_OPERAND_REG,
         "an address with an offset keeps a register as its coordinates", "");
   check_printed(m, source, sizeof(source) - 1, needles, sizeof(needles) / sizeof(needles[0]),
                 "the printer writes the coordinates back");

   check_refused("error: coordinates in the address of a load",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tld.global.u32 %r1, [%rd1, %r2];\n}\n",
                 "expected ']'", 5, 26);
   /* The tensor instruction before it does not carry over to the next one. */
   check_refused("error: coordinates in a load that follows a tensor copy",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tcp.async.bulk.tensor.1d.shared::cluster.global.tile "
                 "[p0], [p1, %r1], [p0];\n"
                 "\tld.global.u32 %r1, [%rd1, %r2];\n}\n",
                 "expected ']'", 6, 26);
   check_refused("error: a tensor address nested in the coordinates",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tcp.async.bulk.tensor.1d.shared::cluster.global.tile "
                 "[p0], [p1, [p1, [p1, %r1]]], [p0];\n}\n",
                 "the coordinates of an address are a register or a vector",
                 5, 65);
   check_refused("error: an address in the coordinates takes no coordinates",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tcp.async.bulk.tensor.1d.shared::cluster.global.tile "
                 "[p0], [p1, {[p1, %r1]}], [p0];\n}\n",
                 "expected ']'", 5, 69);
   check_refused("error: a tensor address with a number as coordinates",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tcp.async.bulk.tensor.2d.shared::cluster.global.tile "
                 "[p0], [p1, 4], [p0];\n}\n",
                 "the coordinates of an address are a register or a vector",
                 5, 65);
   check_refused("error: a tensor address with a trailing comma",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tcp.async.bulk.tensor.2d.shared::cluster.global.tile "
                 "[p0], [p1, ], [p0];\n}\n",
                 "unexpected operand ']'", 5, 65);
   check_refused("error: a tensor address with a second coordinate operand",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tcp.async.bulk.tensor.2d.shared::cluster.global.tile "
                 "[p0], [p1, {%r1}, %r2], [p0];\n}\n",
                 "expected ']'", 5, 70);
   check_refused("error: a tensor address with an address as coordinates",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tcp.async.bulk.tensor.2d.shared::cluster.global.tile "
                 "[p0], [p1, [p0]], [p0];\n}\n",
                 "the coordinates of an address are a register or a vector",
                 5, 65);
   ralloc_free(ctx);
}

/*
 * The modifiers that carry a scope.
 *
 * PTX 8.x and 9.x write a scope inside a modifier: "ld.global.L1::
 * no_allocate", "cp.async.bulk.shared::cluster" and "mma.sync.aligned.
 * kind::mxf4".  The scope belongs to the word it stands in, and the
 * modifier is kept whole.
 */
static void
test_scope_modifiers(void)
{
   static const char source[] =
      SCOPE_MODULE_HEAD
      "\tld.global.L1::no_allocate.b32 %r1, [p0];\n"
      "\tcp.async.bulk.shared::cluster.global [p0], [p1];\n"
      "\tmma.sync.aligned.kind::mxf4.row.col.f32.b16 "
      "{%r1, %r2}, {%r3, %r4};\n"
      "\tret;\n"
      "}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_module *m =
      parse_scope_module(ctx, source, sizeof(source) - 1,
                         "the module with the scoped modifiers parses");
   const struct ptx_insn *insn;
   char *text = NULL;
   size_t len = 0;

   if (!m) {
      ralloc_free(ctx);
      return;
   }

   insn = find_insn_nth(m, "ld", 0);
   check(insn && insn->nmodifiers == 3 &&
         !strcmp(insn->modifiers[0], "global") &&
         !strcmp(insn->modifiers[1], "L1::no_allocate") &&
         !strcmp(insn->modifiers[2], "b32"),
         "ld.global.L1::no_allocate.b32 keeps the modifier whole",
         "got %u modifiers", insn ? insn->nmodifiers : 0);

   insn = find_insn_nth(m, "cp", 0);
   check(insn && insn->nmodifiers == 4 &&
         !strcmp(insn->modifiers[0], "async") &&
         !strcmp(insn->modifiers[1], "bulk") &&
         !strcmp(insn->modifiers[2], "shared::cluster") &&
         !strcmp(insn->modifiers[3], "global"),
         "cp.async.bulk.shared::cluster.global keeps the modifier whole",
         "got %u modifiers", insn ? insn->nmodifiers : 0);

   insn = find_insn_nth(m, "mma", 0);
   check(insn && insn->nmodifiers == 7 &&
         !strcmp(insn->modifiers[2], "kind::mxf4"),
         "mma.sync.aligned.kind::mxf4 keeps the modifier whole",
         "got %u modifiers", insn ? insn->nmodifiers : 0);

   /* The printer writes the scope back, and the text parses again. */
   print_to_string(m, &text, &len);
   check(text && strstr(text, "ld.global.L1::no_allocate.b32") &&
         strstr(text, "cp.async.bulk.shared::cluster.global") &&
         strstr(text, "mma.sync.aligned.kind::mxf4"),
         "the printer writes the scoped modifiers back", "got '%s'",
         text ? text : "");
   free(text);

   check_round_trip("the round trip of the scoped modifiers", source,
                    sizeof(source) - 1);

   /*
    * A scope that is not followed by a scope name is not a scope: the
    * word ends there and the error names it.
    */
   check_refused("error: a scope with no identifier after it",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tld.global.L1:: b32 %r1, [%rd1];\n}\n",
                 "a '::' in a modifier must be followed by a scope name: a word "
                 "that starts with a letter, a digit or an underscore",
                 5, 14);

   /*
    * The scope of a cache modifier is a word that may start with a digit
    * ("L2::128B"); one that is only a dot is not a scope.
    */
   check_refused("error: a cache modifier whose scope is a dot",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tld.global.L1::.b32 %r1, [%rd1];\n}\n",
                 "a '::' in a modifier must be followed by a scope name: a word "
                 "that starts with a letter, a digit or an underscore",
                 5, 14);

   /*
    * A "::" that follows no identifier of the word names no scope: there
    * is nothing to qualify.
    */
   check_refused("error: a modifier whose scope names nothing",
                 ".version 9.0\n.target sm_120\n.visible .entry k()\n"
                 "{\n\tld.::foo.b32 %r1, [%rd1];\n}\n",
                 "a '::' in a modifier must follow an identifier", 5, 5);

   ralloc_free(ctx);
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
   test_scope_modifiers();
   test_scope_digit();
   test_tensor_address();
   test_scope_depth();
}
