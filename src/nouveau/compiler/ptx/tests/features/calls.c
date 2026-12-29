/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/calls.c: the feature test of libnvptx: calls, dynamic shared memory and parameter layout.
 */

#include "features_test.h"

/* ---- calls -------------------------------------------------------------- */

static const char call_funcs[] =
   ".func (.param .b32 func_retval0) addtwo(.param .b32 a, .param .b32 b)\n"
   "{\n\t.reg .b32 %r<5>;\n\tld.param.b32 %r1, [a];\n"
   "\tld.param.b32 %r2, [b];\n\tadd.s32 %r3, %r1, %r2;\n"
   "\tst.param.b32 [func_retval0+0], %r3;\n\tret;\n}\n"
   ".func (.param .b32 func_retval0) pick(.param .b32 a)\n"
   "{\n\t.reg .b32 %r<5>;\n\t.reg .pred %p<2>;\n"
   "\tld.param.b32 %r1, [a];\n\tsetp.eq.s32 %p1, %r1, 0;\n"
   "\t@%p1 bra $Lzero;\n"
   "\t{\n\t.param .b32 param0;\n\t.param .b32 param1;\n"
   "\t.param .b32 retval0;\n\tst.param.b32 [param0+0], %r1;\n"
   "\tst.param.b32 [param1+0], %r1;\n"
   "\tcall.uni (retval0), addtwo, (param0, param1);\n"
   "\tld.param.b32 %r2, [retval0+0];\n\t}\n"
   "\tst.param.b32 [func_retval0+0], %r2;\n\tret;\n"
   "$Lzero:\n\tmov.b32 %r2, 7;\n\tst.param.b32 [func_retval0+0], %r2;\n"
   "\tret;\n}\n";

static const char call_site[] =
   "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
   "\tst.param.b32 [param0+0], %r1;\n"
   "\tcall.uni (retval0), pick, (param0);\n"
   "\tld.param.b32 %r2, [retval0+0];\n\t}\n";

static void
test_calls(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *body;
   nir_shader *s;

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %%tid.x;\n%s\tst.global.u32 [%%rd1], %%r2;\n"
           "\tret;\n}\n", call_funcs, call_site);
   s = accepted(ctx, "a call of a function that calls another lowers", body,
                "k");
   if (s) {
      check(count_functions(s) == 1, "a call is inlined: one function is left",
            "%u functions", count_functions(s));
      /* the scalars of a call are variables of the caller (and so values the constants follow), not local memory */
      check(count_intr(s, nir_intrinsic_store_scratch) == 0 && count_intr(s, nir_intrinsic_load_scratch) == 0,
            "the arguments and the return values of a call are variables, not memory", "%u stores, %u loads",
            count_intr(s, nir_intrinsic_store_scratch), count_intr(s, nir_intrinsic_load_scratch));
      /* k: param0 and retval0; pick: param0, param1, retval0 (4 bytes each). */
      check(s->scratch_size == 20, "each .param object of a call has its room",
            "scratch_size %u", s->scratch_size);
   }

   /* The module built whole builds the functions on their own too. */
   {
      char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
      struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
      nir_shader *whole = m ? ptx_to_nir(ctx, m, &diag) : NULL;

      check(whole && count_functions(whole) == 3,
            "the module built whole has its functions and its kernel",
            "%s", diag.msg);
   }

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n"
           "\tsetp.lt.u32 %%p1, %%r1, 3;\n\t@%%p1 bra $Lskip;\n%s%s"
           "$Lskip:\n\tst.global.u32 [%%rd1], %%r2;\n\tret;\n}\n",
      call_funcs, call_site, call_site);
   s = accepted(ctx, "two calls, one behind a branch, lower", body, "k");
   check(s && s->scratch_size == 28, "two call sites have a room each, the "
         "function one", "scratch_size %u", s ? s->scratch_size : 0);

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n"
           "\tsetp.lt.u32 %%p1, %%r1, 3;\n\t@%%p1 bra $Lskip;\n%s"
           "$Lskip:\n\tst.global.u32 [%%rd1], %%r2;\n\tret;\n}\n",
      call_funcs, call_site);
   s = accepted(ctx, "a call behind a branch lowers", body, "k");
   check(s && count_functions(s) == 1, "the branch around the inlined call "
         "is structured", "");

   /* A guarded call, and a function with an array parameter. */
   body = ralloc_asprintf(
      ctx, ".func (.param .b32 rv) sum2(.param .align 4 .b8 v[8])\n"
           "{\n\t.reg .b32 %%r<5>;\n\tld.param.b32 %%r1, [v+0];\n"
           "\tld.param.b32 %%r2, [v+4];\n\tadd.s32 %%r3, %%r1, %%r2;\n"
           "\tst.param.b32 [rv+0], %%r3;\n\tret;\n}\n"
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n"
           "\tmov.b32 %%r2, 0;\n\tsetp.lt.u32 %%p1, %%r1, 3;\n"
           "\t{\n\t.param .align 4 .b8 param0[8];\n\t.param .b32 retval0;\n"
           "\tst.param.b32 [param0+0], %%r1;\n\tst.param.b32 [param0+4], %%r1;\n"
           "\t@%%p1 call.uni (retval0), sum2, (param0);\n"
           "\tld.param.b32 %%r2, [retval0+0];\n\t}\n"
           "\tst.global.u32 [%%rd1], %%r2;\n\tret;\n}\n");
   s = accepted(ctx, "a guarded call with an array argument lowers", body, "k");
   check(s && s->scratch_size == 12, "an array argument takes its bytes",
         "scratch_size %u", s ? s->scratch_size : 0);

   ralloc_free(ctx);
}

