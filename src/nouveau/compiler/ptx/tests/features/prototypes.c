/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/prototypes.c: the feature test of libnvptx: a function whose
 * prototype comes ahead of its definition.
 *
 * The compiler writes the prototype of every function ahead of the code and
 * the definition later in the module.  A call names the definition, in
 * whichever order the module has the two, and a prototype with no definition
 * behind it is still refused.
 */

#include "features_test.h"

static const char proto_first[] =
   ".weak .func (.param .b32 rv) late(.param .b32 a);\n";

static const char proto_define[] =
   ".weak .func (.param .b32 rv) late(.param .b32 a)\n"
   "{\n\t.reg .b32 %r<3>;\n\tld.param.b32 %r1, [a];\n"
   "\tadd.s32 %r2, %r1, 1;\n\tst.param.b32 [rv+0], %r2;\n\tret;\n}\n";

static const char proto_kernel[] =
   ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
   "\t.reg .b32 %r<4>;\n\tld.param.u64 %rd1, [p];\n"
   "\tmov.u32 %r1, %tid.x;\n"
   "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
   "\tst.param.b32 [param0+0], %r1;\n"
   "\tcall.uni (retval0), late, (param0);\n"
   "\tld.param.b32 %r2, [retval0+0];\n\t}\n"
   "\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n";

static void
check_order(const char *name, const char *first, const char *second,
            const char *third)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   char *text = ralloc_asprintf(ctx, "%s%s%s%s", first, second, third,
                                proto_kernel);
   char *whole = ralloc_asprintf(ctx, "%s%s", test_header, text);
   nir_shader *s;

   s = accepted(ctx, name, text, "k");
   check(s && count_functions(s) == 1,
         "the definition is the function that is inlined",
         "%u functions", s ? count_functions(s) : 0);

   {
      struct ptx_module *m = ptx_parse(ctx, whole, strlen(whole), &diag);
      nir_shader *w = m ? ptx_to_nir(ctx, m, &diag) : NULL;

      check(w != NULL, "a module built whole in the same order lowers",
            "%s", m ? diag.msg : "parse failed");
   }
   ralloc_free(ctx);
}

static void
test_prototype_first(void)
{
   check_order("a call of a function whose prototype comes first lowers",
               proto_first, proto_define, "");
   check_order("a call of a function whose definition comes first lowers",
               proto_define, proto_first, "");
   check_order("a call of a function with a prototype on each side lowers",
               proto_first, proto_define, proto_first);
}

static void
test_prototype_alone(void)
{
   refused("a prototype with no definition behind it is refused",
           ".weak .func (.param .b32 rv) late(.param .b32 a);\n"
           ".visible .entry k()\n{\n\t.param .b32 param0;\n"
           "\t.param .b32 retval0;\n"
           "\tcall.uni (retval0), late, (param0);\n\tret;\n}\n", "k",
           "the function late has no body in the module");
}

void
run_prototypes(void)
{
   test_prototype_first();
   test_prototype_alone();
}
