/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/bits_div.c: the feature test of libnvptx: shifts, logic and the division.
 */

#include "features_test.h"

/* ---- shifts and logic --------------------------------------------------- */

static void
test_shifts(void)
{
   static const uint64_t xs[] = { 0, 1, 0x80000001u, 0xffffffffu, 0x12345678u,
                                  0x8000000000000001ull, 0xfedcba9876543210ull };
   static const unsigned cnt[] = { 0, 1, 7, 31, 32, 33, 63, 64, 65, 1000 };
   static const struct {
      const char *op, *ty;
      unsigned bits;
      bool is_signed;
   } ops[] = {
      { "shl", "b32", 32, false }, { "shr", "u32", 32, false },
      { "shr", "s32", 32, true },  { "shl", "b64", 64, false },
      { "shr", "u64", 64, false }, { "shr", "s64", 64, true },
      { "shl", "b16", 16, false }, { "shr", "s16", 16, true },
   };
   unsigned o, xi, ci, bad = 0, n = 0;

   for (o = 0; o < ARRAY_SIZE(ops); o++) {
      for (xi = 0; xi < ARRAY_SIZE(xs); xi++) {
         for (ci = 0; ci < ARRAY_SIZE(cnt); ci++) {
            void *ctx = ralloc_context(NULL);
            struct ptx_diag diag;
            uint64_t mask = ops[o].bits == 64 ? ~0ull
                                              : (1ull << ops[o].bits) - 1;
            uint64_t x = xs[xi] & mask, want;
            char *body = ralloc_asprintf(
               ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                    "\t.reg .b%u %%v<3>;\n\tld.param.u64 %%rd1, [p];\n"
                    "\tmov.b%u %%v1, %llu;\n\t%s.%s %%v2, %%v1, %u;\n"
                    "\tst.global.b%u [%%rd1], %%v2;\n\tret;\n}\n",
               ops[o].bits, ops[o].bits, (unsigned long long)x, ops[o].op,
               ops[o].ty, cnt[ci], ops[o].bits);
            nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);
            nir_intrinsic_instr *st =
               s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
            struct ev e = { 0 };
            uint64_t got = st ? ev_def(&e, st->src[0].ssa) : 0;

            if (cnt[ci] >= ops[o].bits)
               want = (ops[o].is_signed && ops[o].op[2] == 'r' &&
                       (x >> (ops[o].bits - 1)))
                         ? mask : 0;
            else if (ops[o].op[2] == 'l')
               want = (x << cnt[ci]) & mask;
            else if (ops[o].is_signed) {
               int64_t sx = (int64_t)(x << (64 - ops[o].bits)) >> (64 - ops[o].bits);

               want = (uint64_t)(sx >> cnt[ci]) & mask;
            } else
               want = x >> cnt[ci];
            n++;
            if (!st || e.bad || (got & mask) != want) {
               if (bad++ < 5)
                  printf("# %s.%s %#llx by %u: got %#llx want %#llx (%s)\n",
                         ops[o].op, ops[o].ty, (unsigned long long)x, cnt[ci],
                         (unsigned long long)got, (unsigned long long)want,
                         diag.msg);
            }
            ralloc_free(ctx);
         }
      }
   }
   check(bad == 0, "shifts follow the ISA, counts of the width and more too",
         "%u of %u cases are wrong", bad, n);

}

