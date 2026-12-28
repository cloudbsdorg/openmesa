/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/lists.c: the parser test of libnvptx: call lists, nested vectors, field ranges, float literals and performance directives.
 */

#include "parse_test.h"

/* The lists of a call: parsed, printed and parsed again; the errors. */
static void
test_call_lists(void)
{
   static const char head[] = ".version 9.0\n.target sm_120\n"
                              ".address_size 64\n.visible .entry k()\n{\n\t";
   static const struct {
      const char *insn, *msg;
   } bad[] = {
      { "call.uni f, ((a));", "a list element may not be a list" },
      { "call.uni f, (a;", "expected ')'" },
      { "call.uni f, (a b);", "expected ')'" },
      { "call.uni (, f;", "unexpected operand ','" },
      { "mov.b32 %r1, (a);", "unexpected operand '('" },
      { "ld.param.b32 %r1, [(a)];", "expected" },
   };
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   const struct ptx_insn *insn = NULL;
   char *text, *printed = NULL;
   size_t plen = 0;
   FILE *f;
   unsigned i;

   text = ralloc_asprintf(ctx, "%scall.uni (rv), f, (a, b, c);\n\tret;\n}\n",
                          head);
   m = parse_text(ctx, text, strlen(text), &diag);
   check(m != NULL, "a call with a return list and an argument list parses",
         "%s", diag.msg);
   if (m && m->nfuncs && m->funcs[0].nstmts)
      insn = &m->funcs[0].stmts[0].u.insn;
   check(insn && insn->noperands == 3 &&
            insn->operands[0].kind == PTX_OPERAND_LIST &&
            insn->operands[0].nelems == 1 &&
            insn->operands[1].kind == PTX_OPERAND_SYMBOL &&
            insn->operands[2].kind == PTX_OPERAND_LIST &&
            insn->operands[2].nelems == 3 &&
            !strcmp(insn->operands[2].elems[2].name, "c"),
         "the call has its return list, its function and its arguments", "");

   f = open_memstream(&printed, &plen);
   if (m && f) {
      ptx_print(f, m);
      fclose(f);
   }
   check(printed && strstr(printed, "call.uni\t(rv), f, (a, b, c);"),
         "a call prints as it was written", "%s", printed ? printed : "");
   if (printed) {
      struct ptx_module *again = parse_text(ctx, printed, plen, &diag);

      check(again != NULL, "the printed call parses again", "%s", diag.msg);
      free(printed);
   }

   text = ralloc_asprintf(ctx, "%scall.uni f, ();\n\tret;\n}\n", head);
   m = parse_text(ctx, text, strlen(text), &diag);
   check(m && m->funcs[0].stmts[0].u.insn.operands[1].nelems == 0,
         "an empty argument list is a list of none", "%s", diag.msg);

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      char name[96];

      text = ralloc_asprintf(ctx, "%s%s\n\tret;\n}\n", head, bad[i].insn);
      m = parse_text(ctx, text, strlen(text), &diag);
      snprintf(name, sizeof(name), "'%s' is refused", bad[i].insn);
      check(m == NULL && strstr(diag.msg, bad[i].msg), name, "got '%s'",
            m ? "a module" : diag.msg);
   }

   ralloc_free(ctx);
}

/* The limits of the list of a call. */
static void
test_call_list_limits(void)
{
   static const char head[] = ".version 9.0\n.target sm_120\n"
                              ".address_size 64\n.visible .entry k()\n{\n\t";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   char big[4096];
   unsigned i;

   /* The limit of the list: 64 elements are taken, 65 are not. */
   for (i = 64; i <= 65; i++) {
      unsigned j;
      char *p = big + sprintf(big, "%scall.uni f, (", head);

      for (j = 0; j < i; j++)
         p += sprintf(p, j ? ", p%u" : "p%u", j);
      sprintf(p, ");\n\tret;\n}\n");
      m = parse_text(ctx, big, strlen(big), &diag);
      check(i == 64 ? m != NULL
                    : (m == NULL && strstr(diag.msg, "too many arguments")),
            i == 64 ? "a call of 64 arguments parses"
                    : "a call of 65 arguments is refused", "%s", diag.msg);
   }

   /* A list of lists as deep as the stack would go is refused at the second. */
   {
      char *deep = malloc(40000), *p = deep;

      p += sprintf(p, "%scall.uni f, ", head);
      for (i = 0; i < 10000; i++)
         *p++ = '(';
      sprintf(p, ";\n\tret;\n}\n");
      m = parse_text(ctx, deep, strlen(deep), &diag);
      check(m == NULL && strstr(diag.msg, "a list element may not be a list"),
            "deeply nested lists are refused without recursion", "%s",
            diag.msg);
      free(deep);
   }
   ralloc_free(ctx);
}

