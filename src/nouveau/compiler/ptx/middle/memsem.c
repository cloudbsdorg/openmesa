/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/memsem.c: the memory semantic of ld and st (CloudBSD fork): the
 * modifiers .acquire and .release and the scope they need.
 */

#include "ptx_nir_insns.h"

/*
 * The modifiers .acquire and .release of ld and st, with the scope they
 * need.  The ISA: an acquire load is a relaxed load followed by an acquire
 * fence of the scope, a release store a release fence of the scope followed
 * by a relaxed store; .relaxed.SCOPE and .volatile are the strong access
 * alone (NAK makes every global access a strong one at the scope of the
 * device).  .acquire on a store and .release on a load are no form of the
 * instruction, and a semantic without a scope is refused.  The ISA writes
 * one semantic for an access (.weak, .volatile, .relaxed.scope, .acquire.scope
 * or .release.scope): two of them give the instruction no meaning, and a
 * .relaxed without a scope is no form of it (PTX ISA 9.5, ld and st syntax).
 */
bool
ptx_nir_parse_access_sem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 struct ptx_nir_access_sem *a)
{
   bool is_load = !strcmp(insn->opcode, "ld"), is_sys, relaxed = false;
   unsigned i, semantics = 0;

   memset(a, 0, sizeof(*a));
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "relaxed") || !strcmp(m, "volatile") || !strcmp(m, "weak") ||
          !strcmp(m, "acquire") || !strcmp(m, "release"))
         semantics++;
      if (!strcmp(m, "relaxed"))
         relaxed = true;
      if (!strcmp(m, "acquire") || !strcmp(m, "release")) {
         bool acquire = !strcmp(m, "acquire");

         if (acquire != is_load) {
            ptx_nir_fail(ctx, insn->line, "the modifier %s is not a form of the "
                                  "instruction %s: a load acquires and a store "
                                  "releases", m, insn->opcode);
            return false;
         }
         a->acquire = acquire;
         a->release = !acquire;
      } else if (ptx_nir_scope_of_modifier(m, &a->scope, &is_sys)) {
         if (is_sys)
            a->scope = SCOPE_CROSS_DEVICE;
         a->have_scope = true;
      }
   }
   if (semantics > 1) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s names more than one memory "
                            "semantic (.weak, .volatile, .relaxed, .acquire, "
                            ".release): the ISA takes one", insn->opcode);
      return false;
   }
   if (relaxed && !a->have_scope) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s with .relaxed needs a scope "
                            "(.cta, .gpu or .sys)", insn->opcode);
      return false;
   }
   if ((a->acquire || a->release) && !a->have_scope) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s with .%s needs a scope "
                            "(.cta, .gpu or .sys)", insn->opcode,
                   a->acquire ? "acquire" : "release");
      return false;
   }
   return true;
}