static void
test_logic(void)
{
   {
      static const struct {
         const char *insn;
         uint64_t a, b, want;
      } logic[] = {
         { "and.b32 %v2, %v1, 0xff00ff00;", 0x12345678, 0, 0x12005600 },
         { "or.b32 %v2, %v1, 0xff00ff00;", 0x12345678, 0, 0xff34ff78 },
         { "xor.b32 %v2, %v1, 0xffffffff;", 0x12345678, 0, 0xedcba987 },
         { "not.b32 %v2, %v1;", 0x12345678, 0, 0xedcba987 },
      };
      unsigned i, wrong = 0;

      for (i = 0; i < ARRAY_SIZE(logic); i++) {
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag;
         char *body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                 "\t.reg .b32 %%v<3>;\n\tld.param.u64 %%rd1, [p];\n"
                 "\tmov.b32 %%v1, %llu;\n\t%s\n"
                 "\tst.global.b32 [%%rd1], %%v2;\n\tret;\n}\n",
            (unsigned long long)logic[i].a, logic[i].insn);
         nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);
         nir_intrinsic_instr *st =
            s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
         struct ev e = { 0 };

         if (!st || (uint32_t)ev_def(&e, st->src[0].ssa) != logic[i].want)
            wrong++;
         ralloc_free(ctx);
      }
      check(wrong == 0, "and, or, xor and not compute their values", "%u wrong",
            wrong);
   }

   {
      /* not.pred is 1 for 0 and 0 for 1, so a guard on it still decides. */
      unsigned k, wrong = 0;

      for (k = 0; k < 2; k++) {
         void *ctx = ralloc_context(NULL);
         struct ptx_diag diag;
         char *body = ralloc_asprintf(
            ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                 "\t.reg .b32 %%r<2>;\n\t.reg .pred %%p<3>;\n"
                 "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %u;\n"
                 "\tsetp.ne.u32 %%p1, %%r1, 0;\n\tnot.pred %%p2, %%p1;\n"
                 "\tst.global.u32 [%%rd1], %%p2;\n\tret;\n}\n", k);
         nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);
         nir_intrinsic_instr *st =
            s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
         struct ev e = { 0 };

         if (!st || ev_def(&e, st->src[0].ssa) != (k ? 0u : 1u) || e.bad)
            wrong++;
         ralloc_free(ctx);
      }
      check(wrong == 0, "not.pred gives 1 for 0 and 0 for 1", "%u wrong",
            wrong);
   }

   refused("a shift of a float is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n"
           "\tshl.f32 %r1, %r2, 1;\n\tret;\n}\n", "k", "does not take a float");
   refused("a shift without a type is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n"
           "\tshl %r1, %r2, 1;\n\tret;\n}\n", "k", "does not name the type");
   refused("a shift with two operands is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n"
           "\tshl.b32 %r1, %r2;\n\tret;\n}\n", "k", "takes 3 operands, not 2");
   refused("not with three operands is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n"
           "\tnot.b32 %r1, %r2, %r2;\n\tret;\n}\n", "k", "takes 2 operands");
}

/* ---- div.rn.f32 --------------------------------------------------------- */

static nir_def *
rcp_off(nir_builder *b, nir_def *x, void *data)
{
   int delta = *(int *)data;
   nir_def *r = nir_frcp(b, x);

   return delta ? nir_iadd_imm(b, r, delta) : r;
}

uint32_t
f2u(float f)
{
   uint32_t u;

   memcpy(&u, &f, 4);
   return u;
}

float
u2f(uint32_t u)
{
   float f;

   memcpy(&f, &u, 4);
   return f;
}

static uint32_t
host_div(uint32_t a, uint32_t b)
{
   volatile float x = u2f(a), y = u2f(b);

   return f2u(x / y);
}

static bool
div_same(uint32_t got, uint32_t want)
{
   if ((got & 0x7fffffff) > 0x7f800000 && (want & 0x7fffffff) > 0x7f800000)
      return true;
   return got == want;
}

static uint64_t rng_state = 88172645463325252ull;

static uint32_t
rng(void)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 7;
   rng_state ^= rng_state << 17;
   return (uint32_t)(rng_state >> 16);
}

/* The NIR of the quotient of two inputs of the buffer, optimized or not. */
static const nir_shader_compiler_options div_options = { 0 };

static nir_shader *
div_shader(int *delta, bool optimize, nir_def **result_src)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE,
                                                  &div_options, "div");
   nir_def *x = nir_ldc_nv(&b, 1, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
                           .access = ACCESS_CAN_REORDER, .align_mul = 4,
                           .align_offset = 0);
   nir_def *y = nir_ldc_nv(&b, 1, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 4),
                           .access = ACCESS_CAN_REORDER, .align_mul = 4,
                           .align_offset = 0);
   nir_def *r = ptx_nir_div_rn_f32(&b, x, y, rcp_off, delta);

   nir_store_global(&b, r, nir_imm_int64(&b, 0), .align_mul = 4,
                    .align_offset = 0, .write_mask = 1);
   if (optimize) {
      /* What NAK runs on it before it makes code. */
      nir_opt_algebraic(b.shader);
      nir_opt_constant_folding(b.shader);
      nir_opt_cse(b.shader);
      nir_opt_algebraic_late(b.shader);
      nir_opt_dce(b.shader);
   }
   *result_src = find_intr(b.shader, nir_intrinsic_store_global, 0)->src[0].ssa;
   return b.shader;
}

static unsigned
run_div(int delta, bool optimize, const uint32_t (*pairs)[2], unsigned n,
        const char *what)
{
   nir_def *res;
   nir_shader *s = div_shader(&delta, optimize, &res);
   unsigned i, bad = 0;

   for (i = 0; i < n; i++) {
      struct ev e = { .in = { pairs[i][0], pairs[i][1] } };
      uint32_t got = (uint32_t)ev_def(&e, res);
      uint32_t want = host_div(pairs[i][0], pairs[i][1]);

      if (e.bad || !div_same(got, want)) {
         if (bad++ < 4)
            printf("# %s: %08x / %08x = %08x, want %08x\n", what, pairs[i][0],
                   pairs[i][1], got, want);
      }
   }
   ralloc_free(s);
   return bad;
}

