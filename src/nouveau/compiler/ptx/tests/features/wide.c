/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/wide.c: the feature test of libnvptx: mul.wide and mad.wide of the
 * 16-bit types, against a reference computed here (PTX ISA, Integer
 * Arithmetic Instructions: mul and mad, the .wide form).  The result and the
 * addend of a 16-bit wide form are 32-bit registers.  The reference is plain
 * C integer arithmetic on the operands, with the sign applied by a cast: it
 * does not share a line with middle/arith.c.
 */

#include "features_test.h"

/* The 16-bit operands the forms are checked on: the edges of both types. */
static const uint16_t wide_operands[] = {
   0, 1, 2, 0x1234, 0x7fff, 0x8000, 0xfffe, 0xffff,
};

/* The addends of mad.wide: the edges of a 32-bit register. */
static const uint32_t wide_addends[] = {
   0, 1, 0x7fffffffu, 0x80000000u, 0xffffffffu,
};

/* One form: its name, the type of its operands and whether it adds. */
struct wide_form {
   const char *opcode;
   const char *type;
   bool is_signed;
   bool is_mad;
};

static const struct wide_form wide_forms[] = {
   { "mul.wide", "s16", true, false },
   { "mul.wide", "u16", false, false },
   { "mad.wide", "s16", true, true },
   { "mad.wide", "u16", false, true },
};

/* The product of two 16-bit operands in a 32-bit register, plus the addend. */
static uint32_t
ref_wide(const struct wide_form *form, uint16_t a, uint16_t b, uint32_t c)
{
   uint32_t product;

   if (form->is_signed)
      product = (uint32_t)((int32_t)(int16_t)a * (int32_t)(int16_t)b);
   else
      product = (uint32_t)a * (uint32_t)b;
   return form->is_mad ? product + c : product;
}

/* The kernel of one case: two 16-bit registers, the form, the result stored. */
static char *
wide_kernel(void *ctx, const struct wide_form *form, uint16_t a, uint16_t b,
            uint32_t c)
{
   return ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<2>;\n\t.reg .b16 %%rs<3>;\n\t.reg .b32 %%r<3>;\n"
           "\tld.param.u64 %%rd1, [p];\n"
           "\tmov.b16 %%rs1, %u;\n\tmov.b16 %%rs2, %u;\n\tmov.b32 %%r2, %u;\n"
           "\t%s.%s %%r1, %%rs1, %%rs2%s;\n"
           "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
      a, b, c, form->opcode, form->type, form->is_mad ? ", %r2" : "");
}

/* Every form on every pair of operands (and every addend, for mad). */
static void
test_wide_values(void)
{
   unsigned shown = 0, bad = 0, n = 0;

   for (unsigned f = 0; f < ARRAY_SIZE(wide_forms); f++) {
      const struct wide_form *form = &wide_forms[f];
      unsigned naddends = form->is_mad ? ARRAY_SIZE(wide_addends) : 1;

      for (unsigned i = 0; i < ARRAY_SIZE(wide_operands); i++) {
         for (unsigned j = 0; j < ARRAY_SIZE(wide_operands); j++) {
            for (unsigned k = 0; k < naddends; k++) {
               uint16_t a = wide_operands[i], b = wide_operands[j];
               uint32_t c = form->is_mad ? wide_addends[k] : 0;
               void *ctx = ralloc_context(NULL);

               n++;
               if (!eval_case(wide_kernel(ctx, form, a, b, c), "k",
                              ref_wide(form, a, b, c), &shown,
                              "%s.%s of %#x and %#x plus %#x", form->opcode,
                              form->type, a, b, c))
                  bad++;
               ralloc_free(ctx);
            }
         }
      }
   }

   check(bad == 0, "mul.wide and mad.wide of 16 bits give the product of the ISA",
         "%u of %u cases are wrong", bad, n);
}

/* The kernel of a refusal: a 16-bit form whose destination or addend has the wrong width. */
static void
test_wide_refusals(void)
{
   static const struct ptx_refusal cases[] = {
      { "mul.wide.s16 into a 64-bit register",
        "mul.wide.s16 %rd1, %rs1, %rs2;", "writes a 32-bit register" },
      { "mad.wide.u16 with an addend of 16 bits",
        "mad.wide.u16 %r1, %rs1, %rs2, %rs1;", "the instruction mad needs the type" },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char *body = ralloc_asprintf(
         NULL, ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n"
               "\t.reg .b16 %%rs<3>;\n\t.reg .b32 %%r<3>;\n\t%s\n\tret;\n}\n",
         cases[i].insn);

      refused(cases[i].name, body, "k", cases[i].msg);
      ralloc_free(body);
   }
}

void
run_wide(void)
{
   test_wide_values();
   test_wide_refusals();
}
