/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/funcaddr.c: the feature test of libnvptx: the address of a
 * function as a value (mov of a function symbol).
 *
 * The compiler stores the address of a function in a table of the kernel
 * (a function pointer member).  The value is an opaque address: the ISA only
 * lets a program copy it and compare it (the corpus never calls through one,
 * and a call through a register is refused).  The builder gives
 * each function of the module an address of its own, a non-zero one.
 */

#include "features_test.h"

static const char funcs[] =
   ".func (.param .b32 rv) f(.param .b32 a)\n"
   "{\n\t.reg .b32 %r<3>;\n\tld.param.b32 %r1, [a];\n"
   "\tst.param.b32 [rv+0], %r1;\n\tret;\n}\n"
   ".func (.param .b32 rv) g(.param .b32 a)\n"
   "{\n\t.reg .b32 %r<3>;\n\tld.param.b32 %r1, [a];\n"
   "\tst.param.b32 [rv+0], %r1;\n\tret;\n}\n";

/* The value a kernel stores after it moves the symbol into a register. */
static bool
addr_of(void *ctx, const char *sym, uint64_t *value, struct ptx_diag *diag)
{
   char *body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<3>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b64 %%rd2, %s;\n"
           "\tst.global.u64 [%%rd1], %%rd2;\n\tret;\n}\n", funcs, sym);

   return eval_stored(ctx, body, "k", diag, value);
}

static void
test_funcaddr(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   uint64_t f1 = 0, g1 = 0, flags = 0;
   bool ok_f1 = addr_of(ctx, "f", &f1, &diag);
   bool ok_g1 = addr_of(ctx, "g", &g1, &diag);
   char *body;
   bool ok_flags;

   check(ok_f1 && f1 != 0, "the address of a function is not null",
         "%s", ok_f1 ? "zero" : diag.msg);

   check(ok_g1 && g1 != 0, "the address of the second function is not null",
         "%s", ok_g1 ? "zero" : diag.msg);

   /* One module: f twice and g once, compared as the program would. */
   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<5>;\n"
           "\t.reg .b32 %%r<2>;\n\t.reg .pred %%p<4>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b64 %%rd2, f;\n"
           "\tmov.b64 %%rd3, g;\n\tmov.b64 %%rd4, f;\n"
           "\tsetp.eq.b64 %%p1, %%rd2, %%rd4;\n"
           "\tsetp.ne.b64 %%p2, %%rd2, %%rd3;\n"
           "\tand.pred %%p3, %%p1, %%p2;\n\tselp.b32 %%r1, 1, 0, %%p3;\n"
           "\tst.global.u32 [%%rd1], %%r1;\n\tret;\n}\n", funcs);
   ok_flags = eval_stored(ctx, body, "k", &diag, &flags);
   check(ok_flags && flags == 1,
         "in one module a function has one address and two functions have two",
         "%s", ok_flags ? "wrong value" : diag.msg);

   /* A variable keeps the address of its room: the first object of its arena. */
   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.shared .align 4 .b32 v;\n"
           "\t.reg .b64 %%rd<3>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.b64 %%rd2, v;\n\tst.global.u64 [%%rd1], %%rd2;\n"
           "\tret;\n}\n", funcs);
   ok_flags = eval_stored(ctx, body, "k", &diag, &flags);
   check(ok_flags && flags == 0,
         "the address of a variable is the offset of its room, not a function address",
         "%s", ok_flags ? "wrong value" : diag.msg);

   /* A high object never shares an address with a function. */
   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n"
           "\t.shared .align 4 .b8 big[70000];\n\t.shared .align 4 .b32 v;\n"
           "\t.reg .b64 %%rd<5>;\n\t.reg .b32 %%r<2>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.b64 %%rd2, v;\n"
           "\tmov.b64 %%rd3, f;\n\tsetp.ne.b64 %%p1, %%rd2, %%rd3;\n"
           "\tselp.b32 %%r1, 1, 0, %%p1;\n"
           "\tst.global.u32 [%%rd1], %%r1;\n\tret;\n}\n", funcs);
   ok_flags = eval_stored(ctx, body, "k", &diag, &flags);
   check(ok_flags && flags == 1,
         "a variable and a function do not share an address",
         "%s", ok_flags ? "wrong value" : diag.msg);

   refused("a function address at 32 bits says so",
           ".func f()\n{\n\tret;\n}\n"
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tmov.b32 %r1, f;\n\tret;\n}\n", "k", "64 bits wide");

   refused("an undeclared name is refused",
           ".visible .entry k()\n{\n\t.reg .b64 %rd<2>;\n"
           "\tmov.b64 %rd1, nowhere;\n\tret;\n}\n", "k", "not declared");
   ralloc_free(ctx);
}

void
run_funcaddr(void)
{
   test_funcaddr();
}
