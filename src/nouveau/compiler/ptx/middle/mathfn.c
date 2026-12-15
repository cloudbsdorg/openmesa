/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/mathfn.c: the NIR builder of libnvptx (CloudBSD fork): the
 * approximate functions of PTX (ex2, lg2, sin, cos, rsqrt, tanh) and testp.
 *
 * The approximate forms are the hardware's: NIR's fexp2, flog2, fsin, fcos,
 * frsq and ftanh are the operations NAK maps to the multi-function unit (MUFU),
 * so each form is one NIR operation.  Their precision is the ISA's stated
 * one, not IEEE; the feature test says what it holds them to.  The ISA's
 * .ftz flushes a denormal operand and a denormal result to zero.
 *
 * testp reads the class of a float from its bits: no float comparison is
 * involved, so it does not depend on how the denormals are treated.
 */

#include "ptx_nir_private.h"

#include <stdio.h>

/* The first sm that has tanh.approx.f32 (the PTX ISA). */
#define PTX_TANH_MIN_SM 75

/* The approximate functions of the module. */
static const struct {
   const char *name;
   nir_op op;
   bool has_f64;  /* the f64 form exists */
   bool has_ftz;  /* the .ftz form exists */
} fmaths[] = {
   { "ex2", nir_op_fexp2, false, true },
   { "lg2", nir_op_flog2, false, true },
   { "sin", nir_op_fsin, false, true },
   { "cos", nir_op_fcos, false, true },
   { "rsqrt", nir_op_frsq, true, true },
   { "tanh", nir_op_ftanh, false, false },
};

/* The magnitude bits of a float of the type: everything but the sign. */
static uint64_t
magnitude_mask(unsigned bits)
{
   return BITFIELD64_MASK(bits - 1);
}

/* The smallest normal of the type, as bits: the exponent field's lowest. */
static uint64_t
min_normal_bits(unsigned bits)
{
   return bits == 64 ? 1ull << 52 : 1ull << 23;
}

/* Flush a denormal float of the width (given as bits) to the zero of its sign. */
static nir_def *
flush_bits(nir_builder *b, nir_def *x, unsigned bits)
{
   nir_def *mag = nir_iand_imm(b, x, magnitude_mask(bits));

   return nir_bcsel(b, nir_ult_imm(b, mag, min_normal_bits(bits)),
                    nir_iand_imm(b, x, ~magnitude_mask(bits) & BITFIELD64_MASK(bits)),
                    x);
}

/* The number of the sm of the module's first target, or 0 when it has none. */
static unsigned
target_sm(const struct ptx_nir_ctx *ctx)
{
   const struct ptx_module *m = ctx->module;
   unsigned sm = 0;

   if (!m || m->ntargets == 0 || sscanf(m->targets[0].name, "sm_%u", &sm) != 1)
      return 0;

   return sm;
}

/* The checks of one approximate function; its row of the table goes to row. */
static bool
check_fmath_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 struct ptx_nir_ty *ty, unsigned *row, bool *ftz)
{
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, ty))
      return false;

   for (i = 0; i < ARRAY_SIZE(fmaths); i++) {
      if (!strcmp(insn->opcode, fmaths[i].name))
         break;
   }
   *row = i;

   if (ty->type != PTX_TYPE_F32 &&
       !(ty->type == PTX_TYPE_F64 && fmaths[i].has_f64)) {
      ptx_nir_fail(ctx, insn->line, "%s.approx takes %s (the type is %s)",
                   insn->opcode, fmaths[i].has_f64 ? "f32 or f64" : "f32",
                   ptx_type_name(ty->type));
      return false;
   }

   *ftz = ptx_nir_has_modifier(insn, "ftz");
   if (!ptx_nir_has_modifier(insn, "approx")) {
      ptx_nir_fail(ctx, insn->line, "%s needs the form .approx: write %s.approx",
                   insn->opcode, insn->opcode);
      return false;
   }
   if (*ftz && !fmaths[i].has_ftz) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s has no .ftz form",
                   insn->opcode);
      return false;
   }
   if (insn->nmodifiers != (*ftz ? 3u : 2u)) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s has no modifier but "
                            ".approx, .ftz and its type", insn->opcode);
      return false;
   }

   if (fmaths[i].op == nir_op_ftanh && target_sm(ctx) &&
       target_sm(ctx) < PTX_TANH_MIN_SM) {
      ptx_nir_fail(ctx, insn->line, "tanh.approx.f32 needs sm_%u or newer "
                            "(the target is sm_%u)", PTX_TANH_MIN_SM,
                   target_sm(ctx));
      return false;
   }

   return true;
}

