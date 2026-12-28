/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/modifiers.c: the NIR builder of libnvptx (CloudBSD fork): the
 * modifiers an instruction names that the builder gives no meaning, and the
 * rule that an instruction names one rounding at most.
 */

#include "ptx_nir_private.h"

/*
 * The modifiers whose meaning the builder cannot give an operation: a
 * saturation, a rounding mode other than the default round to nearest and a
 * carry.  An operation that carries one is refused: ignoring it would
 * compute another value.
 */
static const char *const ptx_nir_unsupported_mods[] = {
   "sat", "rz", "rm", "rp", "rni", "rzi", "rmi", "rpi", "rna", "rs", "cc",
   "satfinite", "pzo", "shiftamt",
};

/* The roundings of the ISA: the float ones and the integer ones.  An instruction names one. */
static const char *const ptx_nir_roundings[] = {
   "rn", "rna", "rz", "rm", "rp", "rs", "rni", "rzi", "rmi", "rpi",
};

/* How many roundings the instruction names, counting a word each time it is written. */
static unsigned
count_roundings(const struct ptx_insn *insn)
{
   unsigned n = 0;

   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      for (unsigned k = 0; k < ARRAY_SIZE(ptx_nir_roundings); k++)
         n += !strcmp(insn->modifiers[i], ptx_nir_roundings[k]);
   }
   return n;
}

/* The integer rounding modifiers of cvt: .rzi and the three more. */
static bool
is_integer_rounding(const char *name)
{
   return !strcmp(name, "rni") || !strcmp(name, "rzi") || !strcmp(name, "rmi") ||
          !strcmp(name, "rpi");
}

bool
ptx_nir_refuse_modifiers_but(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                             bool allow_sat, bool allow_integer_rounding)
{
   unsigned i, roundings = count_roundings(insn);

   /* one rounding at most, whichever it is: the ones written twice or two different ones */
   if (roundings > 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s names %u roundings: write one",
                   insn->opcode, roundings);
      return false;
   }

   for (i = 0; i < ARRAY_SIZE(ptx_nir_unsupported_mods); i++) {
      const char *mod = ptx_nir_unsupported_mods[i];

      if (allow_sat && !strcmp(mod, "sat"))
         continue;
      if (allow_integer_rounding && is_integer_rounding(mod))
         continue;
      if (ptx_nir_has_modifier(insn, mod)) {
         ptx_nir_fail(ctx, insn->line,
                      "the modifier %s of the instruction %s is not "
                      "supported yet", mod, insn->opcode);
         return false;
      }
   }

   return true;
}

bool
ptx_nir_refuse_modifiers(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                         bool allow_sat)
{
   return ptx_nir_refuse_modifiers_but(ctx, insn, allow_sat, false);
}
