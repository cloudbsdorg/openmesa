/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/prmt.c: the NIR builder of libnvptx (CloudBSD fork): prmt, the
 * permutation of the bytes of two registers (PTX ISA, 9.7.10.7).
 *
 * The bytes of the two sources are numbered from 0 to 7: {b, a} is
 * {b7, b6, b5, b4, b3, b2, b1, b0}.  In the default mode the control holds
 * four selectors of four bits: the three low bits of a selector name the byte
 * of the source, and its high bit asks for the sign of the byte to be
 * replicated over the eight bits of the target.  The other modes take the two
 * low bits of the control and name the bytes themselves.
 */

#include "ptx_nir_insns.h"

/* The modes of prmt, in the order of the manual. */
enum prmt_mode {
   PRMT_F4E,   /* four bytes forward, from the byte of the control */
   PRMT_B4E,   /* the same four bytes backward, as the manual numbers them */
   PRMT_RC8,   /* the byte of the control, repeated */
   PRMT_ECL,   /* the edge, clamped to the left */
   PRMT_ECR,   /* the edge, clamped to the right */
   PRMT_RC16,  /* the half that bit 0 of the control names, repeated */
   PRMT_NMODES
};

/*
 * The bytes of the result of prmt for each mode and each value of the two
 * low bits of the control: the byte of d.b3, of d.b2, of d.b1 and of d.b0
 * (the table of the manual).
 */
static const uint8_t prmt_bytes[PRMT_NMODES][4][4] = {
   { { 3, 2, 1, 0 }, { 4, 3, 2, 1 }, { 5, 4, 3, 2 }, { 6, 5, 4, 3 } },
   { { 5, 6, 7, 0 }, { 6, 7, 0, 1 }, { 7, 0, 1, 2 }, { 0, 1, 2, 3 } },
   { { 0, 0, 0, 0 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 } },
   { { 3, 2, 1, 0 }, { 3, 2, 1, 1 }, { 3, 2, 2, 2 }, { 3, 3, 3, 3 } },
   { { 0, 0, 0, 0 }, { 1, 1, 1, 0 }, { 2, 2, 1, 0 }, { 3, 2, 1, 0 } },
   { { 1, 0, 1, 0 }, { 3, 2, 3, 2 }, { 1, 0, 1, 0 }, { 3, 2, 3, 2 } },
};

/* The names of the modes, in the order of the table. */
static const char *const prmt_mode_names[PRMT_NMODES] = {
   "f4e", "b4e", "rc8", "ecl", "ecr", "rc16",
};

/* The mode the instruction names, and the index of the mode in the table. */
static bool
prmt_mode_of(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned *mode)
{
   unsigned i, m;

   *mode = PRMT_NMODES;
   for (i = 0; i < insn->nmodifiers; i++) {
      for (m = 0; m < PRMT_NMODES; m++) {
         if (!strcmp(insn->modifiers[i], prmt_mode_names[m]))
            break;
      }
      if (m == PRMT_NMODES)
         continue;
      if (*mode != PRMT_NMODES) {
         ptx_nir_fail(ctx, insn->line, "the instruction %s names two modes",
                      insn->opcode);
         return false;
      }
      *mode = m;
   }
   return true;
}

/*
 * The control of the permutation of the default mode: the four selectors of
 * the control, with the sign of the byte to be replicated in the high bit of
 * each of them.
 */
static nir_def *
prmt_control_default(nir_builder *b, nir_def *c)
{
   return c;
}

/*
 * The control of the permutation of the other modes: the bytes the mode
 * names, for the two low bits of the control.  The sign of a byte is not
 * replicated in these modes.
 */
static nir_def *
prmt_control_mode(nir_builder *b, nir_def *c, unsigned mode)
{
   nir_def *sel = nir_iand_imm(b, c, 3);
   nir_def *ctrl = NULL;
   unsigned i, k;

   for (i = 0; i < 4; i++) {
      uint32_t word = 0;
      nir_def *one;

      for (k = 0; k < 4; k++)
         word |= (uint32_t)prmt_bytes[mode][i][k] << (4 * (3 - k));
      one = nir_imm_intN_t(b, word, 32);
      ctrl = ctrl ? nir_bcsel(b, nir_ieq_imm(b, sel, i), one, ctrl) : one;
   }
   return ctrl;
}


/*
 * The type of prmt: the ISA gives it the type .b32 (9.7.10.7).  The fork
 * takes the integer type of the same width as well.
 */
static bool
prmt_type_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_nir_ty *ty)
{
   if (ty->bits != 32 || ty->is_float || ty->is_signed) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s takes a 32-bit integer "
                    "(.b32 or .u32): the type %s is not one of its forms",
                    insn->opcode, ptx_type_name(ty->type));
      return false;
   }

   return true;
}

/*
 * The register that takes the permutation: it must be wide enough, and the
 * result of prmt has the type of the instruction.  The bits of the
 * permutation may go into a register of any type of that width (the rule of
 * the ISA for a bit-size type), but a result of an integer type needs a
 * register of an integer type.
 */
static bool
prmt_dest_ok(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_nir_ty *ty, const struct ptx_nir_ty *dst_ty)
{
   struct ptx_nir_reg *dst = ptx_nir_find_reg(ctx, insn->operands[0].name);

   if (dst_ty->bits < 32) {
      ptx_nir_fail(ctx, insn->line, "the register %s holds %u bits: the "
                    "instruction %s writes 32 bits", insn->operands[0].name,
                    dst_ty->bits, insn->opcode);
      return false;
   }
   if (dst && !ptx_nir_dest_takes_result(ctx, insn, dst, ty))
      return false;

   return true;
}

/*
 * prmt: the permutation of the bytes of two registers.  The destination is a
 * 32-bit register; the sources are the two registers whose bytes are
 * permuted and the control.
 */
bool
ptx_nir_lower_prmt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty, dst_ty;
   nir_builder *b = &ctx->b;
   nir_def *a, *bb, *c, *ctrl, *r;
   unsigned mode;

   if (!ptx_nir_check_form(ctx, insn, 4, true) ||
       !ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;
   if (!ptx_nir_refuse_foreign_modifiers(ctx, insn, prmt_mode_names,
                                         PRMT_NMODES, false))
      return false;
   if (!prmt_mode_of(ctx, insn, &mode))
      return false;
   if (!prmt_type_ok(ctx, insn, &ty))
      return false;
   if (!ptx_nir_reg_ty(ctx, insn->operands[0].name, &dst_ty, insn->line))
      return false;
   if (!prmt_dest_ok(ctx, insn, &ty, &dst_ty))
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   bb = ptx_nir_operand_value(ctx, &insn->operands[2], &ty, insn);
   c = ptx_nir_operand_value(ctx, &insn->operands[3], &ty, insn);
   if (!a || !bb || !c)
      return false;

   if (mode == PRMT_NMODES) {
      ctrl = prmt_control_default(b, c);
   } else {
      ctrl = prmt_control_mode(b, c, mode);
   }

   /* the bytes of the sources: the three low ones of a and the four of b */
   r = nir_prmt_nv(b, ctrl, a, bb);
   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}
