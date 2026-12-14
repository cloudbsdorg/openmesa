/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/fma.c: the feature test of libnvptx: fma, mad.hi and saturation.
 */

#include "features_test.h"

/* ---- fma and mad.rn ----------------------------------------------------- */

static nir_alu_instr *
find_alu(nir_shader *shader, nir_op op)
{
   nir_foreach_function_impl(impl, shader)
      nir_foreach_block(blk, impl)
         nir_foreach_instr(i, blk)
            if (i->type == nir_instr_type_alu &&
                nir_instr_as_alu(i)->op == op)
               return nir_instr_as_alu(i);
   return NULL;
}

static unsigned
count_op(nir_shader *shader, nir_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader)
      nir_foreach_block(blk, impl)
         nir_foreach_instr(i, blk)
            n += i->type == nir_instr_type_alu &&
                 nir_instr_as_alu(i)->op == op;
   return n;
}

/* The fma forms: one fused, exact ffma; the rounding mode is required. */
static void
test_fma(void)
{
   static const char fmt[] =
      ".visible .entry k()\n{\n\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<6>;\n"
      "\t%s\n\tst.global.b32 [%%rd1], %%r4;\n\tret;\n}\n";
   static const char fmt64[] =
      ".visible .entry k()\n{\n\t.reg .b64 %%rd<6>;\n"
      "\t%s\n\tst.global.b64 [%%rd1], %%rd5;\n\tret;\n}\n";
   static const char *const f32_forms[] = {
      "fma.rn.f32 %r4, %r1, %r2, %r3;",
      "fma.rn.ftz.f32 %r4, %r1, %r2, %r3;",
      "fma.rn.ftz.sat.f32 %r4, %r1, %r2, %r3;",
      "fma.rn.sat.f32 %r4, %r1, %r2, %r3;",
      "mad.rn.f32 %r4, %r1, %r2, %r3;",
   };
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(f32_forms); i++) {
      s = accepted(ctx, f32_forms[i], ralloc_asprintf(ctx, fmt, f32_forms[i]),
                   "k");
      if (s) {
         nir_alu_instr *f = find_alu(s, nir_op_ffma);

         check(count_op(s, nir_op_ffma) == 1 && count_op(s, nir_op_fmul) == 0 &&
               count_op(s, nir_op_fadd) == 0 &&
               f && nir_alu_instr_is_exact(f),
               f32_forms[i], "ffma x%u, fmul x%u, fadd x%u, exact %d",
               count_op(s, nir_op_ffma), count_op(s, nir_op_fmul),
               count_op(s, nir_op_fadd), f && nir_alu_instr_is_exact(f));
         if (strstr(f32_forms[i], "sat"))
            check(count_op(s, nir_op_fsat) == 1, f32_forms[i], "the .sat "
                  "saturates once: fsat x%u", count_op(s, nir_op_fsat));
         else
            check(count_op(s, nir_op_fsat) == 0, f32_forms[i],
                  "no saturation without .sat");
      }
   }

   s = accepted(ctx, "fma.rn.f64", ralloc_asprintf(ctx, fmt64,
                "fma.rn.f64 %rd5, %rd2, %rd3, %rd4;"), "k");
   if (s) {
      nir_alu_instr *f = find_alu(s, nir_op_ffma);

      check(f && f->def.bit_size == 64 && nir_alu_instr_is_exact(f) &&
            count_op(s, nir_op_fmul) == 0 && count_op(s, nir_op_fadd) == 0,
            "fma.rn.f64 is one exact 64-bit ffma", "ffma %p", (void *)f);
   }

   /* .ftz flushes the three operands and the result: 4 more tests of ult. */
   {
      nir_shader *plain = accepted(ctx, "fma.rn.f32 for the flush count",
         ralloc_asprintf(ctx, fmt, f32_forms[0]), "k");
      nir_shader *ftz = accepted(ctx, "fma.rn.ftz.f32 for the flush count",
         ralloc_asprintf(ctx, fmt, f32_forms[1]), "k");

      if (plain && ftz)
         check(count_op(ftz, nir_op_ult) == count_op(plain, nir_op_ult) + 4,
               "fma.rn.ftz.f32 flushes three operands and the result",
               "%u against %u", count_op(ftz, nir_op_ult),
               count_op(plain, nir_op_ult));
   }

   /* Refusals: never a silent round to nearest. */
   refused("fma.rz.f32 is refused", ralloc_asprintf(ctx, fmt,
           "fma.rz.f32 %r4, %r1, %r2, %r3;"), "k",
           "the modifier rz of the instruction fma is not supported yet");
   refused("fma.rm.f32 is refused", ralloc_asprintf(ctx, fmt,
           "fma.rm.f32 %r4, %r1, %r2, %r3;"), "k",
           "the modifier rm of the instruction fma is not supported yet");
   refused("fma.rp.f64 is refused", ralloc_asprintf(ctx, fmt64,
           "fma.rp.f64 %rd5, %rd2, %rd3, %rd4;"), "k",
           "the modifier rp of the instruction fma is not supported yet");
   refused("fma without a rounding mode is refused", ralloc_asprintf(ctx, fmt,
           "fma.f32 %r4, %r1, %r2, %r3;"), "k", "fma needs a rounding mode");
   refused("mad.f32 without a rounding mode is refused", ralloc_asprintf(ctx, fmt,
           "mad.f32 %r4, %r1, %r2, %r3;"), "k", "mad needs a rounding mode");
   refused("mad.f64 without a rounding mode is refused", ralloc_asprintf(ctx, fmt64,
           "mad.f64 %rd5, %rd2, %rd3, %rd4;"), "k", "mad needs a rounding mode");
   refused("fma.rn.ftz.f64 is refused", ralloc_asprintf(ctx, fmt64,
           "fma.rn.ftz.f64 %rd5, %rd2, %rd3, %rd4;"), "k",
           "the modifier ftz of the instruction fma needs the type f32");
   refused("fma.rn.sat.f64 is refused", ralloc_asprintf(ctx, fmt64,
           "fma.rn.sat.f64 %rd5, %rd2, %rd3, %rd4;"), "k",
           "the modifier sat of the instruction fma needs the type f32");
   refused("fma.rn.s32 is refused", ralloc_asprintf(ctx, fmt,
           "fma.rn.s32 %r4, %r1, %r2, %r3;"), "k",
           "the instruction fma is supported for f32 and f64 only");
   refused("fma.rn.f16 is refused", ralloc_asprintf(ctx, fmt,
           "fma.rn.f16 %r4, %r1, %r2, %r3;"), "k",
           "the instruction fma is supported for f32 and f64 only");
   refused("fma with three operands is refused", ralloc_asprintf(ctx, fmt,
           "fma.rn.f32 %r4, %r1, %r2;"), "k", "takes 4 operands");
   refused("mad.rz.f32 is refused", ralloc_asprintf(ctx, fmt,
           "mad.rz.f32 %r4, %r1, %r2, %r3;"), "k",
           "the modifier rz of the instruction mad is not supported yet");
   ralloc_free(ctx);
}

