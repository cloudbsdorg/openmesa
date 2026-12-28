/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/f32x2.c: the NIR builder of libnvptx (CloudBSD fork): add, sub, mul
 * and fma of two f32 in one 64-bit register.
 *
 * PTX ISA, add{.rnd}{.ftz}.f32x2 d, a, b (and sub, mul; fma.rnd{.ftz}.f32x2
 * d, a, b, c; sm_100, PTX 8.6): the operands are .b64 registers, each holds
 * two f32 (the low word first), and the operation is done on the two pairs in
 * parallel.  Only the rounding to nearest even is built.  .ftz flushes the
 * denormal inputs and results of both lanes.
 *
 * This file also decides which forms of the arithmetic have a builder of
 * their own before the table of arithmetic looks at them: f32x2 here, min
 * and max of three inputs (minmax3.c).
 */

#include "ptx_nir_insns.h"

/* The first target of the packed f32 forms (the PTX ISA: sm_100). */
#define PTX_NIR_SM_F32X2 100

/* The lanes of the register. */
#define LANES 2

/* The operations of the ISA that have the packed form: the name and its number of inputs. */
static const struct {
   const char *name;
   unsigned inputs;
} packed_ops[] = { { "add", 2 }, { "sub", 2 }, { "mul", 2 }, { "fma", 3 } };

static bool
is_packed(const struct ptx_insn *insn)
{
   return ptx_nir_has_modifier(insn, "f32x2");
}

/* One lane of the operation. */
static nir_def *
lane_op(nir_builder *b, unsigned op, nir_def *x[3])
{
   switch (op) {
   case 0: return nir_fadd(b, x[0], x[1]);
   case 1: return nir_fsub(b, x[0], x[1]);
   case 2: return nir_fmul(b, x[0], x[1]);
   default: return nir_ffma(b, x[0], x[1], x[2]);
   }
}

static bool
packed_form_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned op)
{
   if (!ptx_nir_check_form(ctx, insn, packed_ops[op].inputs + 1, true) ||
       !ptx_nir_refuse_modifiers(ctx, insn, false) ||
       !ptx_nir_require_sm(ctx, insn->line, PTX_NIR_SM_F32X2, insn->opcode))
      return false;
   /* the rounding of fma is written in the ISA: only .rn is built */
   if (!strcmp(insn->opcode, "fma") && !ptx_nir_has_modifier(insn, "rn")) {
      ptx_nir_fail(ctx, insn->line, "fma.f32x2 needs a rounding: write .rn");
      return false;
   }
   return true;
}

static bool
lower_packed(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty u64, f32 = { 32, true, true, PTX_TYPE_F32 };
   nir_builder *b = &ctx->b;
   bool ftz = ptx_nir_has_modifier(insn, "ftz");
   uint32_t saved = b->fp_math_ctrl;
   nir_def *lanes[LANES], *whole[3];
   unsigned op;

   for (op = 0; op < ARRAY_SIZE(packed_ops) && strcmp(packed_ops[op].name, insn->opcode); op++)
      ;
   if (op == ARRAY_SIZE(packed_ops)) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s has no f32x2 form: add, sub, "
                            "mul and fma have", insn->opcode);
      return false;
   }
   if (!packed_form_ok(ctx, insn, op) || !ptx_nir_ty_of_modifier("b64", &u64))
      return false;
   for (unsigned i = 0; i < packed_ops[op].inputs; i++) {
      whole[i] = ptx_nir_operand_value(ctx, &insn->operands[i + 1], &u64, insn);
      if (!whole[i])
         return false;
   }

   b->fp_math_ctrl = nir_fp_exact;
   for (unsigned lane = 0; lane < LANES; lane++) {
      nir_def *x[3] = { NULL, NULL, NULL };

      for (unsigned i = 0; i < packed_ops[op].inputs; i++) {
         x[i] = lane ? nir_unpack_64_2x32_split_y(b, whole[i]) : nir_unpack_64_2x32_split_x(b, whole[i]);
         x[i] = ftz ? ptx_nir_flush_denormal(ctx, x[i], &f32) : x[i];
      }
      lanes[lane] = lane_op(b, op, x);
      lanes[lane] = ftz ? ptx_nir_flush_denormal(ctx, lanes[lane], &f32) : lanes[lane];
   }
   b->fp_math_ctrl = saved;

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_pack_64_2x32_split(b, lanes[0], lanes[1]), insn->line);
}

/* The arithmetic that is not in the table: the packed f32 forms and min or max of three inputs. */
bool
ptx_nir_lower_special_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, bool *result)
{
   if (is_packed(insn)) {
      *result = lower_packed(ctx, insn);
      return true;
   }
   if (ptx_nir_is_minmax3(insn)) {
      *result = ptx_nir_lower_minmax3(ctx, insn);
      return true;
   }
   return false;
}
