/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/nanosleep.c: the feature test of libnvptx: nanosleep.u32.
 */

#include "features_test.h"

static void
test_nanosleep(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   nir_intrinsic_instr *n;

   s = accepted(ctx, "nanosleep.u32 of a register lowers",
                ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                "\tmov.u32 %r1, %tid.x;\n\tnanosleep.u32 %r1;\n\tret;\n}\n",
                "k");
   n = s ? find_intr(s, nir_intrinsic_nanosleep_nv, 0) : NULL;
   check(n && count_intr(s, nir_intrinsic_nanosleep_nv) == 1 &&
            nir_src_bit_size(n->src[0]) == 32,
         "nanosleep.u32 is one nanosleep_nv of a 32-bit time", "");

   s = accepted(ctx, "nanosleep.u32 of an immediate lowers",
                ".visible .entry k()\n{\n\tnanosleep.u32 500;\n"
                "\tnanosleep.u32 20;\n\tret;\n}\n", "k");
   n = s ? find_intr(s, nir_intrinsic_nanosleep_nv, 0) : NULL;
   check(n && count_intr(s, nir_intrinsic_nanosleep_nv) == 2 &&
            nir_src_is_const(n->src[0]) && nir_src_as_uint(n->src[0]) == 500,
         "nanosleep.u32 of an immediate keeps the time", "");

   refused_insn("nanosleep without a type", "nanosleep %r1;",
                "nanosleep needs the one type .u32, not 0 modifiers");
   refused_insn("nanosleep with two types", "nanosleep.u32.u32 %r1;",
                "nanosleep needs the one type .u32, not 2 modifiers");
   {
      static const char sleep_k[] =
         ".address_size 64\n.visible .entry k()\n{\n\tnanosleep.u32 100;\n"
         "\tret;\n}\n";
      struct ptx_diag diag = { 0 };
      char *text = ralloc_asprintf(ctx, ".version 8.0\n.target sm_60\n%s",
                                   sleep_k);
      struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
      nir_shader *low = m ? ptx_to_nak_nir(ctx, m, "k", NULL, NULL, &diag)
                          : NULL;

      check(low == NULL &&
               strstr(diag.msg, "nanosleep needs a target of sm_70 or higher")
                  != NULL,
            "nanosleep below sm_70 is refused", "got '%s'",
            low ? "a shader" : diag.msg);
   }
   refused_insn("nanosleep of 64 bits", "nanosleep.u64 %q1;",
                "the modifier u64 of nanosleep is not supported: it takes .u32");
   refused_insn("nanosleep with two operands", "nanosleep.u32 %r1, %r2;",
                "the instruction nanosleep takes 1 operand, not 2");
   refused_insn("nanosleep with no operand", "nanosleep.u32;",
                "the instruction nanosleep takes 1 operand, not 0");
   ralloc_free(ctx);
}

void
run_nanosleep(void)
{
   test_nanosleep();
}
