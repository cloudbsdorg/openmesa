/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/recursion_safety.c: the feature test of libnvptx: what a recursion does with its objects and what is refused (middle/recursion.c).
 *
 * Every copy of a function of a recursion has the .param objects of its own, so a copy that reads an object after its call reads
 * what it stored, whatever the copy that was called did.  What stays refused: an object of memory, the address of an object
 * (by name); the refusal of a recursion on the input names the function and has the line of the call; the mark of a recursion
 * that goes too deep is no number a program may compute; a cycle of two functions is refused when one of them is not safe.
 */

#include "features_test.h"

/* A function g(a) = g(a - 1) + the object `combine` reads, g(0) = 0; the kernel calls g(n). */
static char *
g_kernel(void *ctx, const char *combine, const char *after_result, int n)
{
   return ralloc_asprintf(ctx,
      ".func (.param .b32 rv) g(.param .b32 a)\n{\n\t.reg .b32 %%r<7>;\n\t.reg .pred %%p<2>;\n"
      "\tld.param.b32 %%r1, [a];\n\tsetp.eq.s32 %%p1, %%r1, 0;\n\t@%%p1 bra Z;\n\t{\n\t.param .b32 q;\n\t.param .b32 r;\n"
      "\tsub.s32 %%r2, %%r1, 1;\n\tst.param.b32 [q], %%r2;\n\tcall.uni (r), g, (q);\n\tld.param.b32 %%r3, [r];\n%s"
      "\tst.param.b32 [rv], %%r5;\n%s\tret;\n\t}\nZ:\n\tmov.b32 %%r5, 0;\n\tst.param.b32 [rv], %%r5;\n\tret;\n}\n"
      ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%r1, %d;\n"
      "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n\tst.param.b32 [param0], %%r1;\n"
      "\tcall.uni (retval0), g, (param0);\n\tld.param.b32 %%r2, [retval0];\n\t}\n\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
      combine, after_result, n);
}

/*
 * The copies of g have objects of their own: g reads q after the call, and the copy that was called stored in its own q.  The
 * host's value: g(0) = 0, g(1) = g(0) + 0, g(2) = g(1) + 1 = 1.  (With one q for all the copies it was 0.)
 */
static void
test_recursion_objects_of_the_copy(void)
{
   static const char read_q[] = "\tld.param.b32 %r4, [q];\n\tadd.s32 %r5, %r3, %r4;\n";
   void *ctx = ralloc_context(NULL);
   unsigned shown = 0;

   check(eval_case(g_kernel(ctx, "\tadd.s32 %r5, %r3, 1;\n", "", 2), "k", 2, &shown, "g(2) from the result object only"),
         "a recursion that reads only the result of its call is the recursion's value", "");
   check(eval_case(g_kernel(ctx, read_q, "", 2), "k", 1, &shown, "g(2) with q read after the call"),
         "an object read after the call is the object of the copy that stored it", "");
   check(eval_case(g_kernel(ctx, read_q, "", 1), "k", 0, &shown, "g(1) with q read after the call"),
         "an object read after the call, one level", "");
   /* the copy stores 7 in the object that received the result of its call, after it stored its own result: its caller's object is not it */
   check(eval_case(g_kernel(ctx, "\tadd.s32 %r5, %r3, 1;\n", "\tst.param.b32 [r], 7;\n", 2), "k", 2, &shown, "g(2), 7 stored in r after the result"),
         "a store to the object of a call after the result is stored does not reach the caller of the copy", "");
   ralloc_free(ctx);
}

/* The rows of whole functions that are not safe: "name TAB functions TAB message"; the kernel calls f. */
static void
test_recursion_unsafe_objects(void)
{
   static const char *const rows[] = {
      "the address of a parameter\t.func f(.param .b32 a)\n{\n\t.reg .b64 %rd<2>;\n\tmov.u64 %rd1, a;\n\t{\n\t.param .b32 q;\n"
         "\tcall.uni f, (q);\n\t}\n\tret;\n}\n\ttakes the address of a parameter or of an object of a call",
      "the address of an object of a call\t.func f(.param .b32 a)\n{\n\t.reg .b64 %rd<2>;\n\t{\n\t.param .b32 q;\n\tmov.u64 %rd1, q;\n"
         "\tcall.uni f, (q);\n\t}\n\tret;\n}\n\ttakes the address of a parameter or of an object of a call",
      "an object of memory of its own\t.func f(.param .b32 a)\n{\n\t.local .align 4 .b8 buf[4];\n\t{\n\t.param .b32 q;\n"
         "\tcall.uni f, (q);\n\t}\n\tret;\n}\n\tdeclares an object of memory of its own",
   };
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      char *row = ralloc_strdup(ctx, rows[i]);
      char *funcs = strchr(row, '\t'), *msg;

      funcs++;
      msg = strrchr(funcs, '\t');
      *msg++ = '\0';
      row[funcs - row - 1] = '\0';
      bool has_result = strstr(funcs, "(.param .b32 rv)") != NULL;

      refused(row, ralloc_asprintf(ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b32 %%r<2>;\n"
                                   "\t{\n\t.param .b32 q;\n\t.param .b32 rr;\n\tmov.b32 %%r1, 1;\n\tst.param.b32 [q], %%r1;\n%s\t}\n\tret;\n}\n",
                                   funcs, has_result ? "\tcall.uni (rr), f, (q);\n" : "\tcall.uni f, (q);\n"),
              "k", msg);
   }
   ralloc_free(ctx);
}

