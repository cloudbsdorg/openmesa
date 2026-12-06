/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/limits.c: the parser test of libnvptx: the big module, the NUL byte and float bits.
 */

#include "parse_test.h"

/* The number of module scope declarations of the big module. */
#define BIG_NDECLS 20000

/* Build a module with many module scope declarations. */
static char *
build_big_module(unsigned n)
{
   size_t size = 64 + (size_t)n * 32;
   char *buf = malloc(size);
   size_t used;
   unsigned i;

   if (!buf)
      return NULL;

   used = (size_t)snprintf(buf, size,
                           ".version 9.0\n.target sm_120\n.address_size 64\n");

   /* Time: O(n) Space: O(n) */
   for (i = 0; i < n; i++)
      used += (size_t)snprintf(buf + used, size - used,
                               ".global .b32 g%u;\n", i);

   return buf;
}

/*
 * The module scope lists must not grow one element at a time with a copy of
 * everything that came before: the time and the memory of the parse must grow
 * with the number of declarations and not with its square.
 */
static void
test_many_declarations(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   struct timespec t0, t1;
   double elapsed;
   char *text = build_big_module(BIG_NDECLS);

   if (!text) {
      check(false, "the module with 20000 declarations parses",
            "cannot build the module");
      ralloc_free(ctx);
      return;
   }

   clock_gettime(CLOCK_MONOTONIC, &t0);
   m = parse_text(ctx, text, strlen(text), &diag);
   clock_gettime(CLOCK_MONOTONIC, &t1);

   elapsed = (double)(t1.tv_sec - t0.tv_sec) +
             (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
   printf("# the module with %u declarations parsed in %.3f s\n", BIG_NDECLS,
          elapsed);

   if (!m) {
      check(false, "the module with 20000 declarations parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
   } else {
      check(m->ndecls == BIG_NDECLS,
            "the module with 20000 declarations parses",
            "expected %u declarations, got %u", BIG_NDECLS, m->ndecls);

      /*
       * The list of the declarations grows by doubling, so it copies
       * fewer elements than it holds.  The check is in every build: a
       * release build must fail too when the list grows one element at a
       * time.
       */
      check(m->list_copies <= 4 * (uint64_t)BIG_NDECLS,
            "the module with 20000 declarations copies a linear number of "
            "elements",
            "expected at most %llu copies, got %llu",
            (unsigned long long)(4 * (uint64_t)BIG_NDECLS),
            (unsigned long long)m->list_copies);
   }

   /* Every copy of the list that the parser kept would show up here. */
#ifndef NDEBUG
   {
      size_t total = ralloc_total_size(ctx);

      check(total < 64u * 1024u * 1024u,
            "the module with 20000 declarations uses a linear amount of memory",
            "expected less than 64 MiB, got %zu bytes", total);
   }
#endif

   free(text);
   ralloc_free(ctx);
}

/* A NUL byte in the input is named, not reported as an empty character. */
static void
test_nul_byte(void)
{
   static const char text[] = ".version 9.0\n.target sm_120\n\0";

   /* The NUL byte is inside the text, so the length is given. */
   check_error_len("error: a NUL byte", text, sizeof(text) - 1,
                   "unexpected NUL byte", 3, 1);
}

/*
 * A decimal float literal is the same number whatever the locale of the
 * process is: the bits are those of the IEEE 754 binary64 format.
 */
static void
test_float_bits(void)
{
   static const char text[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k()\n{\n"
      "\tmov.f64 %rd1, 1.5;\n"
      "\tmov.f64 %rd2, 2.5e-3;\n"
      "\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   const struct ptx_insn *insn;
   const char *saved = setlocale(LC_NUMERIC, NULL);
   char *saved_copy = saved ? strdup(saved) : NULL;
   bool german = setlocale(LC_NUMERIC, "de_DE.UTF-8") != NULL;

   printf("# the locale de_DE.UTF-8 is %s\n",
          german ? "available" : "missing");

   m = parse_text(ctx, text, sizeof(text) - 1, &diag);

   if (saved_copy) {
      setlocale(LC_NUMERIC, saved_copy);
      free(saved_copy);
   } else {
      setlocale(LC_NUMERIC, "C");
   }

   if (!m) {
      check(false, "the decimal float literals parse",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }

   check(true, "the decimal float literals parse", "");

   insn = find_insn_nth(m, "mov", 0);
   check(insn && insn->noperands == 2 &&
         insn->operands[1].kind == PTX_OPERAND_IMM_FLOAT &&
         insn->operands[1].fwidth == 64 &&
         insn->operands[1].fbits == UINT64_C(0x3ff8000000000000),
         "the float literal 1.5 has the bits of 1.5",
         "expected 0x3ff8000000000000, got 0x%016llx",
         insn ? (unsigned long long)insn->operands[1].fbits : 0ULL);

   insn = find_insn_nth(m, "mov", 1);
   check(insn && insn->noperands == 2 &&
         insn->operands[1].kind == PTX_OPERAND_IMM_FLOAT &&
         insn->operands[1].fwidth == 64 &&
         insn->operands[1].fbits == UINT64_C(0x3f647ae147ae147b),
         "the float literal 2.5e-3 has the bits of 2.5e-3",
         "expected 0x3f647ae147ae147b, got 0x%016llx",
         insn ? (unsigned long long)insn->operands[1].fbits : 0ULL);

   ralloc_free(ctx);
}

void
run_limits(void)
{
   test_many_declarations();
   test_nul_byte();
   test_float_bits();
}
