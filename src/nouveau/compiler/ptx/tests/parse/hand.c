/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/hand.c: the parser test of libnvptx: the hand written module and its parts.
 */

#include "parse_test.h"

/* The hand written cases of the parser. */
const char hand_func[] =
   ".version 9.0\n"
   ".target sm_120a\n"
   ".address_size 64\n"
   ".visible .func (.param .b32 %ret) foo(.param .u32 %in);\n"
   ".visible .entry bar(\n"
   ".param .u64 .ptr .align 1 p0\n"
   ")\n"
   "{\n"
   ".maxntid 256, 1, 1;\n"
   ".minnctapersm 2;\n"
   ".reg .v4 .b32 %v<4>;\n"
   "mov.b32 %r1, %r2;\n"
   "mov.v2.b32 {%r1, %r2}, {%r3, %r4};\n"
   "ld.global.b32 %r5, [p0+4];\n"
   "ld.global.b32 %r6, [%rd1+-8];\n"
   "mov.u32 %r7, 0x10;\n"
   "mov.u32 %r8, 0b1010;\n"
   "mov.u32 %r9, 017;\n"
   "mov.u32 %r12, 42U;\n"
   "mov.f64 %rd2, 0d3FF0000000000000;\n"
   "mov.f64 %rd3, 1.5;\n"
   "{\n"
   "mov.u32 %r10, 1;\n"
   "}\n"
   "mov.u32 %r11, _;\n"
   "}\n";

const char hand_loc[] =
   ".version 9.0\n"
   ".file 1 \"foo.cu\"\n"
   ".target sm_120\n"
   ".visible .entry k(\n"
   ".param .u32 p\n"
   ")\n"
   "{\n"
   ".loc 1 42 3\n"
   "mov.u32 %r1, 0;\n"
   "}\n";

/* The header of the hand written module. */
static void
test_hand_module(const struct ptx_module *m)
{
   check(m->ntargets == 1 && m->targets[0].sm == 120 &&
         m->targets[0].suffix == 'a',
         "hand: the target sm_120a keeps its suffix", "");

   check(m->nfuncs == 2, "hand: two functions", "got %u", m->nfuncs);
}

/* The first function of the hand written module, the .func. */
static void
test_hand_func_foo(const struct ptx_func *foo)
{
   check(!foo->is_entry && foo->linkage == PTX_LINKAGE_VISIBLE &&
         strcmp(foo->name, "foo") == 0,
         "hand: the first function is a visible .func named foo", "");
   check(foo->nret_params == 1 && foo->ret_params[0].type == PTX_TYPE_B32 &&
         strcmp(foo->ret_params[0].name, "%ret") == 0,
         "hand: the .func returns through a .b32 parameter", "");
   check(foo->nparams == 1 && foo->params[0].type == PTX_TYPE_U32,
         "hand: the .func takes one .u32 parameter", "");
   check(!foo->has_body, "hand: the .func is a prototype", "");
}

/* The second function of the hand written module, the .entry. */
static void
test_hand_func_bar(const struct ptx_func *bar)
{
   check(bar->is_entry && bar->linkage == PTX_LINKAGE_VISIBLE &&
         strcmp(bar->name, "bar") == 0,
         "hand: the second function is a visible .entry named bar", "");
   check(bar->nparams == 1 && bar->params[0].type == PTX_TYPE_U64 &&
         bar->params[0].is_ptr && bar->params[0].align == 1,
         "hand: the .entry takes a .u64 .ptr .align 1 parameter", "");
   check(bar->nmaxntid == 3 && bar->maxntid[0] == 256 &&
         bar->maxntid[1] == 1 && bar->maxntid[2] == 1,
         "hand: .maxntid 256, 1, 1", "");
   check(bar->minnctapersm == 2, "hand: .minnctapersm 2", "got %u",
         bar->minnctapersm);
}

/* The functions of the hand written module. */
static void
test_hand_funcs(const struct ptx_module *m)
{
   if (m->nfuncs == 2) {
      test_hand_func_foo(&m->funcs[0]);
      test_hand_func_bar(&m->funcs[1]);
   }
}