/* The functions of a recursion on the input, and a kernel that calls f with n. */
static const char on_input[] =
   ".func (.param .b64 func_retval0) f(.param .b32 a)\n{\n\t.reg .pred %p<2>;\n\t.reg .b32 %r<4>;\n"
   "\t.reg .b64 %rd<4>;\n\tld.param.b32 %r1, [a];\n\tsetp.eq.s32 %p1, %r1, 0;\n\t@%p1 bra DONE;\n\tsub.s32 %r2, %r1, 1;\n"
   "\t{\n\t.param .b32 param0;\n\t.param .b64 retval0;\n\tst.param.b32 [param0], %r2;\n\tcall.uni (retval0), f, (param0);\n"
   "\tld.param.b64 %rd1, [retval0];\n\t}\n\tadd.u64 %rd2, %rd1, 1;\n\tst.param.b64 [func_retval0], %rd2;\n\tret;\n"
   "DONE:\n\tmov.b64 %rd2, 0;\n\tst.param.b64 [func_retval0], %rd2;\n\tret;\n}\n";

static char *
f_kernel(void *ctx, const char *funcs, const char *before)
{
   return ralloc_asprintf(ctx, "%s.visible .entry k(.param .u64 p, .param .u32 n)\n{\n\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<4>;\n"
                          "\tld.param.u64 %%rd1, [p];\n%s"
                          "\t{\n\t.param .b32 param0;\n\t.param .b64 retval0;\n\tst.param.b32 [param0], %%r1;\n"
                          "\tcall.uni (retval0), f, (param0);\n\tld.param.b64 %%rd2, [retval0];\n\t}\n"
                          "\tst.global.b64 [%%rd1], %%rd2;\n\tret;\n}\n", funcs, before);
}

/* The line of the first call of f in a module made of the header of the tests and the text. */
static unsigned
line_of_first_call(const char *funcs)
{
   const char *call = strstr(funcs, "call.uni (retval0), f");
   unsigned line = 1 + 3; /* the header of the tests has three lines */

   for (const char *c = funcs; c < call; c++)
      line += *c == '\n';
   return line;
}

static void
test_recursion_names_function_and_line(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   nir_shader *s = lower_full(ctx, f_kernel(ctx, on_input, "\tld.param.u32 %r1, [n];\n"), "k", NULL, &diag);

   check(s == NULL && strstr(diag.msg, "f calls f here") != NULL, "the refusal of a recursion on the input names the function", "%s", diag.msg);
   check(s == NULL && diag.line == line_of_first_call(on_input), "the refusal of a recursion on the input has the line of the call",
         "line %u, the call is on line %u", diag.line, line_of_first_call(on_input));
   ralloc_free(ctx);
}

/*
 * The mark of a call is a nanosleep of a 64-bit time, and the nanosleep of the ISA has a 32-bit time: no program has one, whatever
 * it sleeps for, whatever it computes (0, 1, 2 are the numbers of the first calls; the xor makes the old base).
 */
static void
test_recursion_mark_is_not_a_value(void)
{
   static const char user_sleep[] = "\tnanosleep.u32 0;\n\tnanosleep.u32 1;\n\tnanosleep.u32 2;\n\tmov.b32 %r2, 0x52450000;\n\tmov.b32 %r3, 0x4355;\n"
                                    "\txor.b32 %r2, %r2, %r3;\n\tnanosleep.u32 %r2;\n";
   void *ctx = ralloc_context(NULL);
   char *plain = ralloc_asprintf(ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b32 %%r<4>;\n%s\tret;\n}\n", user_sleep);
   char *recursion = f_kernel(ctx, on_input, ralloc_asprintf(ctx, "%s\tmov.b32 %%r1, 1;\n", user_sleep));
   char *deep = f_kernel(ctx, on_input, ralloc_asprintf(ctx, "%s\tmov.b32 %%r1, 7;\n", user_sleep));
   unsigned shown = 0;

   check(accepted(ctx, "a kernel that sleeps for the times of the marks", plain, "k") != NULL, "a nanosleep of the number of a mark is built", "");
   check(eval_case64(recursion, "k", 1, &shown, "f(1) with the nanosleeps before it"),
         "a recursion in a kernel that sleeps for the numbers of the marks is the recursion's value", "");
   refused("a recursion that goes too deep is still refused beside those nanosleeps", deep, "k", "f calls f here");
   ralloc_free(ctx);
}

static void
test_recursion_cycle_one_unsafe(void)
{
   void *ctx = ralloc_context(NULL);
   const char *funcs =
      ".func a(.param .b32 x)\n{\n\t.reg .b32 %r<3>;\n\tld.param.b32 %r1, [x];\n\t{\n\t.param .b32 q;\n\tst.param.b32 [q], %r1;\n"
      "\tcall.uni b, (q);\n\t}\n\tret;\n}\n"
      ".func b(.param .b32 y)\n{\n\t.reg .b32 %r<3>;\n\t.local .align 4 .b8 buf[4];\n\tld.param.b32 %r1, [y];\n\t{\n\t.param .b32 q;\n"
      "\tst.param.b32 [q], %r1;\n\tcall.uni a, (q);\n\t}\n\tret;\n}\n";
   char *kernel = ralloc_asprintf(ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b32 %%r<2>;\n"
                                  "\t{\n\t.param .b32 q;\n\tmov.b32 %%r1, 1;\n\tst.param.b32 [q], %%r1;\n\tcall.uni a, (q);\n\t}\n\tret;\n}\n", funcs);

   refused("a cycle of two functions where only the second is unsafe", kernel, "k", "b declares an object of memory of its own");
   ralloc_free(ctx);
}

void
run_recursion_safety(void)
{
   test_recursion_objects_of_the_copy();
   test_recursion_unsafe_objects();
   test_recursion_names_function_and_line();
   test_recursion_mark_is_not_a_value();
   test_recursion_cycle_one_unsafe();
}
