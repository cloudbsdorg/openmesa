/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/cvt.c: the NIR builder of libnvptx (CloudBSD fork): cvt, the
 * conversion of a value to another type.
 *
 * A bf16 is the high half of an f32.  NAK has no instruction for NIR's f2bf
 * and bf2f, so the builder writes them out: bf2f is a shift, and f2bf is the
 * integer arithmetic of the rounding the instruction names.  A conversion
 * that would round twice (a 64-bit float or a 32-bit integer to bf16) is
 * refused, not rounded wrong.  The rounding to an integer (rni, rzi, rmi and
 * rpi) of a float is NIR's round-even, trunc, floor and ceil.
 */

#include "ptx_nir_private.h"

/* The rounding a cvt names. */
enum cvt_round {
   CVT_ROUND_NONE,
   CVT_ROUND_RN,  /* to the nearest even value */
   CVT_ROUND_RZ,  /* toward zero */
   CVT_ROUND_RM,  /* toward minus infinity */
   CVT_ROUND_RP,  /* toward plus infinity */
   CVT_ROUND_RNI, /* to an integral value: nearest even, zero, down, up */
   CVT_ROUND_RZI,
   CVT_ROUND_RMI,
   CVT_ROUND_RPI,
};

static const struct {
   const char *name;
   enum cvt_round round;
} cvt_rounds[] = {
   { "rn", CVT_ROUND_RN },   { "rz", CVT_ROUND_RZ },   { "rm", CVT_ROUND_RM },
   { "rp", CVT_ROUND_RP },   { "rni", CVT_ROUND_RNI }, { "rzi", CVT_ROUND_RZI },
   { "rmi", CVT_ROUND_RMI }, { "rpi", CVT_ROUND_RPI },
};

/* What a cvt names besides its two types. */
struct cvt_mode {
   enum cvt_round round;
   const char *round_name;
   bool relu;      /* a negative result is zero */
   bool satfinite; /* an infinity is the largest finite value */
};

/* The bits of a bf16 and of the f32 it is the high half of. */
#define BF16_SIGN         0x8000u
#define BF16_NAN          0x7fffu  /* the canonical NaN */
#define BF16_INF          0x7f80u
#define BF16_MAX          0x7f7fu
#define F32_ABS           0x7fffffffu
#define F32_INF           0x7f800000u
#define F32_LOW_HALF      0xffffu
#define F32_HALF_ULP      0x8000u  /* a tie: half of the bits that are dropped */
#define F32_ROUND_BIAS    0x7fffu  /* the bias of a round to nearest */
#define BF16_SHIFT        16

static bool
is_integral(enum cvt_round round)
{
   return round >= CVT_ROUND_RNI;
}

/* A bf16 as the f32 it holds. */
static nir_def *
bf16_to_f32(struct ptx_nir_ctx *ctx, nir_def *bits)
{
   return nir_ishl_imm(&ctx->b, nir_u2u32(&ctx->b, bits), BF16_SHIFT);
}

/* The bits of a bf16 from an f32 and a rounding. */
static nir_def *
f32_to_bf16(struct ptx_nir_ctx *ctx, nir_def *x, const struct cvt_mode *mode)
{
   nir_builder *b = &ctx->b;
   nir_def *is_nan = nir_ult(b, nir_imm_int(b, F32_INF), nir_iand_imm(b, x, F32_ABS));
   nir_def *kept = nir_ushr_imm(b, x, BF16_SHIFT);
   nir_def *dropped = nir_iand_imm(b, x, F32_LOW_HALF);
   nir_def *neg = nir_ine_imm(b, nir_ushr_imm(b, x, 31), 0);
   nir_def *inexact = nir_ine_imm(b, dropped, 0);
   nir_def *r, *sign;

   switch (mode->round) {
   case CVT_ROUND_RZ:
      r = kept;
      break;
   case CVT_ROUND_RM:
      r = nir_iadd(b, kept, nir_b2i32(b, nir_iand(b, inexact, neg)));
      break;
   case CVT_ROUND_RP:
      r = nir_iadd(b, kept, nir_b2i32(b, nir_iand(b, inexact, nir_inot(b, neg))));
      break;
   default: {
      /* A tie goes to the even side: add the bias and the lowest kept bit. */
      nir_def *bias = nir_iadd_imm(b, nir_iand_imm(b, kept, 1), F32_ROUND_BIAS);

      r = nir_ushr_imm(b, nir_iadd(b, x, bias), BF16_SHIFT);
      break;
   }
   }

   r = nir_u2u16(b, r);
   sign = nir_iand_imm(b, r, BF16_SIGN);

   if (mode->satfinite) {
      nir_def *inf = nir_ieq_imm(b, nir_iand_imm(b, r, ~BF16_SIGN & 0xffffu),
                                 BF16_INF);

      r = nir_bcsel(b, inf, nir_ior_imm(b, sign, BF16_MAX), r);
   }

   if (mode->relu)
      r = nir_bcsel(b, neg, nir_imm_intN_t(b, 0, 16), r);

   return nir_bcsel(b, is_nan, nir_imm_intN_t(b, BF16_NAN, 16), r);
}

