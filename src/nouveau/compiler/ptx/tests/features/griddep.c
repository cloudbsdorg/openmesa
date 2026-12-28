/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/griddep.c: the feature test of libnvptx: griddepcontrol.  The
 * compiler builds both actions to nothing (the launch contract does the
 * rest); the test checks the forms the ISA names, and the refusals.
 */

#include "features_test.h"

#define GRIDDEP_HEAD ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<2>;\n"

/* A kernel with the instruction between a load and a store of the same address. */
static const struct {
   const char *what;
   const char *insn;
} griddep_forms[] = {
   { "griddepcontrol.launch_dependents builds", "griddepcontrol.launch_dependents;" },
   { "griddepcontrol.wait builds", "griddepcontrol.wait;" },
};

static void
test_griddep_builds(void)
{
   for (unsigned i = 0; i < ARRAY_SIZE(griddep_forms); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(ctx, GRIDDEP_HEAD
         "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%r1, 7;\n\t%s\n"
         "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", griddep_forms[i].insn);
      unsigned shown = 0;

      /* the instruction changes no value: the store keeps what was moved */
      check(eval_case(body, "k", 7, &shown, "%s", griddep_forms[i].insn),
            griddep_forms[i].what, "");
      ralloc_free(ctx);
   }
}

static void
test_griddep_refused(void)
{
   static const struct ptx_refusal cases[] = {
      { "griddepcontrol without an action", "griddepcontrol;",
        "griddepcontrol needs the one action .launch_dependents or .wait, not 0 modifiers" },
      { "griddepcontrol with two actions", "griddepcontrol.wait.launch_dependents;",
        "griddepcontrol needs the one action .launch_dependents or .wait, not 2 modifiers" },
      { "griddepcontrol with another action", "griddepcontrol.arrive;",
        "griddepcontrol needs the one action .launch_dependents or .wait, not 1 modifiers" },
      { "griddepcontrol with an operand", "griddepcontrol.wait %r1;",
        "the instruction griddepcontrol takes 0 operands, not 1" },
   };
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag = { 0 };
   char *text = ralloc_asprintf(ctx, ".version 8.0\n.target sm_80\n.address_size 64\n"
                                ".visible .entry k()\n{\n\tgriddepcontrol.wait;\n\tret;\n}\n");
   struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
   nir_shader *low = m ? ptx_to_nak_nir(ctx, m, "k", NULL, NULL, &diag) : NULL;

   refused_table(cases, ARRAY_SIZE(cases));
   check(low == NULL && strstr(diag.msg, "griddepcontrol needs a target of sm_90 or higher"),
         "griddepcontrol below sm_90 is refused", "got '%s'", low ? "a shader" : diag.msg);
   ralloc_free(ctx);
}

void
run_griddep(void)
{
   test_griddep_builds();
   test_griddep_refused();
}