/*
 * The fusion is real: a * b + c with a = 1 + 2^-12, b = a, c = -(1 + 2^-11).
 * The exact product is 1 + 2^-11 + 2^-24, a tie on the grid of f32, so a
 * multiply that rounds first gives 1 + 2^-11 and the sum is 0; the fused
 * operation gives 2^-24.  The NIR that the builder makes for the PTX
 * instruction is run by the evaluator and must give the fused value.
 */
static void
test_fma_fused_numeric(void)
{
   static const char fmt[] =
      ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<5>;\n"
      "\tmov.u64 %%rd1, 0;\n\tmov.b32 %%r1, 0x3f800800;\n"
      "\tmov.b32 %%r2, 0x3f800800;\n\tmov.b32 %%r3, 0xbf801000;\n"
      "\t%s\n\tst.global.b32 [%%rd1], %%r4;\n\tret;\n}\n";
   static const char *const forms[] = {
      "fma.rn.f32 %r4, %r1, %r2, %r3;",
      "mad.rn.f32 %r4, %r1, %r2, %r3;",
   };
   volatile float a = u2f(0x3f800800), c = u2f(0xbf801000);
   volatile float prod = a * a;
   unsigned i;

   check(f2u(prod + c) == 0 && f2u(fmaf(a, a, c)) == 0x33800000,
         "the operands separate the fused sum from the rounded one",
         "separate %08x fused %08x", f2u(prod + c), f2u(fmaf(a, a, c)));

   for (i = 0; i < ARRAY_SIZE(forms); i++) {
      void *ctx = ralloc_context(NULL);
      nir_shader *s = accepted(ctx, forms[i],
                               ralloc_asprintf(ctx, fmt, forms[i]), "k");
      nir_intrinsic_instr *st = s ? find_intr(s, nir_intrinsic_store_global, 0)
                                  : NULL;

      if (st) {
         struct ev e = { 0 };
         uint32_t got = (uint32_t)ev_def(&e, st->src[0].ssa);

         check(!e.bad && got == 0x33800000, forms[i],
               "fused result %08x, want 33800000 (bad %d)", got, e.bad);
      } else if (s) {
         check(false, forms[i], "no store in the NIR");
      }
      ralloc_free(ctx);
   }
}

