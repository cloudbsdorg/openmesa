/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/modifiers.c: the parser test of libnvptx: the scopes inside a
 * modifier ("L1::no_allocate", "shared::cluster") and the address of a
 * tensor instruction.
 */

#include "parse_test.h"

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

void
run_modifiers(void)
{
   test_scope_modifiers();
   test_tensor_address();
}