/* A float rounded to an integral value of the same type. */
static nir_def *
round_float(struct ptx_nir_ctx *ctx, nir_def *value, enum cvt_round round)
{
   switch (round) {
   case CVT_ROUND_RNI:
      return nir_fround_even(&ctx->b, value);
   case CVT_ROUND_RMI:
      return nir_ffloor(&ctx->b, value);
   case CVT_ROUND_RPI:
      return nir_fceil(&ctx->b, value);
   default:
      return nir_ftrunc(&ctx->b, value);
   }
}

static nir_def *
unsupported(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct cvt_mode *mode, const struct ptx_nir_ty *src,
            const struct ptx_nir_ty *dst)
{
   ptx_nir_fail(ctx, insn->line, "cvt with the rounding %s is not supported yet "
                "from %s to %s", mode->round_name, ptx_type_name(src->type),
                ptx_type_name(dst->type));
   return NULL;
}

/* The float a bf16 conversion goes through: an f32 holding the value. */
static nir_def *
bf16_source(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, nir_def *value,
            const struct ptx_nir_ty *src)
{
   if (src->type == PTX_TYPE_F32)
      return value;
   if (src->type == PTX_TYPE_F16)
      return nir_f2f32(&ctx->b, value);

   /* An integer of 16 bits or less is exact in an f32, a wider one is not. */
   if (!src->is_float && src->bits <= 16)
      return src->is_signed ? nir_i2f32(&ctx->b, value) :
                              nir_u2f32(&ctx->b, value);

   ptx_nir_fail(ctx, insn->line, "cvt to bf16 from a %u-bit %s is not supported "
                "yet: it would round twice, convert it to f32 first",
                src->bits, src->is_float ? "float" : "integer");
   return NULL;
}

/* A float, an f32 or narrower, converted to the type of the result. */
static nir_def *
from_f32(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, nir_def *f,
         const struct cvt_mode *mode, const struct ptx_nir_ty *src,
         const struct ptx_nir_ty *dst)
{
   nir_builder *b = &ctx->b;

   if (dst->type == PTX_TYPE_BF16)
      return f32_to_bf16(ctx, f, mode);
   if (dst->type == PTX_TYPE_F32)
      return f;
   if (dst->type == PTX_TYPE_F64)
      return nir_f2f64(b, f);
   if (dst->type == PTX_TYPE_F16) {
      if (mode->round == CVT_ROUND_RZ)
         return nir_build_alu1(b, nir_op_f2f16_rtz, f);
      if (mode->round == CVT_ROUND_RM || mode->round == CVT_ROUND_RP)
         return unsupported(ctx, insn, mode, src, dst);
      return nir_build_alu1(b, nir_op_f2f16_rtne, f);
   }

   if (mode->round == CVT_ROUND_RZ || mode->round == CVT_ROUND_RM ||
       mode->round == CVT_ROUND_RP)
      return unsupported(ctx, insn, mode, src, dst);

   if (is_integral(mode->round))
      f = round_float(ctx, f, mode->round);
   return dst->is_signed ? nir_f2iN(b, f, dst->bits) : nir_f2uN(b, f, dst->bits);
}

