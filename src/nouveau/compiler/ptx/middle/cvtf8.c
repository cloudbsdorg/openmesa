/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/cvtf8.c: the NIR builder of libnvptx (CloudBSD fork): cvt.rn.satfinite
 * of two f32 into the two bytes of a b16 register (e4m3x2, e5m2x2) or the two
 * nibbles of a byte (e2m1x2).
 *
 * PTX ISA 9.7.10.24 (cvt), Description: "When converting two .f32 inputs to
 * .e4m3x2/.e5m2x2/.ue5m3x2, each input is converted to the specified format, and
 * the converted values are packed in the destination operand d such that the
 * value converted from input a is stored in the upper 8 bits of d and the value
 * converted from input b is stored in the lower 8 bits of d."  For e2m1x2 the
 * same with the upper and lower 4 bits of d.
 *
 * The rounding is to nearest even on the grid of the format, done on the bits
 * of the f32 with integers (NAK has no instruction for these formats).  A value
 * whose magnitude is above the largest finite one of the format gives that
 * largest value with the sign of the input (the .satfinite rule of 9.7.10.24:
 * "If the absolute value of input (ignoring sign) is greater than MAX_NORM of
 * the specified destination format, then the result is sign-preserved
 * MAX_NORM"), which takes the infinities too.  A NaN gives a NaN of the format
 * for e4m3x2 and e5m2x2 and the positive MAX_NORM for e2m1x2 ("For .e2m1x2 ...
 * NaN results are converted to positive MAX_NORM").
 */

#include "ptx_nir_insns.h"

/* The first target of .e4m3x2 and .e5m2x2 (9.7.10.24, Target ISA Notes: "cvt with .e4m3x2/.e5m2x2 requires sm89 or higher"). */
#define PTX_NIR_SM_CVT_F8 89

/*
 * The first target of .e2m1x2 (9.7.10.24, Target ISA Notes: "cvt.rn.satfinite{.relu}.{e2m1x2/...}.f32 is supported on
 * sm_100a, sm_101a (renamed sm_110a), sm_120a, and on the family-specific sm_100f, sm_101f, sm_120f or higher in the same
 * family"): an architecture-specific or family-specific target of the Blackwell generation.
 */
#define PTX_NIR_SM_CVT_E2M1 100

#define F16_BITS 16
#define F16_MANT_BITS 10
#define F16_MANT_MASK 0x3ffu
#define F16_EXP_BIAS 15
#define F16_EXP_BITS 5
#define F16_SIGN_SHIFT 15
#define F16_NAN 0x7fffu
#define E4M3_MBITS 3
#define F32_MANT_BITS 23
#define F32_EXP_BIAS 127
#define F32_ABS_MASK 0x7fffffffu
#define F32_MANT_MASK 0x007fffffu
#define F32_IMPLICIT_ONE 0x00800000u
#define F32_INF_BITS 0x7f800000u
/* The shift that no value of the grid below the normal range of the target needs more than: past it everything is under half the step. */
#define SUBNORMAL_SHIFT_CAP 25
/* The bits of an f32 with a mantissa of 24 bits that are the exponent offset of the subnormal grid: 23 plus the bias, plus the first exponent. */
#define SUBNORMAL_SHIFT_BASE (F32_MANT_BITS + F32_EXP_BIAS + 1)

struct f8_fmt {
   const char *name;     /* the type modifier: e4m3x2 */
   unsigned ebits;
   unsigned mbits;
   unsigned max_code;    /* the pattern of MAX_NORM, without the sign */
   unsigned nan_code;    /* what a NaN gives, without the sign: a NaN of the format, or MAX_NORM */
   unsigned lane_bits;   /* the width of one converted value in the destination */
   unsigned min_sm;
   bool needs_arch;      /* the target must be sm_Na or sm_Nf */
};

/* e4m3: 448 = 1.75 * 2^8 is the largest, S.1111.111 the NaN, no infinity.  e5m2: 57344, S.11111.11 a NaN.  e2m1: 6.0, no NaN. */
static const struct f8_fmt f8_formats[] = {
   { "e4m3x2", 4, 3, 0x7e, 0x7f, 8, PTX_NIR_SM_CVT_F8, false },
   { "e5m2x2", 5, 2, 0x7b, 0x7f, 8, PTX_NIR_SM_CVT_F8, false },
   { "e2m1x2", 2, 1, 0x07, 0x07, 4, PTX_NIR_SM_CVT_E2M1, true },
};

static const struct f8_fmt *
f8_format_named(const char *name)
{
   for (unsigned k = 0; k < ARRAY_SIZE(f8_formats); k++) {
      if (!strcmp(name, f8_formats[k].name))
         return &f8_formats[k];
   }
   return NULL;
}

static const struct f8_fmt *
f8_format(const struct ptx_insn *insn)
{
   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      const struct f8_fmt *fmt = f8_format_named(insn->modifiers[i]);

      if (fmt)
         return fmt;
   }
   return NULL;
}

/* Does the instruction name one of the formats? */
bool
ptx_nir_is_cvt_f8(const struct ptx_insn *insn)
{
   return f8_format(insn) != NULL;
}

static unsigned
exp_bias(const struct f8_fmt *fmt)
{
   return (1u << (fmt->ebits - 1)) - 1;
}

/* The f32 pattern of MAX_NORM: the exponent and the mantissa of its code moved to the f32 fields. */
static uint32_t
max_norm_f32_bits(const struct f8_fmt *fmt)
{
   unsigned exp = fmt->max_code >> fmt->mbits, man = fmt->max_code & ((1u << fmt->mbits) - 1);

   return ((F32_EXP_BIAS - exp_bias(fmt) + exp) << F32_MANT_BITS) | (man << (F32_MANT_BITS - fmt->mbits));
}

/* The increment of a round to nearest even: the bits dropped are above half, or at half with an odd kept part. */
static nir_def *
round_up(nir_builder *b, nir_def *dropped, nir_def *half, nir_def *kept)
{
   nir_def *odd = nir_ine_imm(b, nir_iand_imm(b, kept, 1), 0);

   return nir_b2i32(b, nir_ior(b, nir_ult(b, half, dropped), nir_iand(b, nir_ieq(b, dropped, half), odd)));
}

/* The code of the magnitude when the target has a normal number there: the f32 exponent and mantissa cut and rebased. */
static nir_def *
normal_code(nir_builder *b, const struct f8_fmt *fmt, nir_def *mag)
{
   unsigned shift = F32_MANT_BITS - fmt->mbits;
   nir_def *kept = nir_ushr_imm(b, mag, shift);
   nir_def *dropped = nir_iand_imm(b, mag, (1u << shift) - 1);
   nir_def *up = round_up(b, dropped, nir_imm_int(b, 1u << (shift - 1)), kept);

   return nir_iadd_imm(b, nir_iadd(b, kept, up), -(int64_t)((F32_EXP_BIAS - exp_bias(fmt)) << fmt->mbits));
}

/* The code of the magnitude below the normal range: the mantissa of 24 bits divided by the step of the subnormal grid. */
static nir_def *
subnormal_code(nir_builder *b, const struct f8_fmt *fmt, nir_def *mag)
{
   nir_def *exp = nir_ushr_imm(b, mag, F32_MANT_BITS);
   nir_def *mant = nir_ior_imm(b, nir_iand_imm(b, mag, F32_MANT_MASK), F32_IMPLICIT_ONE);
   nir_def *shift = nir_umin(b, nir_isub(b, nir_imm_int(b, SUBNORMAL_SHIFT_BASE - exp_bias(fmt) - fmt->mbits), exp),
                             nir_imm_int(b, SUBNORMAL_SHIFT_CAP));
   nir_def *quot = nir_ushr(b, mant, shift);
   nir_def *dropped = nir_iand(b, mant, nir_iadd_imm(b, nir_ishl(b, nir_imm_int(b, 1), shift), -1));
   nir_def *half = nir_ishl(b, nir_imm_int(b, 1), nir_iadd_imm(b, shift, -1));

   return nir_iadd(b, quot, round_up(b, dropped, half, quot));
}

/* One f32 (its bits) as the code of the format, with the sign in the top bit of the code. */
static nir_def *
encode_one(nir_builder *b, const struct f8_fmt *fmt, nir_def *bits)
{
   nir_def *mag = nir_iand_imm(b, bits, F32_ABS_MASK);
   nir_def *exp = nir_ushr_imm(b, mag, F32_MANT_BITS);
   nir_def *sign = nir_ishl_imm(b, nir_ushr_imm(b, bits, 31), fmt->ebits + fmt->mbits);
   nir_def *below_normal = nir_ult_imm(b, exp, F32_EXP_BIAS + 1 - exp_bias(fmt));
   nir_def *code = nir_bcsel(b, below_normal, subnormal_code(b, fmt, mag), normal_code(b, fmt, mag));

   code = nir_bcsel(b, nir_ugt_imm(b, mag, max_norm_f32_bits(fmt)), nir_imm_int(b, fmt->max_code), code);
   code = nir_ior(b, code, sign);
   return nir_bcsel(b, nir_ugt_imm(b, mag, F32_INF_BITS), nir_imm_int(b, fmt->nan_code), code);
}

/* The f16 pattern of a code (no sign): the exponent rebased, or a subnormal of the format renormalised. */
static nir_def *
half_of_code(nir_builder *b, const struct f8_fmt *fmt, nir_def *code)
{
   unsigned bias = exp_bias(fmt);
   nir_def *exp = nir_ushr_imm(b, code, fmt->mbits);
   nir_def *man = nir_iand_imm(b, code, (1u << fmt->mbits) - 1);
   nir_def *normal = nir_ior(b, nir_ishl_imm(b, nir_iadd_imm(b, exp, F16_EXP_BIAS - bias), F16_MANT_BITS),
                             nir_ishl_imm(b, man, F16_MANT_BITS - fmt->mbits));
   nir_def *top = nir_ufind_msb(b, man);
   nir_def *sub_exp = nir_iadd_imm(b, top, F16_EXP_BIAS + 1 - bias - fmt->mbits);
   nir_def *sub_man = nir_iand_imm(b, nir_ishl(b, man, nir_isub_imm(b, F16_MANT_BITS, top)), F16_MANT_MASK);
   nir_def *sub = nir_bcsel(b, nir_ieq_imm(b, man, 0), nir_imm_int(b, 0),
                            nir_ior(b, nir_ishl_imm(b, sub_exp, F16_MANT_BITS), sub_man));

   /* e5m2 has the exponents of the half: its subnormals are subnormals of the half and the exponent field copies */
   if (fmt->ebits == F16_EXP_BITS)
      return normal;
   return nir_bcsel(b, nir_ieq_imm(b, exp, 0), sub, normal);
}

/* One lane (sign and code) as the f16 pattern; the NaN of e4m3 is the NaN of the half. */
static nir_def *
decode_one(nir_builder *b, const struct f8_fmt *fmt, nir_def *lane)
{
   unsigned sign_shift = fmt->ebits + fmt->mbits;
   nir_def *code = nir_iand_imm(b, lane, (1u << sign_shift) - 1);
   nir_def *sign = nir_ishl_imm(b, nir_ushr_imm(b, lane, sign_shift), F16_SIGN_SHIFT);
   nir_def *h = nir_ior(b, half_of_code(b, fmt, code), sign);

   if (fmt->mbits == E4M3_MBITS)
      h = nir_bcsel(b, nir_ieq_imm(b, code, fmt->nan_code), nir_ior(b, sign, nir_imm_int(b, F16_NAN)), h);
   return h;
}

/* cvt.rn.f16x2.f8x2type d, a: the upper lane of a is the upper half of d (9.7.10.24, Description). */
static bool
lower_decode(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const struct f8_fmt *fmt)
{
   nir_builder *b = &ctx->b;
   struct ptx_nir_ty src;
   nir_def *a, *hi, *lo;
   unsigned lane_mask = (1u << fmt->lane_bits) - 1;

   if (!ptx_nir_reg_ty(ctx, insn->operands[1].name, &src, insn->line)) {
      ptx_nir_fail(ctx, insn->line, "cvt.rn.f16x2.%s takes a register as its source", fmt->name);
      return false;
   }
   a = ptx_nir_operand_value(ctx, &insn->operands[1], &src, insn);
   if (!a)
      return false;
   a = nir_u2u32(b, a);
   hi = decode_one(b, fmt, nir_iand_imm(b, nir_ushr_imm(b, a, fmt->lane_bits), lane_mask));
   lo = decode_one(b, fmt, nir_iand_imm(b, a, lane_mask));
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, nir_ior(b, nir_ishl_imm(b, hi, F16_BITS), lo), insn->line);
}

