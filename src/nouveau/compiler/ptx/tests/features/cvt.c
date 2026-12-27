/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/cvt.c: the feature test of libnvptx: the conversion of a register
 * wider than the type of the instruction, which the ISA reads in its low bits
 * (9.4.1).
 */

#include "features_test.h"

/* cvt of a 64-bit register to a 32-bit type: the low 32 bits. */
static void
test_cvt_wide(void)
{
   static const struct {
      uint64_t value;
      uint32_t want;
   } cases[] = {
      { 0, 0 },
      { 1, 1 },
      { 0xffffffffull, 0xffffffffu },
      { 0x100000000ull, 0 },
      { 0x123456789abcdef0ull, 0x9abcdef0u },
      { 0xffffffffffffffffull, 0xffffffffu },
   };
   unsigned i, n = 0, bad = 0;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      uint64_t got = 0;

      if (!eval_stored(ctx, ralloc_asprintf(ctx,
                       ".visible .entry k(.param .u64 p)\n{\n"
                       "\t.reg .b64 %%rd<3>;\n\t.reg .b32 %%r<3>;\n"
                       "\tld.param.u64 %%rd1, [p];\n"
                       "\tmov.b64 %%rd2, 0x%016llx;\n"
                       "\tcvt.u32.u64 %%r1, %%rd2;\n"
                       "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
                       (unsigned long long)cases[i].value), "k", &diag, &got) ||
          (uint32_t)got != cases[i].want) {
         if (bad++ < 5)
            printf("# cvt.u32.u64 of %016llx: got %08x want %08x (%s)\n",
                   (unsigned long long)cases[i].value, (uint32_t)got,
                   cases[i].want, diag.msg);
      }
      n++;
      ralloc_free(ctx);
   }

   check(bad == 0, "cvt of a wider register reads its low bits",
         "%u of %u cases are wrong", bad, n);
}

void
run_cvt(void)
{
   test_cvt_wide();
}
