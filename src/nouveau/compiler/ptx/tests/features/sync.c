/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/sync.c: the feature test of libnvptx: barriers, fences, atomics and shuffles.
 */

#include "features_test.h"

/* ---- barriers and fences ------------------------------------------------ */

static void
test_barriers(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   nir_intrinsic_instr *b;
   char *body;

   s = accepted(ctx, "bar.sync 0 lowers",
                ".visible .entry k()\n{\n\tbar.sync 0;\n\tret;\n}\n", "k");
   b = s ? find_intr(s, nir_intrinsic_barrier, 0) : NULL;
   check(b && nir_intrinsic_execution_scope(b) == SCOPE_WORKGROUP &&
            nir_intrinsic_memory_scope(b) == SCOPE_WORKGROUP &&
            (nir_intrinsic_memory_modes(b) & nir_var_mem_shared) &&
            (nir_intrinsic_memory_modes(b) & nir_var_mem_global) &&
            nir_intrinsic_memory_semantics(b) == NIR_MEMORY_ACQ_REL,
         "bar.sync is a workgroup barrier that orders shared and global", "");

   s = accepted(ctx, "barrier.sync.aligned 0 lowers",
                ".visible .entry k()\n{\n\tbarrier.sync.aligned 0;\n\tret;\n}\n",
                "k");
   check(s && count_intr(s, nir_intrinsic_barrier) == 1,
         "barrier.sync.aligned is one barrier", "");

   s = accepted(ctx, "barrier.cta.sync 0 lowers",
                ".visible .entry k()\n{\n\tbarrier.cta.sync 0;\n\tret;\n}\n",
                "k");
   check(s && count_intr(s, nir_intrinsic_barrier) == 1,
         "barrier.cta.sync is one barrier", "");

   s = accepted(ctx, "bar.sync with the whole block lowers",
                ".visible .entry k() .reqntid 64, 2, 1;\n{\n\tbar.sync 0, 128;\n"
                "\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_barrier) == 1,
         "bar.sync 0, N with N the .reqntid size is a barrier", "");

   /* A barrier in a branch and a loop survives the structuring. */
   body = ".visible .entry k()\n{\n\t.reg .pred %p<2>;\n\t.reg .b32 %r<3>;\n"
          "\tmov.u32 %r1, %tid.x;\n$L0:\n\tbar.sync 0;\n"
          "\tsetp.lt.u32 %p1, %r1, 4;\n\t@%p1 bra $L1;\n\tbar.sync 0;\n"
          "$L1:\n\tadd.u32 %r1, %r1, 1;\n\tsetp.lt.u32 %p1, %r1, 9;\n"
          "\t@%p1 bra $L0;\n\tret;\n}\n";
   s = accepted(ctx, "barriers in a loop and a branch lower", body, "k");
   check(s && count_intr(s, nir_intrinsic_barrier) == 2,
         "both barriers of the loop are kept", "");

   refused("bar.arrive is refused",
           ".visible .entry k()\n{\n\tbar.arrive 0, 64;\n\tret;\n}\n", "k",
           "bar.arrive is not supported");
   refused("barrier.arrive is refused",
           ".visible .entry k()\n{\n\tbarrier.arrive 0, 64;\n\tret;\n}\n", "k",
           "barrier.arrive is not supported");
   refused("bar.red is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tbar.red.popc.u32 %r1, 0, %r1;\n\tret;\n}\n", "k",
           "is not supported");
   s = accepted(ctx, "bar.warp.sync -1 lowers (the whole warp is together)",
                ".visible .entry k()\n{\n\tbar.warp.sync -1;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_warp_sync_nv) == 1,
         "bar.warp.sync -1 is one warp_sync_nv", "");
   refused("bar.sync 1 is refused",
           ".visible .entry k()\n{\n\tbar.sync 1;\n\tret;\n}\n", "k",
           "the barrier 1 of bar.sync is not supported");
   refused("a barrier number in a register is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n\tbar.sync %r1;\n"
           "\tret;\n}\n", "k", "must be a constant");
   refused("a thread count without .reqntid is refused",
           ".visible .entry k()\n{\n\tbar.sync 0, 128;\n\tret;\n}\n", "k",
           "thread count of bar.sync is not supported");
   refused("a thread count that is not the block is refused",
           ".visible .entry k() .reqntid 256, 1, 1;\n{\n\tbar.sync 0, 128;\n"
           "\tret;\n}\n", "k", "thread count of bar.sync is not supported");
   refused("a thread count in a register is refused",
           ".visible .entry k() .reqntid 256, 1, 1;\n{\n\t.reg .b32 %r<2>;\n"
           "\tbar.sync 0, %r1;\n\tret;\n}\n", "k",
           "thread count of bar.sync is not supported");
   refused("bar without .sync is refused",
           ".visible .entry k()\n{\n\tbar.aligned 0;\n\tret;\n}\n", "k",
           "needs .sync");
   refused("bar.sync without operands is refused",
           ".visible .entry k()\n{\n\tbar.sync;\n\tret;\n}\n", "k",
           "takes a barrier number");
   refused("bar.sync with three operands is refused",
           ".visible .entry k()\n{\n\tbar.sync 0, 1, 2;\n\tret;\n}\n", "k",
           "takes a barrier number");
   refused("bar.sync with a modifier it does not know is refused",
           ".visible .entry k()\n{\n\tbar.sync.bogus 0;\n\tret;\n}\n", "k",
           "the modifier bogus of the instruction bar is not supported");
   ralloc_free(ctx);
}

