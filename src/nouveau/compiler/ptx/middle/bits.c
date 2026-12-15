/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/bits.c: the NIR builder of libnvptx (CloudBSD fork): the bit
 * forms prmt, shf, bfi, bfind and lop3.
 *
 * Each form is NIR operations that match the ISA exactly, or an exact
 * sequence of them where NIR has no operation that does:
 *
 *   prmt   NIR's prmt_nv is the generic mode; the other modes make the
 *          selector of the generic form from the two low bits of c
 *   shf    NIR's shfr is the right funnel shift by the wrapped amount; the
 *          left shift and the clamped amounts are the edge cases around it
 *   bfi    no NIR operation has the ISA's range rules (a start beyond the
 *          width, a length that runs past it), so the mask is made here
 *   bfind  ufind_msb and ifind_msb, and their _rev forms for .shiftamt, on
 *          32 bits; the 64-bit forms are made of the two halves, as NAK's
 *          find-first-one takes 32 bits
 *   lop3   NAK has the LOP3, but NIR has no operation for it: the table is
 *          made of and, or and not, which NAK folds back into LOP3
 */

#include "ptx_nir_private.h"

/* The types the forms read: bits of 32 and 64, and the signed integers. */
static const struct ptx_nir_ty ty_b32 = { 32, false, false, PTX_TYPE_B32 };
static const struct ptx_nir_ty ty_u32 = { 32, false, false, PTX_TYPE_U32 };

/* The width of a word of the ISA's funnel shift and of prmt, in bits. */
#define WORD_BITS 32

/* The number of bytes in a word and the bits in a selector of prmt. */
#define PRMT_BYTES 4
#define PRMT_SEL_BITS 4

/* The value of a source operand of a type. */
static nir_def *
source(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned i,
       const struct ptx_nir_ty *ty)
{
   return ptx_nir_operand_value(ctx, &insn->operands[i], ty, insn);
}

/* The destination holds the bits the form writes. */
static bool
check_dest(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, unsigned bits)
{
   struct ptx_nir_reg *reg = ptx_nir_dest_reg(ctx, insn);

   if (!reg)
      return false;
   if (reg->ty.bits != bits || reg->ty.is_float ||
       reg->type == PTX_TYPE_PRED) {
      ptx_nir_fail(ctx, insn->line, "the destination %s of %s is a %s: it "
                            "needs an integer register of %u bits",
                   insn->operands[0].name, insn->opcode,
                   ptx_type_name(reg->type), bits);
      return false;
   }
   return true;
}

/* The one modifier of a list that is none of the given names, or NULL. */
static const char *
unknown_modifier(const struct ptx_insn *insn, const char *const *names,
                 unsigned n)
{
   unsigned i, k;

   for (i = 0; i < insn->nmodifiers; i++) {
      for (k = 0; k < n; k++) {
         if (!strcmp(insn->modifiers[i], names[k]))
            break;
      }
      if (k == n)
         return insn->modifiers[i];
   }
   return NULL;
}

/* ---- prmt -------------------------------------------------------------- */

/* The modes of prmt other than the generic one. */
enum prmt_mode {
   PRMT_GENERIC,
   PRMT_F4E,
   PRMT_B4E,
   PRMT_RC8,
   PRMT_ECL,
   PRMT_ECR,
   PRMT_RC16,
};

static const char *const prmt_mode_names[] = {
   [PRMT_F4E] = "f4e", [PRMT_B4E] = "b4e", [PRMT_RC8] = "rc8",
   [PRMT_ECL] = "ecl", [PRMT_ECR] = "ecr", [PRMT_RC16] = "rc16",
};

/* The number of values the two low bits of c can take. */
#define PRMT_CONTROLS 4

/*
 * The byte of the eight source bytes that the byte i of the result takes in
 * a mode, for the control value c (the two low bits of the operand).  The
 * tables of the ISA, in their formulas: forward extract counts up from c,
 * backward extract counts down from c, replicate 8 repeats c, the edge
 * clamps hold the byte at c, and replicate 16 repeats the half-word c & 1.
 */
static unsigned
prmt_byte(enum prmt_mode mode, unsigned c, unsigned i)
{
   switch (mode) {
   case PRMT_F4E:
      return c + i;
   case PRMT_B4E:
      return (c - i) & 7;
   case PRMT_RC8:
      return c;
   case PRMT_ECL:
      return i < c ? c : i;
   case PRMT_ECR:
      return i > c ? c : i;
   case PRMT_RC16:
      return (c & 1) * 2 + (i & 1);
   default:
      return i;
   }
}