/* A float converted to another float, or rounded to an integral value. */
static nir_def *
float_to_float(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
               nir_def *value, const struct cvt_mode *mode,
               const struct ptx_nir_ty *src, const struct ptx_nir_ty *dst)
{
   nir_builder *b = &ctx->b;
   bool directed = mode->round == CVT_ROUND_RZ || mode->round == CVT_ROUND_RM ||
                   mode->round == CVT_ROUND_RP;

   if (is_integral(mode->round)) {
      if (src->bits != dst->bits) {
         ptx_nir_fail(ctx, insn->line, "cvt with the rounding %s needs the "
                      "same float type on both sides", mode->round_name);
         return NULL;
      }
      return round_float(ctx, value, mode->round);
   }

   /* A narrowing needs its rounding: to nearest, or toward zero to f16. */
   if (directed && src->bits > dst->bits) {
      if (dst->type == PTX_TYPE_F16 && mode->round == CVT_ROUND_RZ)
         return nir_build_alu1(b, nir_op_f2f16_rtz, value);
      return unsupported(ctx, insn, mode, src, dst);
   }

   return nir_f2fN(b, value, dst->bits);
}

/* An integer converted to a float or to another integer. */
static nir_def *
from_integer(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             nir_def *value, const struct cvt_mode *mode,
             const struct ptx_nir_ty *src, const struct ptx_nir_ty *dst)
{
   nir_builder *b = &ctx->b;
   bool directed = mode->round == CVT_ROUND_RZ || mode->round == CVT_ROUND_RM ||
                   mode->round == CVT_ROUND_RP;

   /* An integer to a float with a directed rounding is not always exact. */
   if (dst->is_float && (directed || is_integral(mode->round)))
      return unsupported(ctx, insn, mode, src, dst);
   if (dst->is_float && src->is_signed)
      return nir_i2fN(b, value, dst->bits);
   if (dst->is_float)
      return nir_u2fN(b, value, dst->bits);
   if (src->is_signed)
      return nir_i2iN(b, value, dst->bits);

   return nir_u2uN(b, value, dst->bits);
}

/* The value converted from the type of the source to the one of the result. */
static nir_def *
convert_value(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              nir_def *value, const struct cvt_mode *mode,
              const struct ptx_nir_ty *src, const struct ptx_nir_ty *dst)
{
   /* The rounding to an integral value has no exact form with a bf16 here. */
   if (is_integral(mode->round) &&
       (dst->type == PTX_TYPE_BF16 ||
        (src->type == PTX_TYPE_BF16 && dst->is_float)))
      return unsupported(ctx, insn, mode, src, dst);

   if (src->type == PTX_TYPE_BF16 && dst->type == PTX_TYPE_BF16)
      return value;

   if (src->type == PTX_TYPE_BF16)
      return from_f32(ctx, insn, bf16_to_f32(ctx, value), mode, src, dst);

   if (dst->type == PTX_TYPE_BF16) {
      nir_def *f = bf16_source(ctx, insn, value, src);

      return f ? f32_to_bf16(ctx, f, mode) : NULL;
   }

   if (src->is_float && dst->is_float)
      return float_to_float(ctx, insn, value, mode, src, dst);
   if (src->is_float)
      return from_f32(ctx, insn, value, mode, src, dst);

   return from_integer(ctx, insn, value, mode, src, dst);
}

/* A modifier of cvt the builder knows: a type, a rounding or a flag. */
static bool
known_modifier(const char *mod)
{
   struct ptx_nir_ty ty;
   unsigned i;

   if (ptx_nir_ty_of_modifier(mod, &ty) || !strcmp(mod, "relu") ||
       !strcmp(mod, "satfinite"))
      return true;

   for (i = 0; i < ARRAY_SIZE(cvt_rounds); i++) {
      if (!strcmp(mod, cvt_rounds[i].name))
         return true;
   }

   return false;
}

