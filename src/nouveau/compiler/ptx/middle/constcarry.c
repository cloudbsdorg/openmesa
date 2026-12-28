/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constcarry.c: the NIR builder of libnvptx (CloudBSD fork): two more
 * instructions that carry the kind of an address (constslot.c has the others).
 *
 * mad.lo of a plain index and a plain stride plus an address is that address
 * moved (an element of an array of structs: base + index * size), so it has the
 * kind of the addend.  An integer cvt that only changes the width of the
 * address of a shared object (cvt.u32.u64 of an address that a 64-bit register
 * holds) keeps it: a shared offset is below 2^32.  Every other cvt, and a mad
 * of anything but plain values and one address, is not followed (MIXED).
 */

#include "ptx_nir_private.h"

static bool
is_address(enum ptx_nir_kind kind)
{
   return kind == PTX_KIND_TABLE || kind == PTX_KIND_PARAM || kind == PTX_KIND_SHARED ||
          kind == PTX_KIND_LOCAL || kind == PTX_KIND_LOCALX;
}

/* mad.lo d, a, b, c with a and b plain: the kind of c, moved. */
static bool
mad_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn, struct ptx_nir_kval *out)
{
   struct ptx_nir_kval k[3];

   if (insn->noperands != 4 || !ptx_nir_has_modifier(insn, "lo"))
      return false;
   for (unsigned i = 0; i < ARRAY_SIZE(k); i++) {
      k[i] = ptx_nir_operand_kval(ks->ctx, &insn->operands[i + 1]);
      if (k[i].kind == PTX_KIND_UNSET) {
         *out = k[i];
         return true;
      }
   }
   if (k[0].kind != PTX_KIND_NONE || k[1].kind != PTX_KIND_NONE)
      return false;
   if (k[2].kind != PTX_KIND_NONE && !is_address(k[2].kind))
      return false;
   *out = k[2].kind == PTX_KIND_LOCAL ? ptx_nir_kv(PTX_KIND_LOCALX, k[2].obj) : k[2];
   return true;
}

/* The widths of a shared address (a 32-bit offset in a register of 32 or 64 bits). */
enum { SHARED_NARROW_BITS = 32, SHARED_WIDE_BITS = 64 };

/*
 * An integer cvt that keeps the value of a shared offset (below 2^31): 64 bits
 * to 32 (the high bits are zero), and 32 bits to 64 of an unsigned source (a
 * zero extension).  A narrower type loses bits, and the extension of a signed
 * source is another value for an offset of 2^31 or more.
 */
static bool
is_width_change(const struct ptx_insn *insn)
{
   struct ptx_nir_ty dst, src;

   if (insn->noperands != 2 || insn->nmodifiers != 2)
      return false;
   if (!ptx_nir_ty_of_modifier(insn->modifiers[0], &dst) || !ptx_nir_ty_of_modifier(insn->modifiers[1], &src) ||
       dst.is_float || src.is_float)
      return false;
   if (src.bits == SHARED_WIDE_BITS)
      return dst.bits == SHARED_NARROW_BITS;
   return src.bits == SHARED_NARROW_BITS && !src.is_signed && dst.bits == SHARED_WIDE_BITS;
}

/* cvt of the address of a shared object to another integer width: the same address. */
static bool
cvt_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn, struct ptx_nir_kval *out)
{
   struct ptx_nir_kval s;

   if (!is_width_change(insn))
      return false;
   s = ptx_nir_operand_kval(ks->ctx, &insn->operands[1]);
   if (s.kind != PTX_KIND_SHARED && s.kind != PTX_KIND_UNSET)
      return false;
   *out = s;
   return true;
}

static bool
carry_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn, struct ptx_nir_kval *out)
{
   if (ptx_nir_is_op(insn, "mad"))
      return mad_kval(ks, insn, out);
   if (ptx_nir_is_op(insn, "cvt"))
      return cvt_kval(ks, insn, out);
   return false;
}

/*
 * The kind of the result of every instruction the carry list of constslot.c
 * does not name: mad.lo and cvt as above; for the rest, an input that is an
 * address of constant data makes the result MIXED, and a value loaded after an
 * address was stored (UNKNOWN) makes it UNKNOWN; UNSET waits for a source.
 */
struct ptx_nir_kval
ptx_nir_other_kval(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_NONE, NULL);

   if (carry_kval(ks, insn, &r))
      return r;
   for (unsigned i = 1; i < insn->noperands; i++) {
      struct ptx_nir_kval s = ptx_nir_operand_kval(ks->ctx, &insn->operands[i]);

      if (s.kind == PTX_KIND_UNSET)
         return s;
      if (is_address(s.kind) || ptx_nir_kind_is_constdata(s.kind))
         r = ptx_nir_kv(PTX_KIND_MIXED, NULL);
      else if (s.kind == PTX_KIND_UNKNOWN && r.kind != PTX_KIND_MIXED)
         r = ptx_nir_kv(PTX_KIND_UNKNOWN, NULL);
   }
   return r;
}
