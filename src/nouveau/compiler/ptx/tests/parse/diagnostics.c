/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/diagnostics.c: the parser test of libnvptx: the diagnostic contract, scope printing, strings and extreme integers.
 */

#include "parse_test.h"

/*
 * The findings of the review of the first round: the diagnostic of the
 * caller, the scopes of a body, the strings, the range of the integers and
 * of the fields, the suffix of a float literal, the semicolon of the
 * performance directives and the nested vectors.
 */

/* The diagnostic of the caller is cleared when the module is good. */
static void
test_diag_contract(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   static const char text[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k()\n{\n\tret;\n}\n";

   memset(&diag, 0, sizeof(diag));
   snprintf(diag.msg, sizeof(diag.msg), "sentinel");
   diag.line = 42;
   diag.col = 7;

   m = parse_text(ctx, text, sizeof(text) - 1, &diag);
   check(m != NULL, "a good module parses", "%s at %u:%u", diag.msg,
         diag.line, diag.col);
   check(diag.msg[0] == '\0' && diag.line == 0 && diag.col == 0,
         "the diagnostic of the caller is cleared when the module is good",
         "got '%s' at %u:%u", diag.msg, diag.line, diag.col);

   /* The diagnostic of the caller is optional. */
   m = ptx_parse(ctx, text, sizeof(text) - 1, NULL);
   check(m != NULL, "a good module parses without a diagnostic", "");
   m = ptx_parse(ctx, ".bogus\n", 7, NULL);
   check(m == NULL, "a bad module is refused without a diagnostic", "");

   ralloc_free(ctx);
}

/* The printer keeps the braces of the nested scopes. */
static void
test_scope_printing(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_text(ctx, hand_func, sizeof(hand_func) - 1,
                                      &diag);
   char *text = NULL;
   size_t len = 0;

   if (!m) {
      check(false, "the hand written module parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }

   print_to_string(m, &text, &len);
   check(strstr(text, "\t{\n") != NULL && strstr(text, "\t}\n") != NULL,
         "the printer writes the braces of the nested scope", "%s", text);
   check(strstr(text, "\t\tmov.u32\t%r10, 1;\n") != NULL,
         "the statement of the scope is one level deeper", "%s", text);

   free(text);
   ralloc_free(ctx);
}

/* The strings keep the spelling they had in the source. */
static void
test_strings(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   struct ptx_module *m2;
   char *text = NULL;
   size_t len = 0;
   static const char source[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k()\n"
      ".pragma \"a\\\"b\";\n"
      "{\n\tret;\n}\n";

   m = parse_text(ctx, source, sizeof(source) - 1, &diag);
   if (!m) {
      check(false, "a pragma with an escaped quote parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }

   check(true, "a pragma with an escaped quote parses", "");
   check(m->funcs[0].pragma != NULL &&
         strcmp(m->funcs[0].pragma, "a\\\"b") == 0,
         "the pragma keeps the spelling of the source", "got '%s'",
         m->funcs[0].pragma ? m->funcs[0].pragma : "");

   print_to_string(m, &text, &len);
   check(strstr(text, ".pragma \"a\\\"b\";") != NULL,
         "the printer writes the string back as it was read", "%s", text);

   m2 = parse_text(ctx, text, len, &diag);
   check(m2 != NULL && m2->funcs[0].pragma != NULL &&
         strcmp(m2->funcs[0].pragma, "a\\\"b") == 0,
         "the string survives the round trip", "%s at %u:%u", diag.msg,
         diag.line, diag.col);

   free(text);
   ralloc_free(ctx);
}

/*
 * A prototype's directive followed by another directive: the grammar is
 * ambiguous and the parser reads one function with two directives, which is
 * what the printer writes back.
 */
static void
test_directive_run(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m, *m2;
   char *text = NULL;
   size_t len = 0;
   static const char source[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k() .maxnreg 4; .pragma \"x\";\n"
      "{\n\tret;\n}\n";

   m = parse_text(ctx, source, sizeof(source) - 1, &diag);
   check(m != NULL, "a directive followed by a directive parses",
         "%s at %u:%u", diag.msg, diag.line, diag.col);
   if (!m) {
      ralloc_free(ctx);
      return;
   }

   check(m->nfuncs == 1 && m->funcs[0].maxnreg == 4 &&
         m->funcs[0].pragma && !strcmp(m->funcs[0].pragma, "x"),
         "both directives belong to the function", "%u functions", m->nfuncs);

   print_to_string(m, &text, &len);
   m2 = parse_text(ctx, text, len, &diag);
   check(m2 && m2->nfuncs == 1 && m2->funcs[0].maxnreg == 4 &&
         m2->funcs[0].pragma && !strcmp(m2->funcs[0].pragma, "x"),
         "the two directives survive the round trip", "%s", text);

   free(text);
   ralloc_free(ctx);
}

/* A string that cannot be a token and a string that cannot be a label. */
static void
test_string_errors(void)
{
   static const char nul_text[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k()\n{\n\t.pragma \"a\0b\";\n\tret;\n}\n";

   check_error_len("error: a NUL byte in a string", nul_text,
                   sizeof(nul_text) - 1,
                   "unexpected NUL byte in a string literal", 6, 10);

   check_error("error: a string as a label",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\t\"x\":\n\tret;\n}\n",
               "expected a label", 6, 2);
}

/* The value of an integer literal survives the round trip. */
static void
check_imm_literal(const char *name, const char *literal, int64_t want_imm,
                  uint64_t want_bits, bool want_unsigned)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   struct ptx_module *m2;
   const struct ptx_insn *insn;
   const struct ptx_insn *insn2;
   char text[256];
   char *printed = NULL;
   char round_trip[128];
   size_t len = 0;

   snprintf(text, sizeof(text),
            ".version 9.0\n.target sm_120\n.address_size 64\n"
            ".visible .entry k()\n{\n\tmov.b64 %%r1, %s;\n\tret;\n}\n",
            literal);

   m = parse_text(ctx, text, strlen(text), &diag);
   if (!m) {
      check(false, name, "the parse failed: %s at %u:%u", diag.msg, diag.line,
            diag.col);
      ralloc_free(ctx);
      return;
   }

   insn = find_insn_opcode(m, "mov", NULL);
   check(insn != NULL && insn->noperands == 2 &&
         insn->operands[1].kind == PTX_OPERAND_IMM_INT &&
         insn->operands[1].imm == want_imm &&
         insn->operands[1].imm_bits == want_bits &&
         insn->operands[1].imm_unsigned == want_unsigned,
         name, "expected 0x%016llx (unsigned %d), got 0x%016llx (unsigned %d)",
         (unsigned long long)want_bits, want_unsigned ? 1 : 0,
         insn ? (unsigned long long)insn->operands[1].imm_bits : 0ULL,
         insn && insn->operands[1].imm_unsigned ? 1 : 0);

   print_to_string(m, &printed, &len);
   m2 = parse_text(ctx, printed, len, &diag);
   insn2 = m2 ? find_insn_opcode(m2, "mov", NULL) : NULL;

   snprintf(round_trip, sizeof(round_trip), "%s survives the round trip",
            name);
   check(insn2 != NULL && insn2->noperands == 2 &&
         insn2->operands[1].imm == want_imm &&
         insn2->operands[1].imm_bits == want_bits &&
         insn2->operands[1].imm_unsigned == want_unsigned,
         round_trip, "%s at %u:%u", diag.msg, diag.line, diag.col);

   free(printed);
   ralloc_free(ctx);
}

/* The ends of the range of an integer literal. */
static void
test_integer_extremes(void)
{
   check_imm_literal("the largest signed integer",
                     "9223372036854775807", INT64_MAX,
                     UINT64_C(0x7fffffffffffffff), false);
   check_imm_literal("the smallest signed integer",
                     "-9223372036854775808", INT64_MIN,
                     UINT64_C(0x8000000000000000), false);
   check_imm_literal("the largest unsigned integer",
                     "18446744073709551615", 0,
                     UINT64_C(0xffffffffffffffff), true);
   check_imm_literal("an unsigned integer", "42U", 42, 42, true);

   check_error("error: a negative integer that does not fit",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\tmov.b64 %r1, -9223372036854775809;\n"
               "\tret;\n}\n",
               "integer out of range", 6, 16);
}

/* .loc names a file, a line and a column: fewer numbers is a refusal at the directive. */
static void
test_loc_operands(void)
{
   check_error("error: .loc without its column",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\t.loc 1 2\n\tret;\n}\n",
               ".loc needs a file, a line and a column", 6, 2);
   check_error("error: .loc without a number",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\t.loc\n\tret;\n}\n",
               ".loc needs a file, a line and a column", 6, 2);
}

void
run_diagnostics(void)
{
   test_loc_operands();
   test_diag_contract();
   test_scope_printing();
   test_strings();
   test_directive_run();
   test_string_errors();
   test_integer_extremes();
}
