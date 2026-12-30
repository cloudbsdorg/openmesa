/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/cvt.c: the NIR builder of libnvptx (CloudBSD fork): cvt, the
 * conversion of a value to another type, with the integer roundings and the
 * extension of a narrow result to its register.
 */

#include <math.h>

#include "ptx_nir_insns.h"

/*
 * A float to an integer: the result is clamped to the range of the type, and a
 * NaN gives zero when the source is not f64 and the result is not 64 bits, the
 * lowest bit of the width otherwise (the notes of cvt).  The conversion of NIR
 * is undefined outside the range, so the range is decided here.
 */
static nir_def *
float_to_integer(struct ptx_nir_ctx *ctx, nir_def *value,
                 const struct ptx_nir_ty *src, const struct ptx_nir_ty *dst)
{
   nir_builder *b = &ctx->b;
   unsigned width = dst->bits;
   uint64_t top = 1ull << (width - 1);
   double hi = ldexp(1.0, dst->is_signed ? width - 1 : width);
   double lo = dst->is_signed ? -ldexp(1.0, width - 1) : 0.0;
   uint64_t max = dst->is_signed ? top - 1 : (width == 64 ? ~0ull : (1ull << width) - 1);
   uint64_t min = dst->is_signed ? top : 0;
   bool one_bit = src->type == PTX_TYPE_F64 || width == 64;
   nir_def *conv = dst->is_signed ? nir_f2iN(b, value, width) : nir_f2uN(b, value, width);
   nir_def *r;

   /*
    * CloudBSD fork (Track #3063): lo as a float of the source is -inf when the source is f16 and the result 32 or 64 bits (-2^31 is
    * not an f16), and no value is below -inf: the test is "lo is at least the value", which -inf passes.
    */
   r = nir_bcsel(b, nir_fge(b, nir_imm_floatN_t(b, lo, src->bits), value),
                 nir_imm_intN_t(b, min, width), conv);
   r = nir_bcsel(b, nir_fge(b, value, nir_imm_floatN_t(b, hi, src->bits)),
                 nir_imm_intN_t(b, max, width), r);
   return nir_bcsel(b, nir_fneu(b, value, value),
                    nir_imm_intN_t(b, one_bit ? (dst->is_signed ? min : top) : 0, width), r);
}

/* The value converted from the type of the source to the one of the result. */
static nir_def *
convert_value(struct ptx_nir_ctx *ctx, nir_def *value,
              const struct ptx_nir_ty *src, const struct ptx_nir_ty *dst)
{
   /*
    * A bf16 is a float whose NIR value is its bits.  NAK has no f2bf and no
    * bf2f, so the conversions are made from the bits (bf16.c).  A bf16 goes
    * to another type through f32, which holds every bf16 exactly.  A value
    * goes to bf16 in one rounding: an f32 directly, an f64 with the round to
    * odd (bf16.c), and an integer of up to 32 bits through f64, which holds
    * it exactly (the f32 would round twice).  A 64-bit integer has no exact
    * float to go through: cvt refuses it before it gets here.
    */
   if (src->type == PTX_TYPE_BF16 || dst->type == PTX_TYPE_BF16) {
      const struct ptx_nir_ty f32 = { 32, true, true, PTX_TYPE_F32 };
      const struct ptx_nir_ty f64 = { 64, true, true, PTX_TYPE_F64 };

      if (src->type == PTX_TYPE_BF16) {
         value = ptx_nir_bf16_to_f32(&ctx->b, value);
         return convert_value(ctx, value, &f32, dst);
      }
      if (src->type == PTX_TYPE_F32)
         return ptx_nir_f32_to_bf16(&ctx->b, value);
      if (src->type == PTX_TYPE_F64)
         return ptx_nir_f64_to_bf16(&ctx->b, value);
      value = convert_value(ctx, value, src, &f64);
      return ptx_nir_f64_to_bf16(&ctx->b, value);
   }

   if (src->is_float && dst->is_float)
      return nir_f2fN(&ctx->b, value, dst->bits);
   if (src->is_float)
      return float_to_integer(ctx, value, src, dst);
   if (dst->is_float && src->is_signed)
      return nir_i2fN(&ctx->b, value, dst->bits);
   if (dst->is_float)
      return nir_u2fN(&ctx->b, value, dst->bits);
   if (src->is_signed)
      return nir_i2iN(&ctx->b, value, dst->bits);

   return nir_u2uN(&ctx->b, value, dst->bits);
}

/*
 * The type modifiers of cvt name the destination and then the source; with
 * one only, the source is the destination.  False when there is none.
 */
static bool
cvt_types(const struct ptx_insn *insn, struct ptx_nir_ty *dst,
          struct ptx_nir_ty *src)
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

   if (have_dst && !have_src)
      *src = *dst;

   return have_dst;
}