/* Does every target of the module have the first target of the format, as an architecture-specific one when the format asks? */
static bool
targets_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const struct f8_fmt *fmt, bool decode)
{
   char what[64];

   snprintf(what, sizeof(what), decode ? "cvt.rn.f16x2.%s" : "cvt.rn.satfinite.%s.f32", fmt->name);
   if (!ptx_nir_require_sm(ctx, insn->line, fmt->min_sm, what))
      return false;
   for (unsigned i = 0; fmt->needs_arch && i < ctx->module->ntargets; i++) {
      if (!ctx->module->targets[i].suffix) {
         ptx_nir_fail(ctx, insn->line, "%s needs an architecture-specific or family-specific target "
                                       "(sm_100a, sm_120a, sm_100f ...), and the module targets %s", what,
                      ctx->module->targets[i].name);
         return false;
      }
   }
   return true;
}

/* The modifiers: .rn, the format and the types of the sources, and nothing else; the encode needs .satfinite too. */
static bool
modifiers_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, const struct f8_fmt *fmt, bool decode)
{
   const char *src_type = decode ? "f16x2" : "f32"; /* the type of the result of a decode, of the sources of an encode */
   bool rn = false, sat = false, src = false;

   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      rn |= !strcmp(m, "rn");
      sat |= !strcmp(m, "satfinite");
      src |= !strcmp(m, src_type);
      if (strcmp(m, "rn") && strcmp(m, src_type) && strcmp(m, fmt->name) && (decode || strcmp(m, "satfinite"))) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the cvt %s %s is not supported yet: only %s", m,
                      decode ? "from" : "to", fmt->name,
                      decode ? "cvt.rn.f16x2.<format> d, a" : "cvt.rn.satfinite.<format>.f32 d, a, b");
         return false;
      }
   }
   if (!rn || !src || (!decode && (!sat || insn->noperands != 3)) || (decode && insn->noperands != 2)) {
      ptx_nir_fail(ctx, insn->line, "the cvt %s %s is built as %s only (the ISA makes the rounding%s mandatory for it)",
                   decode ? "from" : "to", fmt->name,
                   decode ? "cvt.rn.f16x2.<format> d, a" : "cvt.rn.satfinite.<format>.f32 d, a, b",
                   decode ? "" : " and .satfinite");
      return false;
   }
   return true;
}

