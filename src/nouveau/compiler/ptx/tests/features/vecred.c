/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/vecred.c: the feature test of libnvptx: red.global.add.v2.f32 and
 * .v4.f32, the vector reduction.  The ISA makes each element atomic, not the
 * whole vector, so the test wants one atomic add for each element, at the
 * address of the element, with its value.
 */

#include "features_test.h"

#define KHEAD                                                               \
   ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<3>;\n"             \
   "\t.reg .b32 %r<9>;\n\t.reg .f32 %f<9>;\n\t.reg .b16 %h<3>;\n"       \
   "\t.reg .f64 %d<3>;\n"           \
   "\t.shared .align 16 .b8 buf[64];\n\tld.param.u64 %rd1, [p];\n"          \
   "\tmov.b32 %r1, 0x3f800000;\n\tmov.b32 %r2, 0x40000000;\n"               \
   "\tmov.b32 %r3, 0x40400000;\n\tmov.b32 %r4, 0x40800000;\n\t"

/* The kernel of the instruction between the registers and the return. */
static char *
kernel(void *ctx, const char *insn)
{
   return ralloc_asprintf(ctx, "%s%s\n\tret;\n}\n", KHEAD, insn);
}

/* The bits of the four values the kernels add: 1.0, 2.0, 3.0 and 4.0. */
static const uint32_t red_bits[] = { 0x3f800000, 0x40000000, 0x40400000,
                                     0x40800000 };

/* One atomic add of the element at the address of the element. */
static void
check_red(const char *insn, unsigned width, unsigned off)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s;
   unsigned i, bad = 0;

   s = lower_full(ctx, kernel(ctx, insn), "k", NULL, &diag);
   if (!s) {
      check(false, insn, "%s", diag.msg);
      ralloc_free(ctx);
      return;
   }

   if (count_intr(s, nir_intrinsic_global_atomic) != width)
      bad++;
   for (i = 0; i < width; i++) {
      nir_intrinsic_instr *a = find_intr(s, nir_intrinsic_global_atomic, i);
      struct ev e = { 0 };

      if (!a || nir_intrinsic_atomic_op(a) != nir_atomic_op_fadd ||
          a->def.bit_size != 32)
         bad++;
      else if (ev_def(&e, a->src[0].ssa) != EV_GLOBAL_BASE + off + 4 * i ||
               ev_def(&e, a->src[1].ssa) != red_bits[i])
         bad++;
   }
   check(bad == 0, insn, "%u of %u atomics are wrong", bad, width);
   ralloc_free(ctx);
}

/*
 * Where the barrier of a release or an acquire is, against the atomics: a
 * release is before the first atomic and an acquire after the last.
 */
static void
check_ordering(const char *insn, bool release)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, kernel(ctx, insn), "k", NULL, &diag);
   int idx = 0, first_atomic = -1, last_atomic = -1, barrier = -1;

   if (s) {
      nir_foreach_function_impl(impl, s) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               nir_intrinsic_instr *i;

               idx++;
               if (instr->type != nir_instr_type_intrinsic)
                  continue;
               i = nir_instr_as_intrinsic(instr);
               if (i->intrinsic == nir_intrinsic_barrier)
                  barrier = idx;
               if (i->intrinsic == nir_intrinsic_global_atomic) {
                  if (first_atomic < 0)
                     first_atomic = idx;
                  last_atomic = idx;
               }
            }
         }
      }
   }
   check(s && barrier > 0 && first_atomic > 0 &&
            (release ? barrier < first_atomic : barrier > last_atomic),
         insn, "%s", s ? "the barrier is not where the ISA puts it" : diag.msg);
   ralloc_free(ctx);
}

/* An instruction the builder refuses, and the words of the reason. */
struct red_refusal {
   const char *insn;
   const char *msg;
};

void
run_vecred(void)
{
   static const struct red_refusal r[] = {
      { "red.global.add.noftz.v2.f16x2 [%rd1], {%r1, %r2};", "the type .f16x2" },
      { "red.global.add.noftz.v2.f16 [%rd1], {%h1, %h2};", "32 and 64 bits" },
      { "red.shared.add.v2.f32 [buf], {%f1, %f2};", "on .shared is not supported" },
      { "red.global.add.v2.u32 [%rd1], {%r1, %r2};", "takes .f32, not .u32" },
      { "red.global.min.v2.f32 [%rd1], {%f1, %f2};",
        "the operation min is not supported on floats" },
      { "red.global.add.v4.f32 [%rd1], {%f1, %f2};", "a vector of 4 values" },
      { "atom.global.add.v2.f32 %f3, [%rd1], {%f1, %f2};", "only red takes" },
      { "red.global.add.noftz.v2.bf16x2 [%rd1], {%r1, %r2};", "the type .bf16x2" },
      { "red.global.add.noftz.u32 [%rd1], %r1;", "is taken on .f32 only" },
      { "red.global.add.noftz.f16x2 [%rd1], %r1;", "the type .f16x2" },
      { "red.global.add.noftz.f64 [%rd1], %d1;", "is taken on .f32 only" },
   };
   unsigned i;

   check_red("red.global.add.noftz.v2.f32 [%rd1+16], {%r1, %r2};", 2, 16);
   check_red("red.global.add.noftz.v4.f32 [%rd1+32], {%r1, %r2, %r3, %r4};", 4, 32);
   check_red("red.relaxed.gpu.global.add.v2.f32 [%rd1], {%r1, %r2};", 2, 0);

   check_ordering("red.release.gpu.global.add.v2.f32 [%rd1], {%r1, %r2};", true);
   check_ordering("red.acquire.gpu.global.add.v2.f32 [%rd1], {%r1, %r2};",
                  false);

   for (i = 0; i < ARRAY_SIZE(r); i++) {
      void *ctx = ralloc_context(NULL);

      refused(r[i].insn, kernel(ctx, r[i].insn), "k", r[i].msg);
      ralloc_free(ctx);
   }
}