/* The .reg declaration of the hand written module. */
static void
test_hand_decl(const struct ptx_module *m)
{
   unsigned i;

   /* the .reg .v4 declaration */
   /* Time: O(n) Space: O(1) */
   for (i = 0; i < m->funcs[1].nstmts; i++) {
      const struct ptx_stmt *s = &m->funcs[1].stmts[i];

      if (s->kind == PTX_STMT_DECL && s->u.decl.space == PTX_SPACE_REG) {
         check(s->u.decl.vec == 4 && s->u.decl.type == PTX_TYPE_B32 &&
               s->u.decl.param_count == 4,
               "hand: .reg .v4 .b32 %v<4>", "");
      }
   }
}

/* The vector operand of the hand written module. */
static void
test_hand_vector(const struct ptx_module *m)
{
   const struct ptx_insn *insn = NULL;
   unsigned i;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < m->funcs[1].nstmts; i++) {
      const struct ptx_stmt *s = &m->funcs[1].stmts[i];

      if (s->kind == PTX_STMT_INSN && strcmp(s->u.insn.opcode, "mov") == 0 &&
          s->u.insn.noperands == 2 &&
          s->u.insn.operands[0].kind == PTX_OPERAND_VECTOR)
         insn = &s->u.insn;
   }
   check(insn != NULL && insn->operands[0].nelems == 2 &&
         strcmp(insn->operands[0].elems[0].name, "%r1") == 0 &&
         strcmp(insn->operands[0].elems[1].name, "%r2") == 0,
         "hand: {%r1, %r2} is a vector of two registers", "");
}

/* The address operands of the hand written module. */
static void
test_hand_addresses(const struct ptx_module *m)
{
   const struct ptx_insn *insn;

   insn = find_insn_opcode(m, "ld", NULL);
   check(insn != NULL && insn->noperands == 2 &&
         insn->operands[1].kind == PTX_OPERAND_ADDRESS &&
         insn->operands[1].base->kind == PTX_OPERAND_SYMBOL &&
         strcmp(insn->operands[1].base->name, "p0") == 0 &&
         insn->operands[1].offset == 4,
         "hand: [p0+4] is an address with the symbol p0 and the offset 4", "");

   insn = find_ld_with_base(m, "%rd1");
   check(insn != NULL && insn->operands[1].offset == -8,
         "hand: [%rd1+-8] is an address with the offset -8", "");
}

/* The integer literals of the hand written module. */
static void
test_hand_numbers(const struct ptx_module *m)
{
   const int64_t want[] = {16, 10, 15};
   const char *names[] = {"0x10 is 16", "0b1010 is 10", "017 is 15"};
   unsigned found = 0;
   unsigned i;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < m->funcs[1].nstmts; i++) {
      const struct ptx_stmt *s = &m->funcs[1].stmts[i];

      if (s->kind != PTX_STMT_INSN)
         continue;
      if (s->u.insn.opcode != NULL &&
          strcmp(s->u.insn.opcode, "mov") != 0)
         continue;
      if (s->u.insn.noperands != 2)
         continue;
      if (s->u.insn.operands[1].kind != PTX_OPERAND_IMM_INT)
         continue;
      if (s->u.insn.operands[1].imm < 10 || s->u.insn.operands[1].imm > 16)
         continue;
      if (found < 3)
         check(s->u.insn.operands[1].imm == want[found], names[found],
               "got %lld", (long long)s->u.insn.operands[1].imm);
      found++;
   }
   check(found == 3, "hand: the hex, binary and octal integers are there",
         "got %u", found);
}