/* The first type the instruction names is the destination: a half type there is a decode (bf16x2 is refused by name). */
static bool
first_type_is_half(const struct ptx_insn *insn)
{
   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "f16x2") || !strcmp(m, "bf16x2"))
         return true;
      if (!strcmp(m, "f32") || f8_format_named(m))
         return false;
   }
   return false;
}

bool
ptx_nir_lower_cvt_f8(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const struct f8_fmt *fmt = f8_format(insn);
   bool decode = first_type_is_half(insn);
   struct ptx_nir_ty f32 = { 32, true, true, PTX_TYPE_F32 };
   nir_def *hi, *lo;

   if (!modifiers_ok(ctx, insn, fmt, decode) || !targets_ok(ctx, insn, fmt, decode))
      return false;
   if (decode)
      return lower_decode(ctx, insn, fmt);
   if (!ptx_nir_check_form(ctx, insn, 3, true))
      return false;
   hi = ptx_nir_operand_value(ctx, &insn->operands[1], &f32, insn);
   lo = ptx_nir_operand_value(ctx, &insn->operands[2], &f32, insn);
   if (!hi || !lo)
      return false;
   hi = nir_ishl_imm(&ctx->b, encode_one(&ctx->b, fmt, hi), fmt->lane_bits);
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_u2uN(&ctx->b, nir_ior(&ctx->b, hi, encode_one(&ctx->b, fmt, lo)), 2 * fmt->lane_bits),
                               insn->line);
}
