/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ftz.c: the NIR builder of libnvptx (CloudBSD fork): the flush of
 * denormals that the .ftz forms of the ISA ask for.
 *
 * A float of the registers of the builder is its bits, so the flush reads the
 * magnitude of the bits of the width of the type: a denormal is a magnitude
 * below the smallest normal, and it goes to the zero of its sign.  The packed
 * f16x2 flushes each half.
 */

#include <assert.h>

#include "ptx_nir_insns.h"

/* The bits of a float of a width: its sign, and the smallest normal magnitude. */
struct float_bits {
   uint64_t sign;
   uint64_t min_normal;
};

static const struct float_bits f16_bits = { PTX_NIR_F16_SIGN, PTX_NIR_F16_MIN_NORMAL };
static const struct float_bits f32_bits = { PTX_NIR_F32_SIGN, PTX_NIR_F32_MIN_NORMAL };

/* One float (given as bits) of the width of x: a denormal goes to the zero of its sign. */
static nir_def *
flush_one(struct ptx_nir_ctx *ctx, nir_def *x, const struct float_bits *fb)
{
   nir_builder *b = &ctx->b;
   nir_def *mag = nir_iand_imm(b, x, fb->sign - 1);

   return nir_bcsel(b, nir_ult_imm(b, mag, fb->min_normal),
                    nir_iand_imm(b, x, fb->sign), x);
}

/*
 * Flush the denormals of a float of a type (given as bits): each half of an
 * f16x2, the one value of the other floats, each to the zero of its sign.
 */
nir_def *
ptx_nir_flush_denormal(struct ptx_nir_ctx *ctx, nir_def *x, const struct ptx_nir_ty *ty)
{
   nir_builder *b = &ctx->b;
   nir_def *lo, *hi;

   if (ty->type == PTX_TYPE_F16X2) {
      lo = flush_one(ctx, nir_iand_imm(b, x, 0xffff), &f16_bits);
      hi = flush_one(ctx, nir_ushr_imm(b, x, 16), &f16_bits);
      return nir_ior(b, lo, nir_ishl_imm(b, hi, 16));
   }

   /* The types with no form of ftz are refused before this is asked. */
   assert(ptx_nir_has_ftz_form(ty));
   return flush_one(ctx, x, ty->type == PTX_TYPE_F16 ? &f16_bits : &f32_bits);
}

/* The forms of ftz of a float type: f32, f16 and f16x2 have one. */
bool
ptx_nir_has_ftz_form(const struct ptx_nir_ty *ty)
{
   return ty->type == PTX_TYPE_F32 || ty->type == PTX_TYPE_F16 ||
          ty->type == PTX_TYPE_F16X2;
}
