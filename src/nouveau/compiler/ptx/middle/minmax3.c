/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/minmax3.c: the NIR builder of libnvptx (CloudBSD fork): min and max
 * of three f32 values.
 *
 * PTX ISA, max{.ftz}{.NaN}{.abs}.f32 d, a, b, c (sm_100, PTX 8.8; min is the
 * same): the result is the two-input rule applied to a and b, and then to
 * that result and c.  The two-input rule returns the other operand when one
 * is NaN (both NaN: NaN), +0.0 is larger than -0.0, and with .NaN a NaN in
 * either operand gives NaN.  .abs takes the absolute value of the three
 * inputs first, .ftz flushes the denormal inputs and the result to the zero
 * of their sign.  .xorsign is not a form of three inputs.  Every NaN result
 * is the one bit pattern 0x7fffffff.
 */

#include "ptx_nir_insns.h"

/* The first target of min and max with three inputs (the PTX ISA: sm_100). */
#define PTX_NIR_SM_MINMAX3 100

/* The canonical NaN of the results. */
#define CANONICAL_NAN 0x7fffffffu

/* The rule for two inputs, for max or for min. */
static nir_def *
pick(nir_builder *b, nir_def *x, nir_def *y, bool is_max, bool nan_wins)
{
   nir_def *x_nan = nir_fneu(b, x, x), *y_nan = nir_fneu(b, y, y);
   nir_def *zero = nir_imm_float(b, 0.0f);
   nir_def *better = is_max ? nir_flt(b, y, x) : nir_flt(b, x, y);
   nir_def *m = nir_bcsel(b, better, x, y);
   nir_def *both_zero = nir_iand(b, nir_feq(b, x, zero), nir_feq(b, y, zero));
   /* +0.0 is larger than -0.0: a max is -0.0 only if both are, a min is +0.0 only if both are */
   nir_def *signs = is_max ? nir_iand(b, x, y) : nir_ior(b, x, y);

   m = nir_bcsel(b, both_zero, signs, m);
   if (nan_wins)
      return nir_bcsel(b, nir_ior(b, x_nan, y_nan), nir_imm_int(b, CANONICAL_NAN), m);
   return nir_bcsel(b, x_nan, y, nir_bcsel(b, y_nan, x, m));
}

/* min or max with a third input. */
bool
ptx_nir_is_minmax3(const struct ptx_insn *insn)
{
   return insn->noperands == 4 && (ptx_nir_is_op(insn, "min") || ptx_nir_is_op(insn, "max"));
}

static bool
minmax3_forms_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const struct ptx_nir_ty *ty)
{
   static const char *const refused[] = { "xorsign", "relu", "sat", "rn", "rz", "rm", "rp" };

   if (!ptx_nir_require_sm(ctx, insn->line, PTX_NIR_SM_MINMAX3, insn->opcode))
      return false;
   if (ty->type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "%s with three inputs exists for f32 only", insn->opcode);
      return false;
   }
   if (!ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;
   for (unsigned i = 0; i < ARRAY_SIZE(refused); i++) {
      if (ptx_nir_has_modifier(insn, refused[i])) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s is not a form of %s with three "
                               "inputs: it takes .ftz, .NaN and .abs", refused[i], insn->opcode);
         return false;
      }
   }
   return true;
}

bool
ptx_nir_lower_minmax3(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_builder *b = &ctx->b;
   bool is_max = !strcmp(insn->opcode, "max");
   bool ftz = ptx_nir_has_modifier(insn, "ftz"), nan_wins = ptx_nir_has_modifier(insn, "NaN");
   bool use_abs = ptx_nir_has_modifier(insn, "abs");
   nir_def *in[3], *r;
   uint32_t saved = b->fp_math_ctrl;

   if (!ptx_nir_ty_of_insn(ctx, insn, &ty) || !minmax3_forms_ok(ctx, insn, &ty))
      return false;
   for (unsigned i = 0; i < ARRAY_SIZE(in); i++) {
      in[i] = ptx_nir_operand_value(ctx, &insn->operands[i + 1], &ty, insn);
      if (!in[i])
         return false;
   }

   b->fp_math_ctrl = nir_fp_exact;
   for (unsigned i = 0; i < ARRAY_SIZE(in); i++) {
      in[i] = ftz ? ptx_nir_flush_denormal(ctx, in[i], &ty) : in[i];
      in[i] = use_abs ? nir_fabs(b, in[i]) : in[i];
   }
   r = pick(b, pick(b, in[0], in[1], is_max, nan_wins), in[2], is_max, nan_wins);
   r = nir_bcsel(b, nir_fneu(b, r, r), nir_imm_int(b, CANONICAL_NAN), r);
   r = ftz ? ptx_nir_flush_denormal(ctx, r, &ty) : r;
   b->fp_math_ctrl = saved;

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