/* The integer rounding modifiers of cvt, in the order of the table of the ISA. */
enum cvt_irnd {
   CVT_IRND_NONE,
   CVT_IRND_RNI, /* nearest, ties to even */
   CVT_IRND_RZI, /* toward zero */
   CVT_IRND_RMI, /* toward negative infinity */
   CVT_IRND_RPI, /* toward positive infinity */
};

static enum cvt_irnd
cvt_irnd_of(const struct ptx_insn *insn)
{
   static const struct {
      const char *name;
      enum cvt_irnd mode;
   } modes[] = {
      { "rni", CVT_IRND_RNI }, { "rzi", CVT_IRND_RZI },
      { "rmi", CVT_IRND_RMI }, { "rpi", CVT_IRND_RPI },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(modes); i++) {
      if (ptx_nir_has_modifier(insn, modes[i].name))
         return modes[i].mode;
   }
   return CVT_IRND_NONE;
}

/* The modifiers cvt understands besides its types: the roundings it builds, and .ftz. */
static const char *const cvt_modifiers[] = { "rn", "rni", "rzi", "rmi", "rpi", "ftz" };

/*
 * Every modifier of cvt is a type or one it builds: a word it does not know
 * (a scale, a relu, a saturation to finite) changes the value, and is refused
 * instead of being dropped.  The roundings are counted for every instruction
 * in ptx_nir_refuse_modifiers_but.
 */
static bool
cvt_modifiers_known(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;

   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      bool known = ptx_nir_ty_of_modifier(insn->modifiers[i], &ty);

      for (unsigned k = 0; !known && k < ARRAY_SIZE(cvt_modifiers); k++)
         known = !strcmp(insn->modifiers[i], cvt_modifiers[k]);
      if (!known) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction cvt is not "
                               "supported yet", insn->modifiers[i]);
         return false;
      }
   }
   return true;
}

/*
 * The ISA (the integer notes of cvt): integer rounding is for a float source
 * that goes to an integer, or to a float of the same size (the value is
 * rounded to an integer); it is illegal in all other instances.
 */
static bool
cvt_rounding_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_ty *dst, const struct ptx_nir_ty *src)
{
   bool same_size_float = dst->is_float && src->is_float && dst->type == src->type;

   if (cvt_irnd_of(insn) == CVT_IRND_NONE || (src->is_float && (!dst->is_float || same_size_float)))
      return true;

   ptx_nir_fail(ctx, insn->line, "an integer rounding (.rni, .rzi, .rmi, .rpi) of "
                         "cvt goes with a float source that is converted to an "
                         "integer or to a float of the same type, not %s from %s",
                ptx_type_name(dst->type), ptx_type_name(src->type));
   return false;
}

/* The source rounded to an integer by the mode of the instruction. */
static nir_def *
cvt_round(struct ptx_nir_ctx *ctx, enum cvt_irnd mode, nir_def *value)
{
   switch (mode) {
   case CVT_IRND_RNI: return nir_fround_even(&ctx->b, value);
   case CVT_IRND_RZI: return nir_ftrunc(&ctx->b, value);
   case CVT_IRND_RMI: return nir_ffloor(&ctx->b, value);
   case CVT_IRND_RPI: return nir_fceil(&ctx->b, value);
   case CVT_IRND_NONE: break;
   }
   return value;
}

static bool
is_bit_type(enum ptx_type type)
{
   return type >= PTX_TYPE_B8 && type <= PTX_TYPE_B128; /* the bit types are in a row */
}

/* The forms of cvt the builder does not lower are refused, with the way out. */
static bool
cvt_forms_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_nir_ty *dst, const struct ptx_nir_ty *src)
{
   /* The ISA has no bit types for cvt: .dtype and .atype are u, s and f types. */
   if (is_bit_type(dst->type) || is_bit_type(src->type)) {
      ptx_nir_fail(ctx, insn->line, "cvt has no bit types (.b8 to .b64): write "
                            "the .u or .s type of the same width");
      return false;
   }

   if (dst->type == PTX_TYPE_F16X2 || dst->type == PTX_TYPE_BF16X2 ||
       src->type == PTX_TYPE_F16X2 || src->type == PTX_TYPE_BF16X2) {
      ptx_nir_fail(ctx, insn->line, "the packed half conversion of cvt is not "
                            "supported yet: convert the halves one by one");
      return false;
   }

   if (!cvt_modifiers_known(ctx, insn) || !cvt_rounding_ok(ctx, insn, dst, src))
      return false;

   /* CloudBSD fork: a 64-bit integer to bf16 would round twice (bf16.c). */
   if (dst->type == PTX_TYPE_BF16 && !src->is_float && src->bits > 32) {
      ptx_nir_fail(ctx, insn->line, "a conversion of a 64-bit integer to bf16 "
                            "is not supported: no float holds it exactly, so "
                            "a rounding to f64 first could give a wrong last "
                            "bit; write cvt.rn.f64.s64 (or .u64) and then "
                            "cvt.rn.bf16.f64 yourself if that error is "
                            "acceptable");
      return false;
   }

   if (ptx_nir_has_modifier(insn, "ftz") && src->type != PTX_TYPE_F32) {
      ptx_nir_fail(ctx, insn->line, "cvt.ftz is the form of an f32 source "
                            "(cvt.ftz.dtype.f32), and this one converts %s "
                            "from %s: drop .ftz", ptx_type_name(dst->type),
                   ptx_type_name(src->type));
      return false;
   }

   return true;
}

