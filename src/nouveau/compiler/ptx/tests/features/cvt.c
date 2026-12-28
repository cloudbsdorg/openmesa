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

/*
 * cvt to a type narrower than its register (9.7.9.21, 9.4.1): the value is
 * chopped to the type and then sign-extended to the width of the register for
 * a signed type, zero-extended otherwise.  The reference is host arithmetic.
 */
struct narrow_form {
   const char *dtype;
   unsigned bits;
   bool is_signed;
};

static const struct narrow_form narrow_forms[] = {
   { "s8", 8, true }, { "u8", 8, false }, { "s16", 16, true }, { "u16", 16, false },
};

/* The register widths a type can be written to: its own and the next ones. */
static const unsigned narrow_regs[] = { 16, 32 };

static const uint32_t narrow_values[] = {
   0, 1, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x12345678, 0x80000000,
   0xffffff80, 0xffffffff,
};

/* The value of the register: the low bits of v, extended to the register. */
static uint32_t
narrow_reference(const struct narrow_form *f, unsigned reg_bits, uint32_t v)
{
   uint32_t chopped = v & ((1u << f->bits) - 1);
   uint32_t sign = 1u << (f->bits - 1);
   uint32_t reg_mask = reg_bits == 32 ? 0xffffffffu : (1u << reg_bits) - 1;

   if (f->is_signed && (chopped & sign))
      chopped |= ~((1u << f->bits) - 1);
   return chopped & reg_mask;
}

static void
test_cvt_narrow(void)
{
   unsigned n = 0, bad = 0, shown = 0;

   for (unsigned f = 0; f < ARRAY_SIZE(narrow_forms); f++) {
      for (unsigned r = 0; r < ARRAY_SIZE(narrow_regs); r++) {
         for (unsigned v = 0; v < ARRAY_SIZE(narrow_values); v++) {
            void *ctx = ralloc_context(NULL);
            const struct narrow_form *form = &narrow_forms[f];
            unsigned reg = narrow_regs[r];
            uint32_t want = narrow_reference(form, reg, narrow_values[v]);
            /* the register is read back whole: zero-extended to 32 bits */
            const char *body = ralloc_asprintf(ctx,
               ".visible .entry k(.param .u64 p)\n{\n"
               "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<3>;\n\t.reg .b%u %%w<2>;\n"
               "\tld.param.u64 %%rd1, [p];\n"
               "\tmov.b32 %%r1, 0x%x;\n"
               "\tcvt.%s.u32 %%w1, %%r1;\n"
               "\tcvt.u32.u%u %%r2, %%w1;\n"
               "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
               reg, narrow_values[v], form->dtype, reg);

            if (!eval_case(body, "k", want, &shown, "cvt.%s.u32 into b%u of %#x",
                           form->dtype, reg, narrow_values[v]))
               bad++;
            n++;
            ralloc_free(ctx);
         }
      }
   }

   check(bad == 0, "cvt to a narrow type extends to the register",
         "%u of %u cases are wrong", bad, n);
}

/* cvt has no bit types, and a result wider than its register is refused. */
static void
test_cvt_refusals(void)
{
   static const struct ptx_refusal cases[] = {
      { "cvt.b8.b16 has no bit types", "cvt.b8.b16 %r1, %r2;",
        "cvt has no bit types (.b8 to .b64): write the .u or .s type of the same width" },
      { "cvt.u32.b32 has no bit types", "cvt.u32.b32 %r1, %r2;",
        "cvt has no bit types (.b8 to .b64): write the .u or .s type of the same width" },
      { "a 64-bit result in a 32-bit register", "cvt.u64.u32 %r1, %r2;",
        "a result of 64 bits does not fit the register %r1 of 32 bits" },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++)
      refused_insn(cases[i].name, cases[i].insn, cases[i].msg);
}

void
run_cvt(void)
{
   test_cvt_wide();
   test_cvt_narrow();
   test_cvt_refusals();
}