/* The generic selector that a mode makes of the control value c. */
static uint32_t
prmt_selector(enum prmt_mode mode, unsigned c)
{
   uint32_t sel = 0;
   unsigned i;

   for (i = 0; i < PRMT_BYTES; i++)
      sel |= prmt_byte(mode, c, i) << (PRMT_SEL_BITS * i);
   return sel;
}

bool
ptx_nir_lower_prmt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_builder *b = &ctx->b;
   enum prmt_mode mode = PRMT_GENERIC;
   bool have_type = false;
   unsigned i, k;
   nir_def *a, *bb, *c, *sel;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "b32")) {
         have_type = true;
         continue;
      }
      for (k = PRMT_F4E; k <= PRMT_RC16; k++) {
         if (!strcmp(m, prmt_mode_names[k]))
            break;
      }
      if (k > PRMT_RC16 || mode != PRMT_GENERIC) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction prmt "
                               "is not supported: prmt.b32 takes one mode of "
                               ".f4e, .b4e, .rc8, .ecl, .ecr and .rc16", m);
         return false;
      }
      mode = k;
   }
   if (!have_type) {
      ptx_nir_fail(ctx, insn->line, "the instruction prmt needs the type .b32");
      return false;
   }

   if (!ptx_nir_check_form(ctx, insn, 4, true) || !check_dest(ctx, insn, 32))
      return false;

   a = source(ctx, insn, 1, &ty_b32);
   bb = source(ctx, insn, 2, &ty_b32);
   c = source(ctx, insn, 3, &ty_b32);
   if (!a || !bb || !c)
      return false;

   if (mode == PRMT_GENERIC) {
      sel = c;
   } else {
      /* The selector of the mode for each value of the two low bits of c. */
      nir_def *ctl = nir_iand_imm(b, c, PRMT_CONTROLS - 1);

      sel = nir_imm_int(b, prmt_selector(mode, PRMT_CONTROLS - 1));
      for (k = PRMT_CONTROLS - 1; k-- > 0;)
         sel = nir_bcsel(b, nir_ieq_imm(b, ctl, k),
                         nir_imm_int(b, prmt_selector(mode, k)), sel);
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_prmt_nv(b, sel, a, bb), insn->line);
}

/* ---- shf --------------------------------------------------------------- */

bool
ptx_nir_lower_shf(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const names[] = { "l", "r", "clamp", "wrap", "b32" };
   nir_builder *b = &ctx->b;
   bool left = false, right = false, clamp = false, wrap = false;
   const char *bad;
   nir_def *lo, *hi, *c, *n, *amt, *res;

   bad = unknown_modifier(insn, names, ARRAY_SIZE(names));
   if (bad) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction shf is "
                            "not supported: the form is shf.{l,r}."
                            "{clamp,wrap}.b32", bad);
      return false;
   }
   left = ptx_nir_has_modifier(insn, "l");
   right = ptx_nir_has_modifier(insn, "r");
   clamp = ptx_nir_has_modifier(insn, "clamp");
   wrap = ptx_nir_has_modifier(insn, "wrap");
   if (left == right || clamp == wrap || !ptx_nir_has_modifier(insn, "b32")) {
      ptx_nir_fail(ctx, insn->line, "the instruction shf needs one direction "
                            "(.l or .r), one mode (.clamp or .wrap) and the "
                            "type .b32");
      return false;
   }

   if (!ptx_nir_check_form(ctx, insn, 4, true) || !check_dest(ctx, insn, 32))
      return false;

   lo = source(ctx, insn, 1, &ty_b32);
   hi = source(ctx, insn, 2, &ty_b32);
   c = source(ctx, insn, 3, &ty_u32);
   if (!lo || !hi || !c)
      return false;

   /* The amount: clamped to 0..32 or wrapped to 0..31. */
   n = clamp ? nir_umin(b, c, nir_imm_int(b, WORD_BITS))
             : nir_iand_imm(b, c, WORD_BITS - 1);

   if (right) {
      /*
       * The 32 low bits of {hi, lo} shifted right by n.  NIR's shfr wraps its
       * amount, so a clamped 32 (the whole of hi) is chosen here.
       */
      res = nir_shfr(b, hi, lo, n);
      if (clamp)
         res = nir_bcsel(b, nir_ieq_imm(b, n, WORD_BITS), hi, res);
   } else {
      /*
       * The 32 high bits of {hi, lo} shifted left by n: the 32 low bits of
       * the pair shifted right by 32 - n, except that n = 0 is hi itself
       * (the right shift would wrap to 0 and give lo) and n = 32 is lo
       * (the right shift by 0).
       */
      amt = nir_isub(b, nir_imm_int(b, WORD_BITS), n);
      res = nir_bcsel(b, nir_ieq_imm(b, n, 0), hi, nir_shfr(b, hi, lo, amt));
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, res, insn->line);
}