/* cvt: the conversion of a value. */
/*
 * The source of a cvt.  The ISA (9.4.1) says that an operand wider than the
 * type of the instruction is read in its low bits: a cvt of a 64-bit
 * register to a 32-bit type reads the low 32 bits of the register.
 */
static nir_def *
cvt_source(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           const struct ptx_nir_ty *src)
{
   struct ptx_nir_ty reg_ty;
   nir_def *value;

   if (!src->is_float && insn->operands[1].kind == PTX_OPERAND_REG &&
       ptx_nir_reg_ty(ctx, insn->operands[1].name, &reg_ty, insn->line) &&
       reg_ty.bits > src->bits) {
      value = ptx_nir_operand_value(ctx, &insn->operands[1], &reg_ty, insn);
      if (!value)
         return NULL;
      return convert_value(ctx, value, &reg_ty, src);
   }

   return ptx_nir_operand_value(ctx, &insn->operands[1], src, insn);
}

/*
 * A result narrower than its register (cvt.s8 into a .b16 register) fills the
 * register: sign-extended for a signed type, zero-extended otherwise (the ISA
 * 9.4.1, the notes of the table of the register sizes).
 */
static nir_def *
extend_to_register(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   nir_def *r, const struct ptx_nir_ty *dst)
{
   struct ptx_nir_ty reg_ty;

   if (dst->is_float || !ptx_nir_reg_ty(ctx, insn->operands[0].name, &reg_ty, insn->line) ||
       reg_ty.bits <= r->bit_size)
      return r;

   return dst->is_signed ? nir_i2iN(&ctx->b, r, reg_ty.bits)
                         : nir_u2uN(&ctx->b, r, reg_ty.bits);
}

bool
ptx_nir_lower_cvt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty dst, src;
   nir_def *value, *r;
   bool ftz;

   /* CloudBSD fork: the 8-bit and 4-bit float formats (cvtf8.c) */
   if (ptx_nir_is_cvt_f8(insn))
      return ptx_nir_lower_cvt_f8(ctx, insn);
   /* two f32 into the halves of a register (cvtpack.c) */
   if (insn->noperands == 3)
      return ptx_nir_lower_cvt_pack(ctx, insn);
   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_refuse_modifiers_but(ctx, insn, false, true))
      return false;

   if (!cvt_types(insn, &dst, &src)) {
      ptx_nir_fail(ctx, insn->line, "the instruction cvt does not name the type of "
                            "its result");
      return false;
   }

   if (!cvt_forms_ok(ctx, insn, &dst, &src))
      return false;

   ftz = ptx_nir_has_modifier(insn, "ftz");
   value = cvt_source(ctx, insn, &src);
   if (!value)
      return false;
   if (src.type == PTX_TYPE_BF16 && cvt_irnd_of(insn) != CVT_IRND_NONE) {
      /* a bf16 is its bits in NIR: it is an f32 before it is rounded */
      value = ptx_nir_bf16_to_f32(&ctx->b, value);
      src = (struct ptx_nir_ty){ 32, true, true, PTX_TYPE_F32 };
   }

   /*
    * The .ftz of cvt is the form of an f32 source (cvt.ftz.dtype.f32): it
    * flushes the denormals of the input and of the result.
    */
   if (ftz)
      value = ptx_nir_flush_denormal(ctx, value, &src);

   /*
    * CloudBSD fork: a conversion that touches a float is exact too: the
    * value of a float must not change under a pass of NIR.
    */
   if (src.is_float || dst.is_float) {
      uint32_t saved = ctx->b.fp_math_ctrl;

      ctx->b.fp_math_ctrl |= nir_fp_exact;
      value = cvt_round(ctx, cvt_irnd_of(insn), value);
      r = convert_value(ctx, value, &src, &dst);
      ctx->b.fp_math_ctrl = saved;
   } else {
      r = convert_value(ctx, value, &src, &dst);
   }

   if (ftz && ptx_nir_has_ftz_form(&dst))
      r = ptx_nir_flush_denormal(ctx, r, &dst);

   r = extend_to_register(ctx, insn, r, &dst);
   if (!r)
      return false;

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