static void
test_fences(void)
{
   static const struct {
      const char *insn;
      mesa_scope scope;
   } ok[] = {
      { "membar.cta;", SCOPE_WORKGROUP },
      { "membar.gl;", SCOPE_DEVICE },
      { "fence.sc.cta;", SCOPE_WORKGROUP },
      { "fence.sc.gpu;", SCOPE_DEVICE },
      { "fence.acq_rel.cta;", SCOPE_WORKGROUP },
      { "fence.acq_rel.gpu;", SCOPE_DEVICE },
      /* CloudBSD fork: the system scope of NIR is the cross-device one. */
      { "membar.sys;", SCOPE_CROSS_DEVICE },
      { "fence.sc.sys;", SCOPE_CROSS_DEVICE },
      { "fence.acq_rel.sys;", SCOPE_CROSS_DEVICE },
      { "fence.acquire.sys;", SCOPE_CROSS_DEVICE },
      { "fence.release.sys;", SCOPE_CROSS_DEVICE },
      { "fence.acquire.gpu;", SCOPE_DEVICE },
      { "fence.release.cta;", SCOPE_WORKGROUP },
   };
   static const struct {
      const char *insn, *msg;
   } bad[] = {
      { "membar.cluster;", "the modifier cluster" },
      { "fence.sc.cluster;", "the modifier cluster" },
      { "membar;", "needs  a scope" },
      { "fence.sc;", "needs a semantic" },
      { "fence.cta;", "needs a semantic" },
      { "fence.proxy.alias;", "the modifier proxy" },
      { "membar.cta %r1;", "takes no operand" },
      { "fence.sc.release.gpu;", "names more than one semantic" },
      { "fence.acquire.release.sys;", "names more than one semantic" },
      { "fence.release.acq_rel.sys;", "names more than one semantic" },
      { "fence.sc.sys.cta;", "names more than one scope" },
      { "membar.cta.sys;", "names more than one scope" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ok); i++) {
      void *ctx = ralloc_context(NULL);
      char name[96], *body = ralloc_asprintf(
         ctx, ".visible .entry k()\n{\n\t%s\n\tret;\n}\n", ok[i].insn);
      nir_shader *s;
      nir_intrinsic_instr *b;

      snprintf(name, sizeof(name), "%s lowers", ok[i].insn);
      s = accepted(ctx, name, body, "k");
      b = s ? find_intr(s, nir_intrinsic_barrier, 0) : NULL;
      check(b && nir_intrinsic_execution_scope(b) == SCOPE_NONE &&
               nir_intrinsic_memory_scope(b) == ok[i].scope,
            "a fence has no execution scope and the scope it names", "%s",
            ok[i].insn);
      ralloc_free(ctx);
   }

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      char *body = ralloc_asprintf(
         NULL, ".visible .entry k()\n{\n\t.reg .b32 %%r<2>;\n\t%s\n\tret;\n}\n",
         bad[i].insn);
      char name[96];

      snprintf(name, sizeof(name), "%s is refused", bad[i].insn);
      refused(name, body, "k", bad[i].msg);
      ralloc_free(body);
   }
}

/* ---- atomics ------------------------------------------------------------ */