/* ---- bfi --------------------------------------------------------------- */

/* The ISA restricts the position and the length of bfi to eight bits. */
#define BFI_FIELD_MASK 0xff

bool
ptx_nir_lower_bfi(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const names[] = { "b32", "b64" };
   nir_builder *b = &ctx->b;
   struct ptx_nir_ty ty;
   unsigned bits;
   const char *bad;
   nir_def *a, *base, *pos, *len, *valid, *room, *eff, *low, *mask, *shift;
   nir_def *ins;

   bad = unknown_modifier(insn, names, ARRAY_SIZE(names));
   if (bad) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction bfi is "
                            "not supported: bfi takes the type .b32 or "
                            ".b64", bad);
      return false;
   }
   if (!ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;
   bits = ty.bits;

   if (!ptx_nir_check_form(ctx, insn, 5, true) || !check_dest(ctx, insn, bits))
      return false;

   a = source(ctx, insn, 1, &ty);
   base = source(ctx, insn, 2, &ty);
   pos = source(ctx, insn, 3, &ty_u32);
   len = source(ctx, insn, 4, &ty_u32);
   if (!a || !base || !pos || !len)
      return false;

   pos = nir_iand_imm(b, pos, BFI_FIELD_MASK);
   len = nir_iand_imm(b, len, BFI_FIELD_MASK);

   /*
    * The field is the length, cut short at the msb; a start beyond the msb
    * has no room, so the length is zero and the result is the base.
    */
   valid = nir_ult_imm(b, pos, bits);
   room = nir_bcsel(b, valid, nir_isub_imm(b, bits, pos), nir_imm_int(b, 0));
   eff = nir_umin(b, len, room);
   shift = nir_bcsel(b, valid, pos, nir_imm_int(b, 0));

   /* The mask of eff ones: the shift by the whole width is chosen apart. */
   low = nir_bcsel(b, nir_uge_imm(b, eff, bits),
                   nir_imm_intN_t(b, -1, bits),
                   nir_iadd_imm(b, nir_ishl(b, nir_imm_intN_t(b, 1, bits), eff),
                                -1));
   mask = nir_ishl(b, low, shift);
   ins = nir_iand(b, nir_ishl(b, a, shift), mask);

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_ior(b, nir_iand(b, base, nir_inot(b, mask)),
                                       ins), insn->line);
}

/* ---- bfind ------------------------------------------------------------- */

/* The bit position of the most significant one of a 32-bit value, or -1. */
static nir_def *
find_msb32(nir_builder *b, nir_def *x, bool is_signed, bool shiftamt)
{
   if (is_signed)
      return shiftamt ? nir_ifind_msb_rev(b, x) : nir_ifind_msb(b, x);
   return shiftamt ? nir_ufind_msb_rev(b, x) : nir_ufind_msb(b, x);
}

