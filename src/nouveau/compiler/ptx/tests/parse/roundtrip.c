/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/roundtrip.c: the parser test of libnvptx: round trips, errors, lexer errors and integer ranges.
 */

#include "parse_test.h"

void
check_round_trip(const char *name, const char *text, size_t len)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m1 = parse_text(ctx, text, len, &diag);
   struct ptx_module *m2;
   char *t1 = NULL, *t2 = NULL;
   size_t l1 = 0, l2 = 0;

   if (!m1) {
      check(false, name, "the first parse failed: %s at %u:%u", diag.msg,
            diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }

   print_to_string(m1, &t1, &l1);

   m2 = parse_text(ctx, t1, l1, &diag);
   if (!m2) {
      check(false, name, "the second parse failed: %s at %u:%u\n%s", diag.msg,
            diag.line, diag.col, t1);
      free(t1);
      ralloc_free(ctx);
      return;
   }

   print_to_string(m2, &t2, &l2);

   check(l1 == l2 && memcmp(t1, t2, l1) == 0, name,
         "the printed texts differ (%u and %u bytes)", (unsigned)l1,
         (unsigned)l2);

   free(t1);
   free(t2);
   ralloc_free(ctx);
}

static void
test_round_trips(void)
{
   void *ctx = ralloc_context(NULL);
   char *text;
   size_t len = 0;

   text = read_file("vector_add.ptx", &len);
   if (!text) {
      check(false, "the round trip of vector_add.ptx", "cannot read the file");
   } else {
      check_round_trip("the round trip of vector_add.ptx", text, len);
      free(text);
   }

   text = read_file("reduce_sum.ptx", &len);
   if (!text) {
      check(false, "the round trip of reduce_sum.ptx", "cannot read the file");
   } else {
      check_round_trip("the round trip of reduce_sum.ptx", text, len);
      free(text);
   }

   check_round_trip("the round trip of the hand written module", hand_func,
                    sizeof(hand_func) - 1);
   check_round_trip("the round trip of the .file and .loc module", hand_loc,
                    sizeof(hand_loc) - 1);

   ralloc_free(ctx);
}

static void
test_errors(void)
{
   char long_id[1025];
   char buf[1100];

   check_error("error: an empty input", "",
               "empty input", 1, 1);

   check_error("error: an unknown directive",
               ".version 9.0\n.bogus x;\n",
               "unknown directive .bogus", 2, 1);

   check_error("error: the version 6.4",
               ".version 6.4\n",
               "unsupported PTX version 6.4; the supported versions are 7.0 "
               "to 9.x", 1, 10);

   check_error("error: the version 10.0",
               ".version 10.0\n",
               "unsupported PTX version 10.0; the supported versions are 7.0 "
               "to 9.x", 1, 10);

   check_error("error: an unterminated block comment",
               ".version 9.0\n/* never closed\n",
               "unterminated block comment", 2, 1);

   check_error("error: a missing semicolon",
               ".version 9.0\n.visible .entry f()\n{\n\tmov.u32 %r1, %r2\n}\n",
               "expected ';'", 5, 1);

   check_error("error: an initializer",
               ".version 9.0\n.shared .align 4 .b8 buf[4] = {0};\n",
               "initializers are not supported yet", 2, 29);

   memset(long_id, 'a', 1024);
   long_id[1024] = '\0';
   snprintf(buf, sizeof(buf), ".version 9.0\n%s\n", long_id);
   check_error("error: an identifier of 1024 bytes", buf,
               "identifier too long", 2, 1);

   check_error("error: a bad target",
               ".version 9.0\n.target sm_xyz\n",
               "invalid target sm_xyz", 2, 9);

   check_error("error: a stray closing brace",
               ".version 9.0\n}\n",
               "unexpected '}'", 2, 1);
}

/*
 * The findings of the review of the second pass: an error of the lexer must
 * not be lost, an integer must fit in 64 bits, the module scope lists must not
 * grow one element at a time, a NUL byte must be named and a decimal float
 * must not follow the locale of the process.
 */

/* The module of the review, with the bad text at its end. */
static const char review_module[] =
   ".version 9.0\n"
   ".target sm_120\n"
   ".address_size 64\n"
   ".visible .entry k()\n"
   "{\n"
   "\tret;\n"
   "}\n";

/*
 * A lexical error must not be lost: the module is not accepted and the
 * message, the line and the column of the error are those of the lexer.
 */
static void
test_lexer_errors(void)
{
   char buf[256];

   /* A '#' after the last '}'. */
   snprintf(buf, sizeof(buf), "%s#\n", review_module);
   check_error_len("error: a trailing hash", buf, strlen(buf),
                   "unexpected character '#'", 8, 1);

   /* A bad float literal as the last operand of the last instruction. */
   snprintf(buf, sizeof(buf),
            ".version 9.0\n.target sm_120\n.address_size 64\n"
            ".visible .entry k()\n{\n\tmov.f32 %%f1, 0f123;\n}\n");
   check_error("error: a bad float literal", buf,
               "malformed float literal", 6, 15);

   /* An unterminated block comment after the last '}'. */
   snprintf(buf, sizeof(buf), "%s/* never closed\n", review_module);
   check_error_len("error: an unterminated block comment after the body",
                   buf, strlen(buf), "unterminated block comment", 8, 1);

   /* The same error inside a body is not lost either. */
   snprintf(buf, sizeof(buf),
            ".version 9.0\n.target sm_120\n.address_size 64\n"
            ".visible .entry k()\n{\n\tmov.f32 %%f1, 0f123;\n\tret;\n}\n");
   check_error("error: a bad float literal before the end of the body", buf,
               "malformed float literal", 6, 15);
}

/*
 * An integer literal that does not fit in 64 bits is an error and not a
 * silent clamp.
 */
static void
test_integer_range(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   const struct ptx_insn *insn;
   static const char text_ok[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k()\n{\n\t.reg .b64 %r<2>;\n"
      "\tmov.b64 %r1, 18446744073709551615;\n\tret;\n}\n";

   m = parse_text(ctx, text_ok, sizeof(text_ok) - 1, &diag);
   if (!m) {
      check(false, "the largest 64 bit integer is accepted",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
   } else {
      check(true, "the largest 64 bit integer is accepted", "");
      insn = find_insn_opcode(m, "mov", NULL);
      check(insn && insn->noperands == 2 &&
            insn->operands[1].kind == PTX_OPERAND_IMM_INT &&
            insn->operands[1].imm_bits == UINT64_C(0xffffffffffffffff) &&
            insn->operands[1].imm_unsigned,
            "the largest 64 bit integer keeps all of its bits",
            "expected 0xffffffffffffffff, got 0x%016llx",
            insn ? (unsigned long long)insn->operands[1].imm_bits : 0ULL);
   }

   check_error("error: a decimal integer that does not fit in 64 bits",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\t.reg .b64 %r<2>;\n"
               "\tmov.b64 %r1, 99999999999999999999999;\n\tret;\n}\n",
               "integer out of range", 7, 15);

   check_error("error: a hexadecimal integer that does not fit in 64 bits",
               ".version 9.0\n.target sm_120\n.address_size 64\n"
               ".visible .entry k()\n{\n\t.reg .b64 %r<2>;\n"
               "\tmov.b64 %r1, 0x10000000000000000;\n\tret;\n}\n",
               "integer out of range", 7, 15);

   ralloc_free(ctx);
}

void
run_roundtrip(void)
{
   test_round_trips();
   test_errors();
   test_lexer_errors();
   test_integer_range();
}
