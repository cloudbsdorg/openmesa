/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ptx_nir_div64.h: the NIR builder of libnvptx (CloudBSD fork): the
 * f64 quotient, reciprocal and root in the four roundings (div64.c,
 * sqrt64.c) and the checks of their modifiers.
 */

#ifndef PTX_NIR_DIV64_H_
#define PTX_NIR_DIV64_H_

nir_def *
ptx_nir_div_f64_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, nir_def *a, nir_def *b);

/* CloudBSD fork (Track #3063): like ptx_nir_refuse_modifiers, but .rz, .rm and .rp are not refused (the f64 quotient, reciprocal and root). */
bool
ptx_nir_refuse_modifiers_directed(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* CloudBSD fork (Track #3063): refuse_modifiers for the f32 forms, refuse_modifiers_directed for the f64 forms. */
bool
ptx_nir_refuse_modifiers_float(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);

/* The float rounding the instruction names (.rn, .rz, .rm or .rp); false when it names none. */
bool
ptx_nir_float_rounding(const struct ptx_insn *insn, enum ptx_round *mode);

/* After code that made blocks of its own (the two paths of the f64 division): the block the builder is in is the current one. */
static inline void
ptx_nir_sync_block(struct ptx_nir_ctx *ctx)
{
   if (ctx->block)
      ctx->block = nir_cursor_current_block(ctx->b.cursor);
}

#endif