/* The rounding and the flags of a cvt: one rounding at most. */
static bool
cvt_mode_of(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            struct cvt_mode *mode)
{
   unsigned i, j;

   memset(mode, 0, sizeof(*mode));
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *mod = insn->modifiers[i];

      for (j = 0; j < ARRAY_SIZE(cvt_rounds); j++) {
         if (strcmp(mod, cvt_rounds[j].name))
            continue;
         if (mode->round != CVT_ROUND_NONE) {
            ptx_nir_fail(ctx, insn->line, "the instruction cvt names two "
                         "roundings, %s and %s", mode->round_name, mod);
            return false;
         }
         mode->round = cvt_rounds[j].round;
         mode->round_name = cvt_rounds[j].name;
      }
      mode->relu |= !strcmp(mod, "relu");
      mode->satfinite |= !strcmp(mod, "satfinite");
      if (!known_modifier(mod)) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction cvt "
                      "is not supported yet", mod);
         return false;
      }
   }

   return true;
}

/* The types of a cvt: the type modifiers name the destination, then the source. */
static bool
cvt_types(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          struct ptx_nir_ty *dst, struct ptx_nir_ty *src)
{
   bool have_dst = false, have_src = false;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      struct ptx_nir_ty ty;

      if (!ptx_nir_ty_of_modifier(insn->modifiers[i], &ty))
         continue;

      if (!have_dst) {
         *dst = ty;
         have_dst = true;
      } else if (!have_src) {
         *src = ty;
         have_src = true;
      }
   }

   if (!have_dst) {
      ptx_nir_fail(ctx, insn->line, "the instruction cvt does not name the type of "
                            "its result");
      return false;
   }

   if (!have_src)
      *src = *dst;

   return true;
}

/* The modifiers of cvt that change the value and that the builder lacks. */
static bool
refuse_mods(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const unsupported_mods[] = { "sat", "cc", "rna", "ftz" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(unsupported_mods); i++) {
      if (ptx_nir_has_modifier(insn, unsupported_mods[i])) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction cvt "
                      "is not supported yet", unsupported_mods[i]);
         return false;
      }
   }

   return true;
}

/* Write the converted value to the result register, extended to its width. */
static bool
store_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, nir_def *r,
             const struct ptx_nir_ty *dst)
{
   struct ptx_nir_ty reg_ty;

   if (!ptx_nir_reg_ty(ctx, insn->operands[0].name, &reg_ty, insn->line))
      return false;
   if (reg_ty.bits < dst->bits) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: cvt writes "
                   "%u bits", insn->operands[0].name, reg_ty.bits, dst->bits);
      return false;
   }
   /* A wider register takes the value extended by its sign; a float keeps its bits. */
   if (reg_ty.bits > dst->bits) {
      r = dst->is_float ? nir_u2uN(&ctx->b, r, reg_ty.bits) :
                          ptx_nir_widen(ctx, r, dst, reg_ty.bits);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* cvt: the conversion of a value. */
bool
ptx_nir_lower_cvt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty dst, src;
   struct cvt_mode mode;
   nir_def *value, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !refuse_mods(ctx, insn) ||
       !cvt_mode_of(ctx, insn, &mode))
      return false;

   if (!cvt_types(ctx, insn, &dst, &src))
      return false;

   if (dst.type == PTX_TYPE_F16X2 || dst.type == PTX_TYPE_BF16X2 ||
       src.type == PTX_TYPE_F16X2 || src.type == PTX_TYPE_BF16X2) {
      ptx_nir_fail(ctx, insn->line, "the packed half conversion of cvt is not "
                            "supported yet: convert the halves one by one");
      return false;
   }

   if ((mode.relu || mode.satfinite) && dst.type != PTX_TYPE_BF16) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction cvt is "
                   "not supported yet for a result that is not bf16",
                   mode.relu ? "relu" : "satfinite");
      return false;
   }

   value = ptx_nir_operand_value(ctx, &insn->operands[1], &src, insn);
   if (!value)
      return false;

   /*
    * CloudBSD fork: a conversion that touches a float is exact too: the
    * value of a float must not change under a pass of NIR.
    */
   if (src.is_float || dst.is_float || mode.round != CVT_ROUND_NONE) {
      uint32_t saved = ctx->b.fp_math_ctrl;

      ctx->b.fp_math_ctrl |= nir_fp_exact;
      r = convert_value(ctx, insn, value, &mode, &src, &dst);
      ctx->b.fp_math_ctrl = saved;
   } else {
      r = convert_value(ctx, insn, value, &mode, &src, &dst);
   }
   if (!r)
      return false;

   return store_result(ctx, insn, r, &dst);
}