bool
ptx_nir_lower_bfind(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const names[] = { "shiftamt", "u32", "u64", "s32",
                                        "s64" };
   nir_builder *b = &ctx->b;
   struct ptx_nir_ty ty;
   bool shiftamt = ptx_nir_has_modifier(insn, "shiftamt");
   const char *bad = unknown_modifier(insn, names, ARRAY_SIZE(names));
   nir_def *x, *res;

   if (bad) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction bfind "
                            "is not supported: bfind takes .u32, .s32, "
                            ".u64 or .s64, and .shiftamt", bad);
      return false;
   }
   if (!ptx_nir_ty_of_insn(ctx, insn, &ty))
      return false;

   if (!ptx_nir_check_form(ctx, insn, 2, true) || !check_dest(ctx, insn, 32))
      return false;

   x = source(ctx, insn, 1, &ty);
   if (!x)
      return false;

   if (ty.bits == 32) {
      res = find_msb32(b, x, ty.is_signed, shiftamt);
   } else {
      /*
       * 64 bits: NAK finds a bit in 32.  A negative signed value is
       * complemented (the ISA looks for the most significant zero), then the
       * high half decides: its bit plus 32, or the low half's.
       */
      nir_def *hi = nir_unpack_64_2x32_split_y(b, x);
      nir_def *lo = nir_unpack_64_2x32_split_x(b, x);
      nir_def *msb, *neg;

      if (ty.is_signed) {
         neg = nir_ilt_imm(b, hi, 0);
         hi = nir_bcsel(b, neg, nir_inot(b, hi), hi);
         lo = nir_bcsel(b, neg, nir_inot(b, lo), lo);
      }
      msb = nir_bcsel(b, nir_ine_imm(b, hi, 0),
                      nir_iadd_imm(b, find_msb32(b, hi, false, false), 32),
                      find_msb32(b, lo, false, false));
      /* The shift amount is from the top: 63 - msb, and none stays none. */
      res = shiftamt ? nir_bcsel(b, nir_ieq_imm(b, msb, -1), msb,
                                 nir_isub_imm(b, 63, msb))
                     : msb;
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, res, insn->line);
}

/* ---- lop3 -------------------------------------------------------------- */

/* The number of rows of the table of three inputs and of two. */
#define LOP3_ROWS 8
#define LOP2_ROWS 4

/*
 * The function of two inputs that a table of four rows names, row r being
 * the inputs (b, c) = (r >> 1, r & 1): the or of the rows that are set, each
 * the and of the inputs or their complements.
 */
static nir_def *
lop2(nir_builder *b, nir_def *x, nir_def *y, unsigned table)
{
   nir_def *res = NULL;
   unsigned r;

   if (table == 0)
      return nir_imm_int(b, 0);
   if (table == BITFIELD_MASK(LOP2_ROWS))
      return nir_imm_int(b, -1);

   for (r = 0; r < LOP2_ROWS; r++) {
      nir_def *term;

      if (!(table & (1u << r)))
         continue;
      term = nir_iand(b, (r & 2) ? x : nir_inot(b, x),
                      (r & 1) ? y : nir_inot(b, y));
      res = res ? nir_ior(b, res, term) : term;
   }
   return res;
}

bool
ptx_nir_lower_lop3(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const names[] = { "b32" };
   nir_builder *b = &ctx->b;
   const char *bad = unknown_modifier(insn, names, ARRAY_SIZE(names));
   nir_def *a, *bb, *c, *hi, *lo;
   unsigned lut;

   if (bad || !ptx_nir_has_modifier(insn, "b32")) {
      ptx_nir_fail(ctx, insn->line, "the instruction lop3 takes the type .b32 "
                            "and no other modifier: the .or and .and forms "
                            "with a predicate result are not supported");
      return false;
   }

   if (!ptx_nir_check_form(ctx, insn, 5, true) || !check_dest(ctx, insn, 32))
      return false;

   if (insn->operands[4].kind != PTX_OPERAND_IMM_INT ||
       insn->operands[4].imm_bits > BITFIELD_MASK(LOP3_ROWS)) {
      ptx_nir_fail(ctx, insn->line, "the table of lop3 is not a constant of "
                            "0 to 255");
      return false;
   }
   lut = insn->operands[4].imm_bits;

   a = source(ctx, insn, 1, &ty_b32);
   bb = source(ctx, insn, 2, &ty_b32);
   c = source(ctx, insn, 3, &ty_b32);
   if (!a || !bb || !c)
      return false;

   /*
    * The table is indexed by (a, b, c) = (row >> 2, row >> 1, row): the upper
    * four rows are the function when a is one, the lower four when it is
    * zero, so the result is a mux of two functions of b and c.
    */
   hi = lop2(b, bb, c, lut >> LOP2_ROWS);
   lo = lop2(b, bb, c, lut & BITFIELD_MASK(LOP2_ROWS));

   return ptx_nir_store_to_reg(
      ctx, insn->operands[0].name,
      nir_ior(b, nir_iand(b, a, hi), nir_iand(b, nir_inot(b, a), lo)),
      insn->line);
}