/*
 * ex2, lg2, sin, cos, rsqrt and tanh, each ".approx" (and ".ftz").  The
 * hardware operation is exact in the model of the builder; the ISA's error
 * bounds are those of the instruction, not ours to add.
 */
bool
ptx_nir_lower_fmath(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_builder *b = &ctx->b;
   uint32_t saved = b->fp_math_ctrl;
   unsigned row;
   bool ftz;
   nir_def *x, *r;

   if (!check_fmath_form(ctx, insn, &ty, &row, &ftz))
      return false;

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   if (ftz)
      x = flush_bits(b, x, ty.bits);

   b->fp_math_ctrl |= nir_fp_exact;
   r = nir_build_alu1(b, fmaths[row].op, x);
   b->fp_math_ctrl = saved;

   if (ftz)
      r = flush_bits(b, r, ty.bits);

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* The classes of testp: the name of the test and how it reads the fields. */
enum testp_class {
   TESTP_FINITE,
   TESTP_INFINITE,
   TESTP_NUMBER,
   TESTP_NOTANUMBER,
   TESTP_NORMAL,
   TESTP_SUBNORMAL,
   TESTP_NCLASSES,
};

static const char *const testp_names[TESTP_NCLASSES] = {
   [TESTP_FINITE] = "finite", [TESTP_INFINITE] = "infinite",
   [TESTP_NUMBER] = "number", [TESTP_NOTANUMBER] = "notanumber",
   [TESTP_NORMAL] = "normal", [TESTP_SUBNORMAL] = "subnormal",
};

/* The class the instruction names, or TESTP_NCLASSES when it names none. */
static enum testp_class
testp_class_of(const struct ptx_insn *insn)
{
   unsigned i;

   for (i = 0; i < TESTP_NCLASSES; i++) {
      if (ptx_nir_has_modifier(insn, testp_names[i]))
         return i;
   }

   return TESTP_NCLASSES;
}

/* Does the class hold for the float x of the width (its bits)? */
static nir_def *
testp_holds(nir_builder *b, enum testp_class cls, nir_def *x, unsigned bits)
{
   uint64_t mag_mask = magnitude_mask(bits);
   uint64_t exp_mask = bits == 64 ? 0x7ffull << 52 : 0xffull << 23;
   nir_def *exp_all = nir_ieq_imm(b, nir_iand_imm(b, x, exp_mask), exp_mask);
   nir_def *exp_zero = nir_ieq_imm(b, nir_iand_imm(b, x, exp_mask), 0);
   nir_def *mant_zero = nir_ieq_imm(b, nir_iand_imm(b, x, ~exp_mask & mag_mask), 0);

   switch (cls) {
   case TESTP_FINITE:
      return nir_inot(b, exp_all);
   case TESTP_INFINITE:
      return nir_iand(b, exp_all, mant_zero);
   case TESTP_NUMBER:
      return nir_ior(b, nir_inot(b, exp_all), mant_zero);
   case TESTP_NOTANUMBER:
      return nir_iand(b, exp_all, nir_inot(b, mant_zero));
   case TESTP_NORMAL:
      return nir_iand(b, nir_inot(b, exp_all), nir_inot(b, exp_zero));
   default:
      return nir_iand(b, exp_zero, nir_inot(b, mant_zero));
   }
}

/*
 * testp.op.f32 and testp.op.f64: the class of a float, as a predicate.  The
 * operations are finite, infinite, number, notanumber, normal and subnormal,
 * and testp has no other modifier.
 */
bool
ptx_nir_lower_testp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   enum testp_class cls;
   nir_def *x, *r;

   if (!ptx_nir_check_form(ctx, insn, 2, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   if (ty.type != PTX_TYPE_F32 && ty.type != PTX_TYPE_F64) {
      ptx_nir_fail(ctx, insn->line, "testp takes f32 or f64 (the type is %s)",
                   ptx_type_name(ty.type));
      return false;
   }

   cls = testp_class_of(insn);
   if (cls == TESTP_NCLASSES) {
      ptx_nir_fail(ctx, insn->line, "testp needs a test: .finite, .infinite, "
                            ".number, .notanumber, .normal or .subnormal");
      return false;
   }
   if (insn->nmodifiers != 2) {
      ptx_nir_fail(ctx, insn->line, "the instruction testp has no modifier but "
                            "its test and its type");
      return false;
   }

   x = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!x)
      return false;

   r = testp_holds(&ctx->b, cls, x, ty.bits);

   /* A predicate is a 32-bit register that holds 0 or 1. */
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_b2i32(&ctx->b, r), insn->line);
}
