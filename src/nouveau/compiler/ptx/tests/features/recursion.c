/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/recursion.c: the feature test of libnvptx: a function that calls itself (middle/recursion.c).
 *
 * A recursion is built as copies of the function one inside the other (three), and a call that would be a fourth is a mark
 * that must be dead once the constants are folded: the depth is then decided by the program, and the result is the
 * recursion's.  Otherwise the kernel is refused by name.  The first function is the shape of clang's cn_ph_bitsi: a
 * recursion of depth two, because the argument of the inner call is the constant 1.
 */

#include "features_test.h"

/* f(n): n > 0: 3n; n in (-63, 0]: f(1) >> (1 - n), a 64-bit shift of the result of the inner call; else 0. */
static const char cn_func[] =
   ".func (.param .b64 func_retval0) f(.param .b32 f_param_0)\n"
   "{\n\t.reg .pred %p<4>;\n\t.reg .b32 %r<9>;\n\t.reg .b64 %rd<11>;\n"
   "\tld.param.b32 %r1, [f_param_0];\n\tsetp.gt.s32 %p1, %r1, 0;\n\t@%p1 bra L4;\n\tbra.uni L1;\n"
   "L4:\n\tcvt.u64.u32 %rd10, %r1;\n\tmul.lo.u64 %rd10, %rd10, 3;\n\tbra.uni L2;\n"
   "L1:\n\tsetp.gt.s32 %p3, %r1, -63;\n\tmov.b64 %rd10, 0;\n\t@%p3 bra L3;\n\tbra.uni L2;\n"
   "L3:\n\tsub.s32 %r7, 1, %r1;\n\tcvt.u64.u32 %rd1, %r7;\n"
   "\t{\n\t.param .b32 param0;\n\t.param .b64 retval0;\n\tst.param.b32 [param0], 1;\n"
   "\tcall.uni (retval0), f, (param0);\n\tld.param.b64 %rd9, [retval0];\n\t}\n"
   "\tcvt.u32.u64 %r8, %rd1;\n\tshr.u64 %rd10, %rd9, %r8;\n"
   "L2:\n\tst.param.b64 [func_retval0], %rd10;\n\tret;\n}\n";

/* The kernel that calls f with the 32-bit value n (a constant, or the parameter of the kernel) and stores the result. */
static char *
kernel_of(void *ctx, const char *funcs, const char *load_n)
{
   return ralloc_asprintf(ctx, "%s.visible .entry k(.param .u64 p, .param .u32 n)\n{\n\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<4>;\n"
                          "\tld.param.u64 %%rd1, [p];\n%s"
                          "\t{\n\t.param .b32 param0;\n\t.param .b64 retval0;\n\tst.param.b32 [param0], %%r1;\n"
                          "\tcall.uni (retval0), f, (param0);\n\tld.param.b64 %%rd2, [retval0];\n\t}\n"
                          "\tst.global.b64 [%%rd1], %%rd2;\n\tret;\n}\n", funcs, load_n);
}

static uint64_t
host_f(int n)
{
   if (n > 0)
      return 3ull * (uint32_t)n;
   if (n > -63)
      return host_f(1) >> ((1 - n) & 63);
   return 0;
}

static void
test_cn_values(void)
{
   unsigned n = 0, bad = 0, shown = 0;

   for (int v = -80; v <= 80; v++) {
      void *ctx = ralloc_context(NULL);
      char *body = kernel_of(ctx, cn_func, ralloc_asprintf(ctx, "\tmov.b32 %%r1, %d;\n", v));

      bad += !eval_case64(body, "k", host_f(v), &shown, "f(%d) of a recursion of depth two", v);
      n++;
      ralloc_free(ctx);
   }
   check(bad == 0, "a recursion whose inner call has a constant argument is the recursion's value", "%u of %u are wrong", bad, n);
}

static void
test_recursion_refused(void)
{
   void *ctx = ralloc_context(NULL);
   const char *on_input = ".func (.param .b64 func_retval0) f(.param .b32 a)\n{\n\t.reg .pred %p<2>;\n\t.reg .b32 %r<4>;\n"
      "\t.reg .b64 %rd<4>;\n\tld.param.b32 %r1, [a];\n\tsetp.eq.s32 %p1, %r1, 0;\n\t@%p1 bra DONE;\n\tsub.s32 %r2, %r1, 1;\n"
      "\t{\n\t.param .b32 param0;\n\t.param .b64 retval0;\n\tst.param.b32 [param0], %r2;\n\tcall.uni (retval0), f, (param0);\n"
      "\tld.param.b64 %rd1, [retval0];\n\t}\n\tadd.u64 %rd2, %rd1, 1;\n\tst.param.b64 [func_retval0], %rd2;\n\tret;\n"
      "DONE:\n\tmov.b64 %rd2, 0;\n\tst.param.b64 [func_retval0], %rd2;\n\tret;\n}\n";

   refused("recursion on the input is refused", kernel_of(ctx, on_input, "\tld.param.u32 %r1, [n];\n"), "k",
           "the depth is not decided by constants");
   /* f(2) ends in three copies (f(2), f(1), f(0)); f(3) would need a fourth */
   check(accepted(ctx, "a recursion of three copies built from a constant", kernel_of(ctx, on_input, "\tmov.b32 %r1, 2;\n"), "k") != NULL,
         "the constant 2 ends the recursion in three copies", "");
   refused("a recursion that needs a fourth copy is refused, with the limit", kernel_of(ctx, on_input, "\tmov.b32 %r1, 3;\n"), "k",
           "deeper than the 3 copies of a function that this compiler builds (the limit is 3)");
   ralloc_free(ctx);
}

static void
test_recursion_unsafe(void)
{
   static const char *const rows[] = {
      "a frame of its own\t.func f()\n{\n\t.local .align 4 .b8 buf[8];\n\tcall.uni f, ();\n\tret;\n}\n\tdeclares an object of memory of its own",
   };
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      char *row = ralloc_strdup(ctx, rows[i]);
      char *funcs = strchr(row, '\t'), *msg;

      funcs++;
      msg = strrchr(funcs, '\t');
      *msg++ = '\0';
      row[funcs - row - 1] = '\0';
      refused(row, ralloc_asprintf(ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b32 %%r<2>;\n"
                                   "\t{\n\t.param .b32 q;\n\tmov.b32 %%r1, 1;\n\tst.param.b32 [q], %%r1;\n\tcall.uni f, (q);\n\t}\n\tret;\n}\n",
                                   funcs), "k", msg);
   }
   ralloc_free(ctx);
}

void
run_recursion(void)
{
   test_cn_values();
   test_recursion_refused();
   test_recursion_unsafe();
}