/* The shared and local objects of a called function sit beside the kernel's. */
static void
test_call_spaces(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *body;
   nir_shader *s;

   /* The shared and local objects of a function sit beside the kernel's. */
   body = ralloc_asprintf(
      ctx, ".func f()\n{\n\t.shared .align 4 .b8 fs[12];\n"
           "\t.local .align 4 .b8 fl[12];\n\tret;\n}\n"
           ".visible .entry k()\n{\n\t.shared .align 4 .b8 ks[8];\n"
           "\t.local .align 4 .b8 kl[8];\n\tcall.uni f, ();\n\tret;\n}\n");
   {
      struct ptx_nir_out out;

      s = lower_full(ctx, ralloc_asprintf(ctx, "%s", body), "k", &out, &diag);
      check(s && s->info.shared_size == 20 && s->scratch_size == 20,
            "a called function's shared and local objects do not overlap the "
            "kernel's", "shared %u scratch %u", s ? s->info.shared_size : 0,
            s ? s->scratch_size : 0);
   }

   /* A function that no kernel calls takes no room. */
   body = ralloc_asprintf(
      ctx, ".func f()\n{\n\t.shared .align 4 .b8 fs[12];\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tret;\n}\n");
   s = accepted(ctx, "an unused function lowers beside a kernel", body, "k");
   check(s && s->info.shared_size == 0, "an unused function takes no shared "
         "room", "shared %u", s ? s->info.shared_size : 1);
   ralloc_free(ctx);
}

/* A brx after a call reads the .branchtargets of its own function, not those of the callee. */
static void
test_call_then_brx(void)
{
   void *ctx = ralloc_context(NULL);

   accepted(ctx, "a brx.idx after a call finds the .branchtargets of the caller",
            ".func f()\n{\n\t$LF: .branchtargets $LF1;\n\t.reg .b32 %r<2>;\n\tbrx.idx %r1, $LF;\n$LF1:\n\tret;\n}\n"
            ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<3>;\n"
            "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, 1;\n\tcall.uni f, ();\n"
            "\t$L_brx_0: .branchtargets $LA, $LB;\n\tbrx.idx %r1, $L_brx_0;\n"
            "$LA:\n\tmov.u32 %r2, 10;\n\tbra $LE;\n$LB:\n\tmov.u32 %r2, 20;\n"
            "$LE:\n\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n", "k");
   ralloc_free(ctx);
}