/* The float literals of the hand written module. */
static void
test_hand_floats(const struct ptx_module *m)
{
   const struct ptx_insn *insn = NULL;
   bool has_decimal = false;
   bool has_unsigned = false;
   unsigned i;

   /* the double */
   /* Time: O(n) Space: O(1) */
   for (i = 0; i < m->funcs[1].nstmts && !insn; i++) {
      const struct ptx_stmt *s = &m->funcs[1].stmts[i];

      if (s->u.insn.noperands != 2)
         continue;
      if (s->u.insn.operands[1].kind != PTX_OPERAND_IMM_FLOAT)
         continue;
      insn = &s->u.insn;
   }
   check(insn != NULL && insn->operands[1].fwidth == 64 &&
         insn->operands[1].fbits == 0x3ff0000000000000ULL,
         "hand: 0d3FF0000000000000 is a 64-bit float", "");

   /* the decimal float and the unsigned suffix */
   /* Time: O(n) Space: O(1) */
   for (i = 0; i < m->funcs[1].nstmts; i++) {
      const struct ptx_stmt *s = &m->funcs[1].stmts[i];

      if (s->kind != PTX_STMT_INSN || s->u.insn.noperands != 2)
         continue;
      if (s->u.insn.operands[1].kind == PTX_OPERAND_IMM_FLOAT &&
          s->u.insn.operands[1].fwidth == 64 &&
          s->u.insn.operands[1].fbits == 0x3ff8000000000000ULL)
         has_decimal = true;
      if (s->u.insn.operands[1].kind == PTX_OPERAND_IMM_INT &&
          s->u.insn.operands[1].imm == 42)
         has_unsigned = true;
   }
   check(has_decimal, "hand: 1.5 is a 64-bit float", "");
   check(has_unsigned, "hand: 42U is the integer 42", "");
}

/* The sink operand of the hand written module. */
static void
test_hand_sink(const struct ptx_module *m)
{
   const struct ptx_insn *insn = NULL;
   unsigned i;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < m->funcs[1].nstmts && !insn; i++) {
      const struct ptx_stmt *s = &m->funcs[1].stmts[i];

      if (s->u.insn.noperands != 2)
         continue;
      if (s->u.insn.operands[1].kind != PTX_OPERAND_SINK)
         continue;
      insn = &s->u.insn;
   }
   check(insn != NULL, "hand: _ is the sink operand", "");
}

/* The statements of the hand written module. */
static void
test_hand_scope(const struct ptx_module *m)
{
   const struct ptx_stmt *scope = NULL;
   unsigned i;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < m->funcs[1].nstmts; i++) {
      if (m->funcs[1].stmts[i].kind == PTX_STMT_SCOPE)
         scope = &m->funcs[1].stmts[i];
   }

   check(scope != NULL,
         "hand: the nested scope is a statement of its own", "");
   check(scope != NULL && scope->u.scope.nstmts == 1 &&
         scope->u.scope.stmts[0].kind == PTX_STMT_INSN &&
         strcmp(scope->u.scope.stmts[0].u.insn.opcode, "mov") == 0,
         "hand: the scope holds the statement it was read with",
         "got %u statements in the scope",
         scope ? scope->u.scope.nstmts : 0);
}

/* The module with the .file and the .loc lines. */
static void
test_hand_loc(void *ctx)
{
   struct ptx_diag diag;
   struct ptx_module *m = parse_text(ctx, hand_loc, sizeof(hand_loc) - 1,
                                      &diag);

   if (!m) {
      check(false, "the .file and .loc module parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      return;
   }

   check(true, "the .file and .loc module parses", "");
   check(m->nfuncs == 1 && m->funcs[0].nstmts == 1,
         "hand: the .file and the .loc are dropped", "got %u statements",
         m->funcs[0].nstmts);
}

static void
test_hand_cases(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text(ctx, hand_func, sizeof(hand_func) - 1,
                                      &diag);

   if (!m) {
      check(false, "the hand written module parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }
   check(true, "the hand written module parses", "");

   test_hand_module(m);
   test_hand_funcs(m);
   test_hand_decl(m);
   test_hand_vector(m);
   test_hand_addresses(m);
   test_hand_numbers(m);
   test_hand_floats(m);
   test_hand_sink(m);
   test_hand_scope(m);
   test_hand_loc(ctx);

   ralloc_free(ctx);
}

void
run_hand(void)
{
   test_hand_cases();
}