/* ---- the values of mad.hi and of .sat ------------------------------------ */

/*
 * The value that a kernel computes: the NIR of the kernel is built and the
 * evaluator of this file walks it.  bad says whether the evaluator could
 * not compute the value.
 */
static uint32_t
value_of(void *ctx, const char *body, bool *bad)
{
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);
   struct ev e = { 0 };
   nir_intrinsic_instr *st;
   uint32_t got = 0;

   *bad = true;
   if (!s)
      return 0;

   st = find_intr(s, nir_intrinsic_store_global, 0);
   if (!st)
      return 0;

   got = (uint32_t)ev_def(&e, st->src[0].ssa);
   *bad = e.bad;
   return got;
}

/* One case of a value test: the text of the kernel, the value it computes
 * and what the case is about.
 */
struct value_case {
   const char *text;
   uint32_t want;
   const char *what;
};

/* The value of every case, and the check of each of them. */
static void
check_values(void *ctx, const char *fmt, const struct value_case *cases,
             unsigned n)
{
   unsigned i;

   for (i = 0; i < n; i++) {
      bool bad = true;
      uint32_t got = value_of(ctx, ralloc_asprintf(ctx, fmt, cases[i].text),
                              &bad);

      check(!bad && got == cases[i].want, cases[i].what,
            "got %08x, want %08x (bad %d)", got, cases[i].want, bad);
   }
}

/*
 * The high half of the product, and the add of mad to it.  The ISA says
 * that mad.hi is the high half of the product plus c: the value of
 * 0x00010000 * 0x00010000 is 0x1_0000_0000, whose high half is one, and
 * mad adds c to it.
 */
static void
test_mad_hi_values(void)
{
   static const char fmt[] =
      ".visible .entry k(.param .u64 p)\n{\n"
      "\t.reg .b64 %%rd<3>;\n\t.reg .b32 %%r<4>;\n"
      "\tld.param.u64 %%rd0, [p];\n\tcvta.to.global.u64 %%rd1, %%rd0;\n"
      "\t%s\n\tst.global.u32 [%%rd1], %%r1;\n\tret;\n}\n";
   static const struct value_case cases[] = {
      { "mad.hi.s32 %r1, 0x00010000, 0x00010000, 1;", 2,
        "mad.hi.s32: the high half of the product plus one" },
      { "mad.hi.u32 %r1, 0x00010000, 0x00010000, 1;", 2,
        "mad.hi.u32: the high half of the product plus one" },
      { "mad.hi.s32 %r1, 0xffff0000, 0xffff0000, 0;", 1,
        "mad.hi.s32: the high half of a negative product" },
      { "mul.hi.s32 %r1, 0x00010000, 0x00010000;", 1,
        "mul.hi.s32: the high half of the product" },
   };
   void *ctx = ralloc_context(NULL);

   check_values(ctx, fmt, cases, ARRAY_SIZE(cases));

   ralloc_free(ctx);
}

/*
 * The .sat of the ISA: the clamp of a float to the range [0.0, 1.0], with
 * a NaN becoming +0.0.  The value is the one the ISA asks for.
 */
static void
test_sat_values(void)
{
   static const char fmt[] =
      ".visible .entry k(.param .u64 p)\n{\n"
      "\t.reg .b64 %%rd<3>;\n\t.reg .f32 %%f<4>;\n"
      "\tld.param.u64 %%rd0, [p];\n\tcvta.to.global.u64 %%rd1, %%rd0;\n"
      "\tmov.f32 %%f1, 0f%s;\n"
      "\tmad.rn.sat.f32 %%f2, %%f1, 0f00000000, %%f1;\n"
      "\tst.global.f32 [%%rd1], %%f2;\n\tret;\n}\n";
   static const struct value_case cases[] = {
      { "c0a00000", 0x00000000, ".sat: -5.0 becomes 0.0" },
      { "40000000", 0x3f800000, ".sat: 2.0 becomes 1.0" },
      { "3f000000", 0x3f000000, ".sat: 0.5 stays 0.5" },
      { "7fc00000", 0x00000000, ".sat: a NaN becomes 0.0" },
   };
   void *ctx = ralloc_context(NULL);

   check_values(ctx, fmt, cases, ARRAY_SIZE(cases));

   ralloc_free(ctx);
}

void
run_fma(void)
{
   test_fma();
   test_fma_fused_numeric();
   test_mad_hi_values();
   test_sat_values();
}