static void
test_call_errors(void)
{
   refused("a call of itself with no end is refused",
           ".func f()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n", "k",
           "deeper than the 3 copies of a function that this compiler builds");
   refused("mutual recursion with no end is refused",
           ".func f()\n{\n\tcall.uni g, ();\n\tret;\n}\n"
           ".func g()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n", "k",
           "deeper than the 3 copies of a function that this compiler builds");
   {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      char *text = ralloc_asprintf(ctx, "%s%s", test_header,
         ".func f()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
         ".visible .entry k()\n{\n\tret;\n}\n");
      struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
      nir_shader *whole = m ? ptx_to_nir(ctx, m, &diag) : NULL;

      /* built whole, the copies and the marks are made; the refusal is that of the lowering, which folds the constants */
      check(m && whole && !ptx_nir_lower(whole, m, &diag) && strstr(diag.msg, "deeper than the 3 copies of a function that this compiler builds"),
            "recursion with no end in a module built whole is refused when it is lowered", "%s", diag.msg);
      ralloc_free(ctx);
   }
   refused("a call of a function that is not defined is refused",
           ".visible .entry k()\n{\n\tcall.uni nothing, ();\n\tret;\n}\n", "k",
           "the function nothing is not defined in the module");
   refused("a call of a prototype is refused",
           ".extern .func ext();\n"
           ".visible .entry k()\n{\n\tcall.uni ext, ();\n\tret;\n}\n", "k",
           "the function ext has no body in the module");
   refused("a call of a kernel is refused",
           ".visible .entry a()\n{\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni a, ();\n\tret;\n}\n", "k",
           "a is a kernel: a kernel cannot be called");
   refused("a call through a register is refused",
           ".visible .entry k()\n{\n\t.reg .b64 %rd<2>;\n"
           "\tcall.uni %rd1, ();\n\tret;\n}\n", "k",
           "a call through the register %rd1 is not supported");
   refused("a call with a prototype is refused",
           ".func f()\n{\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, (), proto;\n\tret;\n}\n", "k",
           "has an operand after its arguments");
   refused("a call without a function is refused",
           ".visible .entry k()\n{\n\tcall.uni;\n\tret;\n}\n", "k",
           "does not name a function");
   refused("a call that names a constant is refused",
           ".visible .entry k()\n{\n\tcall.uni 5;\n\tret;\n}\n", "k",
           "does not name a function");
   refused("a call with a return list only is refused",
           ".visible .entry k()\n{\n\tcall.uni (r);\n\tret;\n}\n", "k",
           "does not name a function");

}

static void
test_call_arg_errors(void)
{
   static const char k0[] = ".visible .entry k()\n{\n\t";
   char *t;

   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t{\n\t.param .b32 p0;\n"
      "\t.param .b32 p1;\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (p0);\n\t}\n\tret;\n}\n");
   refused("too few arguments are refused", t, "k",
           "gives 1 argument and the function takes 2");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 p0;\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (p0, p0, p0);\n\t}\n\tret;\n}\n");
   refused("too many arguments are refused", t, "k",
           "gives 3 arguments and the function takes 2");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 p0;\n"
      "\tcall.uni addtwo, (p0, p0);\n\t}\n\tret;\n}\n");
   refused("a missing return value is refused", t, "k",
           "gives 0 return values and the function takes 1");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 p0;\n\t.param .b32 rv;\n"
      "\t.param .b32 rv2;\n\tcall.uni (rv, rv2), addtwo, (p0, p0);\n\t}\n"
      "\tret;\n}\n");
   refused("too many return values are refused", t, "k",
           "gives 2 return values and the function takes 1");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b64 p0;\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (p0, p0);\n\t}\n\tret;\n}\n");
   refused("an argument of the wrong size is refused", t, "k",
           "takes 8 bytes and a of the function takes 4");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (%r1, %r1);\n\t}\n\tret;\n}\n");
   refused("a register argument is refused", t, "k",
           "is not a .param object");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (5, 6);\n\t}\n\tret;\n}\n");
   refused("a constant argument is refused", t, "k", "is not a .param object");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (nope, nope);\n\t}\n\tret;\n}\n");
   refused("an argument that is not declared is refused", t, "k",
           "is not a .param object of the caller");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k(.param .u32 kp)\n{\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (kp, kp);\n\t}\n\tret;\n}\n");
   refused("a kernel parameter as an argument is refused", t, "k",
           "is not a .param object of the caller");
   ralloc_free(t);

   {
      /* More arguments than the parser takes: the parser refuses the list. */
      char big[2048] = "";
      unsigned i;

      strcat(big, k0);
      strcat(big, "call.uni f, (");
      for (i = 0; i < 65; i++)
         strcat(big, i ? ", p" : "p");
      strcat(big, ");\n\tret;\n}\n");
      refused("a call of 65 arguments is refused", big, "k",
              "too many arguments in a call");
   }
   refused("a list outside a call is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tmov.u32 %r1, (%r1);\n\tret;\n}\n", "k", "unexpected operand '('");
   refused("a list inside a list is refused",
           ".func f()\n{\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, ((p));\n\tret;\n}\n", "k",
           "a list element may not be a list");
}

