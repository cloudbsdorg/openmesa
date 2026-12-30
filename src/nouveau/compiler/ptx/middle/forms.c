/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/forms.c: the first target of the forms of the ISA whose generation
 * NAK's encoders assume (CloudBSD fork).  One table, one check: a builder
 * asks ptx_nir_require_isa_form for its form, and a module whose .target is
 * older is refused with the name of the form and the first target that has
 * it, before the encoders see an instruction a generation does not have (the
 * encoders assert it, which ends the compiler with a fault instead of a
 * refusal).
 *
 * Source of every row: the PTX ISA 9.5 "Target ISA Notes" of the
 * instruction named in the row.
 */

#include "ptx_nir_private.h"

static const struct ptx_nir_isa_form_row {
   const char *name;
   unsigned sm;
   const char *source;
} form_rows[PTX_NIR_ISA_FORM_COUNT] = {
   [PTX_NIR_ISA_FORM_MMA_F16_K16] = { "mma.m16n8k16 on f16", 80,
      "mma, Target ISA Notes: .f16 type mma with .m16n8k16 requires sm_80" },
   [PTX_NIR_ISA_FORM_MMA_S8_K32] = { "mma.m16n8k32 on s8 or u8", 80,
      "mma, Target ISA Notes: .u8/.s8 mma with .m16n8k16 and .m16n8k32 requires sm_80" },
   [PTX_NIR_ISA_FORM_LDMATRIX] = { "ldmatrix", 75,
      "ldmatrix, Target ISA Notes: requires sm_75" },
   [PTX_NIR_ISA_FORM_CP_ASYNC] = { "cp.async", 80,
      "cp.async, Target ISA Notes: requires sm_80" },
   [PTX_NIR_ISA_FORM_GRIDDEPCONTROL] = { "griddepcontrol", 90,
      "griddepcontrol, Target ISA Notes: requires sm_90" },
   [PTX_NIR_ISA_FORM_MATCH_SYNC] = { "match.sync", 70,
      "match.sync, Target ISA Notes: requires sm_70" },
   [PTX_NIR_ISA_FORM_REDUX_SYNC] = { "redux.sync", 80,
      "redux.sync, Target ISA Notes: requires sm_80" },
   [PTX_NIR_ISA_FORM_DP4A] = { "dp4a", 61,
      "dp4a, Target ISA Notes: requires sm_61" },
   [PTX_NIR_ISA_FORM_MUL_F16] = { "mul on f16x2", 53,
      "mul, Target ISA Notes: the half-precision forms need sm_53" },
   [PTX_NIR_ISA_FORM_FENCE] = { "fence", 70,
      "membar and fence, Target ISA Notes: fence requires sm_70 (membar needs sm_20)" },
};

/* A value outside the table has no first target: 0, NULL, and a refusal. */
static bool
valid_form(enum ptx_nir_isa_form form)
{
   return (unsigned)form < PTX_NIR_ISA_FORM_COUNT;
}

unsigned
ptx_nir_isa_form_first_sm(enum ptx_nir_isa_form form)
{
   return valid_form(form) ? form_rows[form].sm : 0;
}

const char *
ptx_nir_isa_form_source(enum ptx_nir_isa_form form)
{
   return valid_form(form) ? form_rows[form].source : NULL;
}

bool
ptx_nir_require_isa_form(struct ptx_nir_ctx *ctx, unsigned line,
                         enum ptx_nir_isa_form form)
{
   if (!valid_form(form)) {
      ptx_nir_fail(ctx, line, "internal error: a form that is not in the table of forms");
      return false;
   }
   return ptx_nir_require_sm(ctx, line, form_rows[form].sm,
                             form_rows[form].name);
}