/* A vector of vectors is refused, and the parser does not fall over. */
static void
test_nested_vectors(void)
{
   const unsigned depth = 10000;
   size_t size = 256 + 2 * depth;
   char *text = malloc(size);
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   char *p;
   unsigned i;

   if (!text) {
      check(false, "the module with nested vectors is refused", "no memory");
      ralloc_free(ctx);
      return;
   }

   p = text;
   p += sprintf(p, ".version 9.0\n.target sm_120\n.address_size 64\n"
                    ".visible .entry k()\n{\n\tmov.b32 %%r1, ");
   /* Time: O(n) Space: O(n) */
   for (i = 0; i < depth; i++)
      *p++ = '{';
   /* Time: O(n) Space: O(n) */
   for (i = 0; i < depth; i++)
      *p++ = '}';
   p += sprintf(p, ";\n\tret;\n}\n");

   m = parse_text(ctx, text, (size_t)(p - text), &diag);
   check(m == NULL, "the module with nested vectors is refused", "");
   check(m == NULL &&
         strcmp(diag.msg, "a vector element may not be a vector") == 0,
         "the nested vector is named", "got '%s'", diag.msg);

   free(text);
   ralloc_free(ctx);
}

/* The fields of a declaration and of a directive have a range. */
static void
test_field_ranges(void)
{
   check_error("error: an alignment that does not fit",
               ".version 9.0\n.shared .align 4294967296 .b8 buf[4];\n",
               "the alignment is out of range", 2, 16);

   check_error("error: an array size that does not fit",
               ".version 9.0\n.shared .b8 buf[4294967296];\n",
               "the array size is out of range", 2, 17);

   check_error("error: an array of no elements",
               ".version 9.0\n.shared .b8 buf[0];\n",
               "the array size is out of range", 2, 17);

   check_error("error: a register count that does not fit",
               ".version 9.0\n.visible .entry k()\n{\n"
               "\t.reg .b64 %r<4294967296>;\n\tret;\n}\n",
               "the register count is out of range", 4, 15);

   check_error("error: a maxntid that does not fit",
               ".version 9.0\n.target sm_120\n"
               ".visible .entry k() .maxntid 4294967296;\n{\n\tret;\n}\n",
               "the value of .maxntid is out of range", 3, 30);
}

/* The float literals follow the PTX ISA. */
static void
test_float_literals(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   const struct ptx_insn *insn;
   static const char source[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k()\n{\n\tmov.f32 %f1, 0F3f800000;\n\tret;\n}\n";

   m = parse_text(ctx, source, sizeof(source) - 1, &diag);
   if (!m) {
      check(false, "a hex float with an upper case prefix parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
   } else {
      check(true, "a hex float with an upper case prefix parses", "");
      insn = find_insn_opcode(m, "mov", NULL);
      check(insn != NULL && insn->noperands == 2 &&
            insn->operands[1].kind == PTX_OPERAND_IMM_FLOAT &&
            insn->operands[1].fwidth == 32 &&
            insn->operands[1].fbits == UINT64_C(0x3f800000),
            "0F3f800000 is the single precision 1.0", "");
   }

   check_error("error: a decimal float with a suffix",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\tmov.f32 %f1, 1.5f;\n\tret;\n}\n",
               "a decimal float literal takes no suffix", 6, 15);

   check_error("error: a hex float with a letter after it",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\tmov.f32 %f1, 0f00000000g;\n\tret;\n}\n",
               "malformed float literal", 6, 15);

   ralloc_free(ctx);
}

/* Inside a body the performance directives end with a semicolon. */
static void
test_perf_directives(void)
{
   check_error("error: a maxntid without a semicolon",
               ".version 9.0\n.target sm_120\n.visible .entry k()\n{\n"
               "\t.maxntid 256\n\tret;\n}\n",
               "expected ';'", 6, 2);

   check_error("error: a pragma without a semicolon",
               ".version 9.0\n.target sm_120\n.visible .entry k()\n{\n"
               "\t.pragma \"nounroll\"\n\tret;\n}\n",
               "expected ';'", 6, 2);
}

void
run_lists(void)
{
   test_nested_vectors();
   test_call_lists();
   test_call_list_limits();
   test_field_ranges();
   test_float_literals();
   test_perf_directives();
}