/* ---- dynamic shared memory ---------------------------------------------- */

static void
test_dynamic_shared(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_nir_out out;
   struct ptx_diag diag;
   nir_shader *s;
   nir_intrinsic_instr *st;
   struct ev e = { 0 };

   memset(&out, 0xff, sizeof(out));
   s = lower_full(ctx,
      ".extern .shared .align 16 .b8 smem[];\n"
      ".visible .entry k()\n{\n\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<3>;\n"
      "\t.shared .align 4 .b8 st[20];\n\tmov.u32 %r1, %tid.x;\n"
      "\tmov.u64 %rd2, smem;\n\tst.shared.u32 [%rd2+4], %r1;\n"
      "\tret;\n}\n", "k", &out, &diag);
   check(s != NULL, "a kernel with dynamic shared memory lowers", "%s",
         diag.msg);
   if (s) {
      check(s->info.shared_size == 32, "the static shared memory is padded to "
            "the alignment of the dynamic array", "%u", s->info.shared_size);
      check(out.dynamic_shared && out.dynamic_shared_offset == 32 &&
               out.dynamic_shared_align == 16,
            "the build tells the offset and the alignment of the array",
            "%d %u %u", out.dynamic_shared, out.dynamic_shared_offset,
            out.dynamic_shared_align);
      st = find_intr(s, nir_intrinsic_store_shared, 0);
      check(st && ev_def(&e, st->src[1].ssa) == 36 && !e.bad,
            "the array starts at the end of the static shared memory", "");
   }

   memset(&out, 0xff, sizeof(out));
   s = lower_full(ctx,
      ".visible .entry k()\n{\n\t.shared .align 4 .b8 st[20];\n\tret;\n}\n",
      "k", &out, &diag);
   check(s && !out.dynamic_shared && out.dynamic_shared_offset == 20 &&
            out.dynamic_shared_align == 1,
         "a kernel without dynamic shared memory says so", "%d %u %u",
         out.dynamic_shared, out.dynamic_shared_offset,
         out.dynamic_shared_align);

   s = lower_full(ctx,
      ".extern .shared .align 4 .b8 a[];\n.extern .shared .align 16 .b8 b[];\n"
      ".visible .entry k()\n{\n\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<3>;\n"
      "\t.shared .align 4 .b8 st[4];\n\tmov.u32 %r1, 1;\n"
      "\tmov.u64 %rd1, a;\n\tst.shared.u32 [%rd1], %r1;\n"
      "\tmov.u64 %rd2, b;\n\tst.shared.u32 [%rd2], %r1;\n\tret;\n}\n", "k",
      &out, &diag);
   if (s) {
      nir_intrinsic_instr *s0 = find_intr(s, nir_intrinsic_store_shared, 0);
      nir_intrinsic_instr *s1 = find_intr(s, nir_intrinsic_store_shared, 1);
      struct ev e0 = { 0 }, e1 = { 0 };

      check(s0 && s1 && ev_def(&e0, s0->src[1].ssa) == 16 &&
               ev_def(&e1, s1->src[1].ssa) == 16,
            "two dynamic arrays start at the same address, aligned for both",
            "");
   } else {
      check(false, "two dynamic arrays lower", "%s", diag.msg);
   }

   s = lower_full(ctx,
      ".extern .shared .align 16 .b8 smem[];\n"
      ".visible .entry a()\n{\n\t.shared .align 4 .b8 s[8];\n\tret;\n}\n"
      ".visible .entry b()\n{\n\tret;\n}\n", "a", &out, &diag);
   check(s && out.dynamic_shared_offset == 16, "kernel a of two has its own "
         "offset", "%u", out.dynamic_shared_offset);
   s = lower_full(ctx,
      ".extern .shared .align 16 .b8 smem[];\n"
      ".visible .entry a()\n{\n\t.shared .align 4 .b8 s[8];\n\tret;\n}\n"
      ".visible .entry b()\n{\n\tret;\n}\n", "b", &out, &diag);
   check(s && out.dynamic_shared_offset == 0 && out.dynamic_shared,
         "kernel b of two has its own offset", "%u", out.dynamic_shared_offset);

   refused("an array without a size that is not extern is refused",
           ".shared .align 4 .b8 smem[];\n.visible .entry k()\n{\n\tret;\n}\n",
           "k", "is the dynamic shared memory, which is declared .extern");
   refused("a dynamic array of a type that is not built is refused",
           ".extern .shared .b128 smem[];\n.visible .entry k()\n{\n\tret;\n}\n",
           "k", "the type of the object smem is not supported yet");
   refused("a local array without a size is refused",
           ".visible .entry k()\n{\n\t.local .b8 x[];\n\tret;\n}\n",
           "k", "the object x has no size: it has no size of its own");
   refused("a dynamic array declared twice is refused",
           ".extern .shared .b8 smem[];\n.extern .shared .b8 smem[];\n"
           ".visible .entry k()\n{\n\tret;\n}\n", "k", "is declared twice");
   ralloc_free(ctx);
}