static void
test_div(void)
{
   static const uint32_t special[] = {
      0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007fffff, 0x807fffff,
      0x00800000, 0x80800000, 0x3f800000, 0xbf800000, 0x3fc00000, 0x40490fdb,
      0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7fc00000, 0xffc00001,
      0x3f7fffff, 0x3f800001, 0x3fffffff, 0x40000000, 0x7e800000, 0x01000000,
   };
   static const uint32_t hard_mb[] = { 0x3fffffff, 0x3f800000, 0x3f800001,
                                       0x3ffffffe, 0x3fc00000, 0x3faaaaab };
   static const int deltas[] = { 0, 1, -1, 2, -3 };
   uint32_t (*pairs)[2];
   unsigned n = 0, cap = 40000, i, j, d, bad;

   pairs = malloc(cap * sizeof(*pairs));

   /* Every class against every class. */
   for (i = 0; i < ARRAY_SIZE(special); i++)
      for (j = 0; j < ARRAY_SIZE(special); j++) {
         pairs[n][0] = special[i];
         pairs[n++][1] = special[j];
      }

   /* Denormal results: ties of the grid, and the edges of the range. */
   for (i = 0; i < 300; i++) {
      pairs[n][0] = i;
      pairs[n++][1] = 0x40000000; /* a denormal over 2: a tie for odd i */
      pairs[n][0] = i;
      pairs[n++][1] = 0x40800000; /* over 4 */
      pairs[n][0] = i | 0x00400000;
      pairs[n++][1] = 0x40000000 + (i << 12);
      pairs[n][0] = 0x00800000 + i;
      pairs[n++][1] = 0x3f800000 + (i * 7919);
      pairs[n][0] = 0x00800000 + i * 31;
      pairs[n++][1] = 0x4b800000 + i;     /* the result is below the grid */
      pairs[n][0] = 0x7f7fffff - i;
      pairs[n++][1] = 0x3f000000 + (i % 3); /* near the overflow */
      pairs[n][0] = 0x7f7fffff - i * 5;
      pairs[n++][1] = 0x3f7fffff - (i % 4);
   }

   /* The reciprocal that the fix-up of the last ulp is for, with many numerators. */
   for (i = 0; i < ARRAY_SIZE(hard_mb); i++)
      for (j = 0; j < 400; j++) {
         pairs[n][0] = (0x3f800000 + (rng() & 0x7fffff)) +
                       ((rng() % 40) << 23) - (20u << 23);
         pairs[n++][1] = hard_mb[i] + ((j % 3) ? 0 : (1u << 23));
      }

   /* Random inputs of every class. */
   while (n < cap) {
      uint32_t a = (rng() << 1) ^ rng(), b = (rng() << 1) ^ rng();

      switch (rng() % 5) {
      case 1:
         a &= 0x80ffffff;
         break;
      case 2:
         b &= 0x80ffffff;
         break;
      case 3:
         a = (a & 0x807fffff) | ((rng() % 40) << 23);
         b = (b & 0x807fffff) | ((100 + rng() % 40) << 23);
         break;
      case 4:
         a = (a & 0x807fffff) | ((rng() % 255) << 23);
         b = (b & 0x807fffff) | ((rng() % 255) << 23);
         break;
      }
      pairs[n][0] = a;
      pairs[n++][1] = b;
   }

   for (d = 0; d < ARRAY_SIZE(deltas); d++) {
      char what[64];
      unsigned cases = d == 0 ? n : 12000;

      snprintf(what, sizeof(what), "rcp off by %d ulp", deltas[d]);
      bad = run_div(deltas[d], false, pairs, cases, what);
      check(bad == 0, what, "%u of %u quotients are not the IEEE quotient", bad,
            cases);
   }

   bad = run_div(0, true, pairs, 12000, "after the NIR optimizations");
   check(bad == 0, "the quotient survives the optimizations NAK runs",
         "%u of %u quotients are wrong", bad, 12000u);

   free(pairs);
}

