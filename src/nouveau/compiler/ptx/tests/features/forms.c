/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/forms.c: the feature test of libnvptx: every form of the table of
 * middle/forms.c, for every target the compiler knows.  A target below the
 * first one of the form is refused, with the form and the first target in
 * the diagnostic; the first target and the ones above take it.
 */

#include "features_test.h"

/* The targets the compiler knows (chips/sm*x.c), in ascending order. */
static const unsigned all_sms[] = {
   50, 52, 53, 60, 61, 62, 70, 72, 75, 80, 86, 87, 89, 90, 100, 101, 103,
   110, 120, 121,
};

static const char mma_regs[] =
   ".reg .b32 %r<16>; .reg .b64 %rd<4>;\n";

/* One program of each form; the body is what a kernel of that form holds. */
static const struct {
   enum ptx_nir_isa_form form;
   const char *body;
} programs[PTX_NIR_ISA_FORM_COUNT] = {
   { PTX_NIR_ISA_FORM_MMA_F16_K16,
     "mma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
     "{%r1,%r2,%r3,%r4},{%r5,%r6,%r7,%r8},{%r9,%r10},{%r1,%r2,%r3,%r4};" },
   { PTX_NIR_ISA_FORM_MMA_S8_K32,
     "mma.sync.aligned.m16n8k32.row.col.s32.s8.s8.s32 "
     "{%r1,%r2,%r3,%r4},{%r5,%r6,%r7,%r8},{%r9,%r10},{%r1,%r2,%r3,%r4};" },
   { PTX_NIR_ISA_FORM_LDMATRIX,
     "ldmatrix.sync.aligned.m8n8.x1.shared.b16 {%r1},[%rd1];" },
   { PTX_NIR_ISA_FORM_CP_ASYNC,
     "cp.async.ca.shared.global [%rd1],[%rd2],4;" },
   { PTX_NIR_ISA_FORM_GRIDDEPCONTROL, "griddepcontrol.wait;" },
   { PTX_NIR_ISA_FORM_MATCH_SYNC, "match.any.sync.b32 %r1,%r2,0xffffffff;" },
   { PTX_NIR_ISA_FORM_REDUX_SYNC, "redux.sync.add.u32 %r1,%r2,0xffffffff;" },
   { PTX_NIR_ISA_FORM_DP4A, "dp4a.u32.u32 %r1,%r2,%r3,%r4;" },
   { PTX_NIR_ISA_FORM_FENCE, "fence.sc.gpu;" },
   { PTX_NIR_ISA_FORM_MUL_F16, "mul.rn.f16x2 %r1,%r2,%r3;" },
};

/* What the PTX ISA says, written here and not read from the table of
 * middle/forms.c: the first target of each form (Target ISA Notes of the
 * instruction) and the words the refusal names it by. */
static const struct {
   unsigned first;
   const char *label;
} expected[PTX_NIR_ISA_FORM_COUNT] = {
   [PTX_NIR_ISA_FORM_MMA_F16_K16] = { 80, "mma.m16n8k16" },
   [PTX_NIR_ISA_FORM_MMA_S8_K32] = { 80, "mma.m16n8k32" },
   [PTX_NIR_ISA_FORM_LDMATRIX] = { 75, "ldmatrix" },
   [PTX_NIR_ISA_FORM_CP_ASYNC] = { 80, "cp.async" },
   [PTX_NIR_ISA_FORM_GRIDDEPCONTROL] = { 90, "griddepcontrol" },
   [PTX_NIR_ISA_FORM_MATCH_SYNC] = { 70, "match.sync" },
   [PTX_NIR_ISA_FORM_REDUX_SYNC] = { 80, "redux.sync" },
   [PTX_NIR_ISA_FORM_DP4A] = { 61, "dp4a" },
   [PTX_NIR_ISA_FORM_FENCE] = { 70, "fence" },
   [PTX_NIR_ISA_FORM_MUL_F16] = { 53, "mul" },
};

static void
test_forms(void)
{
   void *ctx = ralloc_context(NULL);
   unsigned f, i;

   for (f = 0; f < PTX_NIR_ISA_FORM_COUNT; f++) {
      unsigned first = expected[f].first;
      char cite[16];

      snprintf(cite, sizeof(cite), "sm_%u", first);
      check(programs[f].form == f &&
               ptx_nir_isa_form_first_sm(programs[f].form) == first &&
               strstr(ptx_nir_isa_form_source(programs[f].form), cite) != NULL,
            "the first target of the table is the one of the ISA, and its source cites it",
            "form %u: table %u, ISA %u", f, ptx_nir_isa_form_first_sm(programs[f].form), first);
      for (i = 0; i < ARRAY_SIZE(all_sms); i++) {
         struct ptx_diag diag = { 0 };
         char want[64];
         char *text = ralloc_asprintf(ctx,
            ".version 8.8\n.target sm_%u\n.address_size 64\n"
            ".visible .entry k()\n{\n%s\n%s\nret;\n}\n", all_sms[i],
            mma_regs, programs[f].body);
         struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
         nir_shader *low = m ? ptx_to_nak_nir(ctx, m, "k", NULL, NULL, &diag)
                             : NULL;

         snprintf(want, sizeof(want), "needs a target of sm_%u or higher",
                  first);
         if (all_sms[i] < first)
            check(low == NULL && strstr(diag.msg, want) != NULL &&
                     strstr(diag.msg, expected[f].label) != NULL,
                  "a target below the first one of the form is refused",
                  "form %u sm_%u: got '%s'", f, all_sms[i],
                  low ? "a shader" : diag.msg);
         else
            check(low != NULL, "the first target and the ones above take the form",
                  "form %u sm_%u: '%s'", f, all_sms[i], diag.msg);
      }
   }
   /* a value outside the table has no first target and no source */
   check(ptx_nir_isa_form_first_sm(PTX_NIR_ISA_FORM_COUNT) == 0 &&
            ptx_nir_isa_form_source(PTX_NIR_ISA_FORM_COUNT) == NULL &&
            ptx_nir_isa_form_first_sm((enum ptx_nir_isa_form)-1) == 0,
         "a form outside the table has no first target", "");
   ralloc_free(ctx);
}

void
run_forms(void)
{
   test_forms();
}