/* ---- the parameter layout, builder and helper alike ----------------------- */

static void
test_param_layout(void)
{
   static const char body[] =
      ".visible .entry k(.param .u8 a, .param .u64 b, .param .u32 c,\n"
      "                  .param .align 16 .b8 d[24], .param .u16 e,\n"
      "                  .param .f64 f, .param .align 2 .b8 g[3],\n"
      "                  .param .u32 h)\n{\n"
      "\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<3>;\n\t.reg .b16 %h<3>;\n"
      "\t.reg .b8 %c<3>;\n"
      "\tmov.u64 %rd0, 0;\n"
      "\tld.param.u8 %c1, [a];\n\tst.global.u8 [%rd0], %c1;\n"
      "\tld.param.u64 %rd1, [b];\n\tst.global.u64 [%rd0], %rd1;\n"
      "\tld.param.u32 %r1, [c];\n\tst.global.u32 [%rd0], %r1;\n"
      "\tld.param.u32 %r2, [d+8];\n\tst.global.u32 [%rd0], %r2;\n"
      "\tld.param.u16 %h1, [e];\n\tst.global.u16 [%rd0], %h1;\n"
      "\tld.param.u64 %rd2, [f];\n\tst.global.u64 [%rd0], %rd2;\n"
      "\tld.param.u8 %c2, [g+2];\n\tst.global.u8 [%rd0], %c2;\n"
      "\tld.param.u32 %r2, [h];\n\tst.global.u32 [%rd0], %r2;\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
   struct ptx_param_slot slots[8];
   uint64_t total = 0;
   nir_shader *s;
   unsigned i, same = 0;
   static const uint64_t want[] = { 0, 8, 16, 32, 56, 64, 72, 76 };
   static const uint64_t access[] = { 0, 8, 16, 40, 56, 64, 74, 76 };

   check(m != NULL, "the parameter layout module parses", "%s", diag.msg);
   if (!m) {
      ralloc_free(ctx);
      return;
   }
   check(ptx_param_layout(m->funcs[0].params, 8, slots, &total, NULL, 0) &&
            total == 80, "ptx_param_layout totals the parameters", "%llu",
         (unsigned long long)total);
   for (i = 0; i < 8; i++)
      same += slots[i].offset == want[i];
   check(same == 8, "ptx_param_layout puts each parameter at its alignment",
         "%u of 8", same);

   s = ptx_to_nak_nir(ctx, m, "k", NULL, NULL, &diag);
   check(s != NULL, "the layout kernel lowers", "%s", diag.msg);
   same = 0;
   for (i = 0; s && i < 8; i++) {
      nir_intrinsic_instr *ld = find_intr(s, nir_intrinsic_ldc_nv, i);

      struct ev e = { 0 };

      if (ld && ev_def(&e, ld->src[1].ssa) == PTX_CBUF_PARAMS + access[i] &&
          !e.bad)
         same++;
   }
   check(same == 8, "the code of the builder reads each parameter where "
         "ptx_param_layout puts it", "%u of 8", same);
   ralloc_free(ctx);
}

void
run_calls(void)
{
   test_calls();
   test_call_spaces();
   test_call_then_brx();
   test_call_errors();
   test_call_arg_errors();
   test_dynamic_shared();
   test_param_layout();
}
