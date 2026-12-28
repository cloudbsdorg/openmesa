/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/namelist.c: the parser test of libnvptx: a declaration of a list of
 * names ("a, b, c;", PTX ISA, variable declarations) and the registers that are
 * named without a '%' (clang's inline asm: ".reg .b8 b0, b1;" and then b0).
 */

#include "parse_test.h"

static const char list_source[] =
   ".version 9.0\n.target sm_90\n.address_size 64\n"
   ".global .u32 ga, gb = 5, gc[2];\n"
   ".visible .entry k()\n{\n"
   "\t.reg .b32 %r<3>;\n\t.reg .b32 a, c<2>;\n\t.reg .b8 b0, b1, b2, b3;\n"
   "\tmov.b32 {b0, b1, b2, b3}, %r1;\n"
   "\tld.global.b32 %r2, [b0];\n"
   "\t{ .reg .b8 q0; mov.b32 %r2, {q0, b1, b2, b3}; }\n"
   "\tld.global.b32 %r2, [q0];\n"
   "\tmov.b32 a, c1;\n"
   "}\n";

static void
test_name_lists(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text(ctx, list_source, sizeof(list_source) - 1, &diag);
   const struct ptx_insn *pack, *outer;

   check(m != NULL, "a module with lists of names parses", "%s at %u:%u", diag.msg, diag.line, diag.col);
   if (!m) {
      ralloc_free(ctx);
      return;
   }
   check(m->ndecls == 3 && !strcmp(m->decls[0].name, "ga") && !strcmp(m->decls[1].name, "gb") &&
            !strcmp(m->decls[2].name, "gc"),
         "a list of module names is one declaration for each", "got %u declarations", m->ndecls);
   check(m->decls[1].has_init && m->decls[1].ninit == 1 && m->decls[2].count == 2 && !m->decls[0].has_init,
         "each name of a list has its own size and initializer", "");

   pack = find_insn_nth(m, "mov", 0);
   check(pack && pack->operands[0].kind == PTX_OPERAND_VECTOR && pack->operands[0].nelems == 4 &&
            pack->operands[0].elems[3].kind == PTX_OPERAND_REG && !strcmp(pack->operands[0].elems[3].name, "b3"),
         "a register named without a % is a register where it is in scope", "");
   outer = find_insn_nth(m, "ld", 0);
   check(outer && outer->operands[1].base->kind == PTX_OPERAND_REG,
         "the base of an address that names such a register is a register", "");
   outer = find_insn_nth(m, "ld", 1);
   check(outer && outer->operands[1].base->kind == PTX_OPERAND_SYMBOL,
         "the name of a register of a closed scope is a symbol again", "");
   outer = find_insn_nth(m, "mov", 1);
   check(outer && outer->operands[0].kind == PTX_OPERAND_REG && outer->operands[1].kind == PTX_OPERAND_REG &&
            !strcmp(outer->operands[1].name, "c1"),
         "c<2> names the registers c0 and c1", "");
   ralloc_free(ctx);
}

void
run_namelist(void)
{
   test_name_lists();
   check_error("a list of names with a name missing",
               ".version 9.0\n.target sm_90\n.address_size 64\n.visible .entry k()\n{\n.reg .b32 a, ;\n}\n",
               "expected a name", 6, 14);
   check_error("a list of names with no end",
               ".version 9.0\n.target sm_90\n.address_size 64\n.global .u32 a, b\n",
               "expected ';'", 5, 1);
}