static void
test_atomics(void)
{
   static const struct {
      const char *insn;
      nir_intrinsic_op op;
      nir_atomic_op aop;
      unsigned barriers;
   } ok[] = {
      { "atom.global.add.u32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_iadd, 0 },
      { "atom.global.add.s32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_iadd, 0 },
      { "atom.global.add.f32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_fadd, 0 },
      { "atom.global.min.s32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_imin, 0 },
      { "atom.global.min.u32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_umin, 0 },
      { "atom.global.max.s32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_imax, 0 },
      { "atom.global.max.u64 %q1, [%rd1], %q2;", nir_intrinsic_global_atomic,
        nir_atomic_op_umax, 0 },
      { "atom.global.and.b32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_iand, 0 },
      { "atom.global.or.b32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_ior, 0 },
      { "atom.global.xor.b32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_ixor, 0 },
      { "atom.global.exch.b32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_xchg, 0 },
      { "atom.global.cas.b32 %r1, [%rd1], %r2, %r3;",
        nir_intrinsic_global_atomic_swap, nir_atomic_op_cmpxchg, 0 },
      { "atom.shared.add.u32 %r1, [%rd1], %r2;", nir_intrinsic_shared_atomic,
        nir_atomic_op_iadd, 0 },
      { "atom.shared.cas.b64 %q1, [%rd1], %q2, %q3;",
        nir_intrinsic_shared_atomic_swap, nir_atomic_op_cmpxchg, 0 },
      { "red.global.add.u32 [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_iadd, 0 },
      { "atom.relaxed.sys.global.max.s32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_imax, 0 },
      { "atom.acquire.sys.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 1 },
      { "atom.release.sys.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 1 },
      { "atom.relaxed.gpu.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 0 },
      { "atom.acquire.gpu.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 1 },
      { "atom.release.cta.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 1 },
      { "atom.acq_rel.gpu.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 2 },
      { "atom.global.inc.u32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_inc_wrap, 0 },
      { "atom.global.dec.u32 %r1, [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_dec_wrap, 0 },
      { "atom.shared.inc.u32 %r1, [%rd1], %r2;", nir_intrinsic_shared_atomic,
        nir_atomic_op_inc_wrap, 0 },
      { "atom.shared.dec.u32 %r1, [%rd1], %r2;", nir_intrinsic_shared_atomic,
        nir_atomic_op_dec_wrap, 0 },
      { "red.global.inc.u32 [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_inc_wrap, 0 },
      { "red.global.dec.u32 [%rd1], %r2;", nir_intrinsic_global_atomic,
        nir_atomic_op_dec_wrap, 0 },
      { "red.shared.inc.u32 [%rd1], %r2;", nir_intrinsic_shared_atomic,
        nir_atomic_op_inc_wrap, 0 },
      { "red.shared.dec.u32 [%rd1], %r2;", nir_intrinsic_shared_atomic,
        nir_atomic_op_dec_wrap, 0 },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ok); i++) {
      void *ctx = ralloc_context(NULL);
      char name[128];
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b64 %%q<4>;\n"
              "\t.reg .b32 %%r<4>;\n\t%s\n\tret;\n}\n", ok[i].insn);
      nir_shader *s;
      nir_intrinsic_instr *a;

      snprintf(name, sizeof(name), "%s lowers", ok[i].insn);
      s = accepted(ctx, name, body, "k");
      a = s ? find_intr(s, ok[i].op, 0) : NULL;
      check(a && nir_intrinsic_atomic_op(a) == ok[i].aop &&
               count_intr(s, nir_intrinsic_barrier) == ok[i].barriers,
            "an atomic is the intrinsic and the operation of its form", "%s",
            ok[i].insn);
      ralloc_free(ctx);
   }

}

/* The forms of the atomics the builder refuses. */
static void
test_atomic_refusals(void)
{
   /* Each case is the instruction, a tab and the words of the refusal. */
   static const char *const bad[] = {
      "atom.global.inc.s32 %r1, [%rd1], %r2;" "\t" "atom.inc takes the type .u32, not .s32",
      "atom.global.dec.u64 %r1, [%rd1], %r2;" "\t" "atom.dec takes the type .u32, not .u64",
      "atom.global.inc.f32 %r1, [%rd1], %r2;" "\t" "atom.inc takes the type .u32, not .f32",
      "atom.global.inc.u16 %r1, [%rd1], %r2;" "\t" "atom.inc takes the type .u32, not .u16",
      "red.global.inc.s32 [%rd1], %r2;" "\t" "red.inc takes the type .u32, not .s32",
      "atom.global.min.f32 %r1, [%rd1], %r2;" "\t" "not supported on floats",
      "atom.local.add.u32 %r1, [%rd1], %r2;" "\t" "needs .global or .shared",
      "atom.global.add.u16 %r1, [%rd1], %r2;" "\t" "works on 32 and 64 bits",
      "atom.global.add %r1, [%rd1], %r2;" "\t" "needs an operation and a type",
      "atom.global.u32 %r1, [%rd1], %r2;" "\t" "needs an operation and a type",
      "atom.global.add.u32 %r1, [%rd1];" "\t" "takes 3 operands, not 2",
      "atom.global.cas.b32 %r1, [%rd1], %r2;" "\t" "takes 4 operands, not 3",
      "atom.global.add.u32 [%rd1], %r1, %r2;" "\t" "is not a register",
      "atom.global.add.u32 %r1, %rd1, %r2;" "\t" "does not name an address",
      "atom.global.add.v2.u32 %r1, [%rd1], %r2;" "\t" "v2",
      "red.global.add.u32 %r1, [%rd1], %r2;" "\t" "takes 2 operands, not 3",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      const char *tab = strchr(bad[i], '\t');
      char *insn = ralloc_strndup(NULL, bad[i], tab - bad[i]);
      char *body = ralloc_asprintf(
         NULL, ".visible .entry k()\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 "
               "%%r<4>;\n\t%s\n\tret;\n}\n", insn);
      char name[128];

      snprintf(name, sizeof(name), "%s is refused", insn);
      refused(name, body, "k", tab + 1);
      ralloc_free(body);
      ralloc_free(insn);
   }}

/* ---- shuffles ----------------------------------------------------------- */

static void
test_shfl(void)
{
   static const char *const modes[] = { "up", "down", "bfly", "idx" };
   static const uint32_t bs[] = { 0, 1, 2, 5, 16, 31, 32, 33 };
   static const uint32_t cs[] = { 0x1f, 0x0f, 0x181f, 0x101f, 0x1c03 };
   unsigned m, bi, ci, lane, bad = 0, n = 0;

   for (m = 0; m < 4; m++) {
      for (bi = 0; bi < ARRAY_SIZE(bs); bi++) {
         for (ci = 0; ci < ARRAY_SIZE(cs); ci++) {
            void *ctx = ralloc_context(NULL);
            struct ptx_diag diag;
            char *body = ralloc_asprintf(
               ctx, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
                    "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
                    "\tmov.u32 %%r1, %%tid.x;\n"
                    "\tshfl.sync.%s.b32 %%r2, %%r1, %u, %u, -1;\n"
                    "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
               modes[m], bs[bi], cs[ci]);
            nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);
            nir_intrinsic_instr *sh =
               s ? find_intr(s, nir_intrinsic_shuffle, 0) : NULL;

            for (lane = 0; sh && lane < 32; lane++) {
               struct ev e = { .lane = lane };
               int64_t b = bs[bi], j;
               uint32_t c = cs[ci], seg = (c >> 8) & 31, clamp = c & 31;
               uint32_t maxl = (lane & seg) | (clamp & ~seg & 31);
               uint32_t minl = lane & seg;
               bool ok;
               uint32_t want;
               uint64_t got = ev_def(&e, sh->src[1].ssa);

               switch (m) {
               case 0:
                  j = (int64_t)lane - b;
                  ok = j >= (int64_t)minl;
                  break;
               case 1:
                  j = (int64_t)lane + b;
                  ok = j <= (int64_t)maxl;
                  break;
               case 2:
                  j = lane ^ b;
                  ok = j <= (int64_t)maxl;
                  break;
               default:
                  j = ((uint32_t)b & ~seg) | minl;
                  ok = j <= (int64_t)maxl;
                  break;
               }
               want = ok ? (uint32_t)j : lane;
               n++;
               if (e.bad || (uint32_t)got != want) {
                  if (bad++ < 5)
                     printf("# shfl.%s b=%u c=%#x lane=%u: got %u want %u\n",
                            modes[m], bs[bi], cs[ci], lane, (uint32_t)got, want);
               }
            }
            if (!sh)
               bad++;
            ralloc_free(ctx);
         }
      }
   }
   check(bad == 0, "shfl source lanes follow the ISA in every mode", "%u of %u "
         "cases are wrong", bad, n);

}

/* The forms of the shuffle the builder refuses. */
static void
test_shfl_refusals(void)
{
   refused("shfl without a mode is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.sync.b32 %r2, %r1, 1, 31, -1;\n\tret;\n}\n", "k",
           "needs .sync and a mode");
   refused("shfl without .b32 is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.sync.down %r2, %r1, 1, 31, -1;\n\tret;\n}\n", "k",
           "needs .sync and a mode");
   refused("shfl with two modes is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.sync.up.down.b32 %r2, %r1, 1, 31, -1;\n\tret;\n}\n", "k",
           "the modifier down of the instruction shfl is not supported");
   refused("shfl without .sync is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.down.b32 %r2, %r1, 1, 31, -1;\n\tret;\n}\n", "k",
           "needs .sync and a mode");
   refused("shfl with an unknown modifier is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.sync.down.f32 %r2, %r1, 1, 31, -1;\n\tret;\n}\n", "k",
           "the modifier f32 of the instruction shfl is not supported");
   refused("shfl with too few operands is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.sync.down.b32 %r2, %r1, 1, 31;\n\tret;\n}\n", "k",
           "takes 5 operands, not 4");
   refused("shfl into something that is not a register is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.sync.down.b32 1, %r1, 1, 31, -1;\n\tret;\n}\n", "k",
           "is not a register");
   refused("shfl of a register that is not declared is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
           "\tshfl.sync.down.b32 %r2, %r9, 1, 31, -1;\n\tret;\n}\n", "k",
           "the register %r9 is not declared");
}

void
run_sync(void)
{
   test_barriers();
   test_fences();
   test_atomics();
   test_atomic_refusals();
   test_shfl();
   test_shfl_refusals();
}