/* The PTX forms of div.f32. */
static void
test_div_forms(void)
{
   static const char fmt[] =
      ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
      "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
      "\tld.global.b32 %%r1, [%%rd1];\n\tld.global.b32 %%r2, [%%rd1+4];\n"
      "\t%s\n\tst.global.b32 [%%rd1+8], %%r3;\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   nir_shader *rn, *ftz, *approx, *full;
   char *t;

   t = ralloc_asprintf(ctx, fmt, "div.rn.f32 %r3, %r1, %r2;");
   rn = accepted(ctx, "div.rn.f32 lowers", t, "k");
   t = ralloc_asprintf(ctx, fmt, "div.rn.ftz.f32 %r3, %r1, %r2;");
   ftz = accepted(ctx, "div.rn.ftz.f32 lowers", t, "k");
   t = ralloc_asprintf(ctx, fmt, "div.approx.f32 %r3, %r1, %r2;");
   approx = accepted(ctx, "div.approx.f32 lowers", t, "k");
   t = ralloc_asprintf(ctx, fmt, "div.full.f32 %r3, %r1, %r2;");
   full = accepted(ctx, "div.full.f32 lowers", t, "k");

   if (rn && ftz && approx && full) {
      unsigned rn_ult = 0, ftz_ult = 0, fd = 0;

      nir_foreach_function_impl(impl, rn)
         nir_foreach_block(blk, impl)
            nir_foreach_instr(i, blk)
               if (i->type == nir_instr_type_alu) {
                  fd += nir_instr_as_alu(i)->op == nir_op_fdiv;
                  rn_ult += nir_instr_as_alu(i)->op == nir_op_ult;
               }
      check(fd == 0 && rn_ult > 0, "div.rn.f32 is not an fdiv", "fdiv %u", fd);
      nir_foreach_function_impl(impl, ftz)
         nir_foreach_block(blk, impl)
            nir_foreach_instr(i, blk)
               if (i->type == nir_instr_type_alu)
                  ftz_ult += nir_instr_as_alu(i)->op == nir_op_ult;
      check(ftz_ult == rn_ult + 3, "div.rn.ftz.f32 flushes both operands and "
            "the result", "%u against %u", ftz_ult, rn_ult);
      fd = 0;
      nir_foreach_function_impl(impl, approx)
         nir_foreach_block(blk, impl)
            nir_foreach_instr(i, blk)
               fd += i->type == nir_instr_type_alu &&
                     nir_instr_as_alu(i)->op == nir_op_fdiv;
      check(fd == 1, "div.approx.f32 may use the reciprocal (an fdiv)", "%u", fd);
      fd = 0;
      nir_foreach_function_impl(impl, full)
         nir_foreach_block(blk, impl)
            nir_foreach_instr(i, blk)
               fd += i->type == nir_instr_type_alu &&
                     nir_instr_as_alu(i)->op == nir_op_fdiv;
      check(fd == 1, "div.full.f32 may use the reciprocal (an fdiv)", "%u", fd);
   }

   /* .ftz flushes the two operands and the result in the .approx and .full
    * forms too: three flushes (one ult each) around the one fdiv. */
   {
      static const char *const forms[] = { "div.approx.ftz.f32 %r3, %r1, %r2;",
                                           "div.full.ftz.f32 %r3, %r1, %r2;" };
      unsigned k;

      for (k = 0; k < ARRAY_SIZE(forms); k++) {
         nir_shader *s = accepted(ctx, forms[k],
                                  ralloc_asprintf(ctx, fmt, forms[k]), "k");
         unsigned ult = 0, fdivs = 0;

         if (!s)
            continue;
         nir_foreach_function_impl(impl, s)
            nir_foreach_block(blk, impl)
               nir_foreach_instr(i, blk)
                  if (i->type == nir_instr_type_alu) {
                     ult += nir_instr_as_alu(i)->op == nir_op_ult;
                     fdivs += nir_instr_as_alu(i)->op == nir_op_fdiv;
                  }
         check(ult == 3 && fdivs == 1, ralloc_asprintf(ctx, "%s flushes both "
               "operands and the result", forms[k]), "%u flushes, %u fdiv",
               ult, fdivs);
      }
   }

   refused("div.rn.approx.f32 names two forms and is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tdiv.rn.approx.f32 %r3, %r1, %r2;\n\tret;\n}\n", "k",
           "div.f32 takes one form");
   refused("div.approx.full.f32 names two forms and is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tdiv.approx.full.f32 %r3, %r1, %r2;\n\tret;\n}\n", "k",
           "div.f32 takes one form");
   refused("div.f32 without a form is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tdiv.f32 %r3, %r1, %r2;\n\tret;\n}\n", "k",
           "div.f32 needs a form");
   refused("div.rz.f32 is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tdiv.rz.f32 %r3, %r1, %r2;\n\tret;\n}\n", "k",
           "the modifier rz of the instruction div is not supported yet");
   refused("div.rn.f32 with two operands is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tdiv.rn.f32 %r3, %r1;\n\tret;\n}\n", "k", "takes 3 operands");
   ralloc_free(ctx);
}

void
run_bits_div(void)
{
   test_shifts();
   test_logic();
   test_div();
   test_div_forms();
}
