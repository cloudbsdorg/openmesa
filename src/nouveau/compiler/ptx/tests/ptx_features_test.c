/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_features_test: the barriers, fences, atomics, shuffles, shifts, calls,
 * dynamic shared memory, parameter layout and div.rn.f32 of the NIR builder
 * of libnvptx (CloudBSD fork, Track #2426).
 *
 * A plain C program, one line per check, exit status 1 when anything failed.
 * The numeric checks run the NIR the builder makes: an evaluator walks the
 * straight-line NIR of a value and computes it with the constant folder of
 * NIR, the code NIR itself uses to fold constants.
 */

#include "ptx.h"
#include "ptx_nir.h"
#include "ptx_test_util.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "nir.h"
#include "nir_builder.h"
#include "nir_constant_expressions.h"
#include "util/macros.h"
#include "util/ralloc.h"

static const char test_header[] =
   ".version 9.0\n"
   ".target sm_120\n"
   ".address_size 64\n";

/* The lowered NIR of the kernel of a module of text; NULL when refused. */
static nir_shader *
lower_full(void *ctx, const char *body, const char *entry,
           struct ptx_nir_out *out, struct ptx_diag *diag)
{
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct ptx_module *m;

   memset(diag, 0, sizeof(*diag));
   m = ptx_parse(ctx, text, strlen(text), diag);
   if (!m)
      return NULL;

   return ptx_to_nak_nir(ctx, m, entry, NULL, out, diag);
}

/* The module of the text is refused, by the parser, the build or the lowering. */
static void
refused(const char *name, const char *body, const char *entry, const char *msg)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, body, entry, NULL, &diag);

   check(s == NULL && strstr(diag.msg, msg) != NULL, name,
         "expected '%s', got '%s'", msg, s ? "a shader" : diag.msg);
   ralloc_free(ctx);
}

static nir_shader *
accepted(void *ctx, const char *name, const char *body, const char *entry)
{
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, body, entry, NULL, &diag);

   check(s != NULL, name, "%s at line %u", diag.msg, diag.line);
   return s;
}

static nir_intrinsic_instr *
find_intr(nir_shader *shader, nir_intrinsic_op op, unsigned nth)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op && nth-- == 0)
               return nir_instr_as_intrinsic(instr);
         }
      }
   }
   return NULL;
}

static unsigned
count_intr(nir_shader *shader, nir_intrinsic_op op)
{
   unsigned n = 0;

   while (find_intr(shader, op, n))
      n++;
   return n;
}

static unsigned
count_functions(nir_shader *shader)
{
   unsigned n = 0;

   nir_foreach_function(f, shader)
      n++;
   return n;
}

/* ---- the evaluator ------------------------------------------------------ */

struct ev {
   uint32_t in[8]; /* the words of constant buffer 0 the NIR reads */
   unsigned lane;
   bool bad;
   /* The values computed so far: the NIR is a graph, not a tree. */
   const nir_def *key[1024];
   uint64_t val[1024];
   unsigned n;
};

static uint64_t
cv_get(nir_const_value v, unsigned bits)
{
   switch (bits) {
   case 1:
      return v.b;
   case 8:
      return v.u8;
   case 16:
      return v.u16;
   case 32:
      return v.u32;
   default:
      return v.u64;
   }
}

static nir_const_value
cv_make(uint64_t x, unsigned bits)
{
   nir_const_value v;

   memset(&v, 0, sizeof(v));
   switch (bits) {
   case 1:
      v.b = x & 1;
      break;
   case 8:
      v.u8 = x;
      break;
   case 16:
      v.u16 = x;
      break;
   case 32:
      v.u32 = x;
      break;
   default:
      v.u64 = x;
   }
   return v;
}

static uint64_t ev_def_uncached(struct ev *e, nir_def *d);

static uint64_t
ev_def(struct ev *e, nir_def *d)
{
   unsigned i;
   uint64_t v;

   for (i = 0; i < e->n; i++) {
      if (e->key[i] == d)
         return e->val[i];
   }
   v = ev_def_uncached(e, d);
   if (e->n < ARRAY_SIZE(e->key)) {
      e->key[e->n] = d;
      e->val[e->n++] = v;
   } else {
      e->bad = true;
   }
   return v;
}

static uint64_t
ev_def_uncached(struct ev *e, nir_def *d)
{
   nir_instr *instr = nir_def_instr(d);

   if (d->num_components != 1) {
      e->bad = true;
      return 0;
   }

   switch (instr->type) {
   case nir_instr_type_load_const:
      return cv_get(nir_instr_as_load_const(instr)->value[0], d->bit_size);

   case nir_instr_type_intrinsic: {
      nir_intrinsic_instr *i = nir_instr_as_intrinsic(instr);

      if (i->intrinsic == nir_intrinsic_load_subgroup_invocation)
         return e->lane;
      if (i->intrinsic == nir_intrinsic_ldc_nv &&
          nir_src_is_const(i->src[1]) &&
          nir_src_as_uint(i->src[1]) / 4 < ARRAY_SIZE(e->in))
         return e->in[nir_src_as_uint(i->src[1]) / 4];
      e->bad = true;
      return 0;
   }

   case nir_instr_type_alu: {
      nir_alu_instr *alu = nir_instr_as_alu(instr);
      nir_const_value src[NIR_ALU_MAX_INPUTS][NIR_MAX_VEC_COMPONENTS];
      nir_const_value *srcs[NIR_ALU_MAX_INPUTS], dest[NIR_MAX_VEC_COMPONENTS];
      unsigned bit_size = 0, i;

      memset(src, 0, sizeof(src));
      memset(dest, 0, sizeof(dest));
      if (!nir_alu_type_get_type_size(nir_op_infos[alu->op].output_type))
         bit_size = alu->def.bit_size;
      for (i = 0; i < nir_op_infos[alu->op].num_inputs; i++) {
         nir_def *s = alu->src[i].src.ssa;

         if (bit_size == 0 &&
             !nir_alu_type_get_type_size(nir_op_infos[alu->op].input_types[i]))
            bit_size = s->bit_size;
         src[i][0] = cv_make(ev_def(e, s), s->bit_size);
         srcs[i] = src[i];
      }
      if (e->bad)
         return 0;
      nir_eval_const_opcode(alu->op, dest, NULL, 1, bit_size, srcs, 0);
      return cv_get(dest[0], d->bit_size);
   }

   default:
      e->bad = true;
      return 0;
   }
}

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
   refused("bar.warp.sync is refused",
           ".visible .entry k()\n{\n\tbar.warp.sync -1;\n\tret;\n}\n", "k",
           "bar.warp.sync is not supported");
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
   };
   static const struct {
      const char *insn, *msg;
   } bad[] = {
      { "membar.sys;", "NIR has no system scope" },
      { "fence.sc.sys;", "NIR has no system scope" },
      { "fence.acq_rel.sys;", "NIR has no system scope" },
      { "membar.cluster;", "the modifier cluster" },
      { "fence.sc.cluster;", "the modifier cluster" },
      { "membar;", "needs  a scope" },
      { "fence.sc;", "needs a semantic" },
      { "fence.cta;", "needs a semantic" },
      { "fence.proxy.alias;", "the modifier proxy" },
      { "membar.cta %r1;", "takes no operand" },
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
      { "atom.relaxed.gpu.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 0 },
      { "atom.acquire.gpu.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 1 },
      { "atom.release.cta.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 1 },
      { "atom.acq_rel.gpu.global.add.u32 %r1, [%rd1], %r2;",
        nir_intrinsic_global_atomic, nir_atomic_op_iadd, 2 },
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
      "atom.global.inc.u32 %r1, [%rd1], %r2;" "\t" "is not supported yet",
      "atom.global.dec.u32 %r1, [%rd1], %r2;" "\t" "is not supported yet",
      "atom.global.min.f32 %r1, [%rd1], %r2;" "\t" "not supported on floats",
      "atom.local.add.u32 %r1, [%rd1], %r2;" "\t" "needs .global or .shared",
      "atom.add.u32 %r1, [%rd1], %r2;" "\t" "needs .global or .shared",
      "atom.global.add.u16 %r1, [%rd1], %r2;" "\t" "works on 32 and 64 bits",
      "atom.global.add %r1, [%rd1], %r2;" "\t" "needs an operation and a type",
      "atom.global.u32 %r1, [%rd1], %r2;" "\t" "needs an operation and a type",
      "atom.acquire.sys.global.add.u32 %r1, [%rd1], %r2;" "\t" "with an acquire or a release is not supported",
      "atom.release.sys.global.add.u32 %r1, [%rd1], %r2;" "\t" "with an acquire or a release is not supported",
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

static uint32_t
f2u(float f)
{
   uint32_t u;

   memcpy(&u, &f, 4);
   return u;
}

static float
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
           "does not name the type of its operands");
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

/* ---- calls -------------------------------------------------------------- */

static const char call_funcs[] =
   ".func (.param .b32 func_retval0) addtwo(.param .b32 a, .param .b32 b)\n"
   "{\n\t.reg .b32 %r<5>;\n\tld.param.b32 %r1, [a];\n"
   "\tld.param.b32 %r2, [b];\n\tadd.s32 %r3, %r1, %r2;\n"
   "\tst.param.b32 [func_retval0+0], %r3;\n\tret;\n}\n"
   ".func (.param .b32 func_retval0) pick(.param .b32 a)\n"
   "{\n\t.reg .b32 %r<5>;\n\t.reg .pred %p<2>;\n"
   "\tld.param.b32 %r1, [a];\n\tsetp.eq.s32 %p1, %r1, 0;\n"
   "\t@%p1 bra $Lzero;\n"
   "\t{\n\t.param .b32 param0;\n\t.param .b32 param1;\n"
   "\t.param .b32 retval0;\n\tst.param.b32 [param0+0], %r1;\n"
   "\tst.param.b32 [param1+0], %r1;\n"
   "\tcall.uni (retval0), addtwo, (param0, param1);\n"
   "\tld.param.b32 %r2, [retval0+0];\n\t}\n"
   "\tst.param.b32 [func_retval0+0], %r2;\n\tret;\n"
   "$Lzero:\n\tmov.b32 %r2, 7;\n\tst.param.b32 [func_retval0+0], %r2;\n"
   "\tret;\n}\n";

static const char call_site[] =
   "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n"
   "\tst.param.b32 [param0+0], %r1;\n"
   "\tcall.uni (retval0), pick, (param0);\n"
   "\tld.param.b32 %r2, [retval0+0];\n\t}\n";

static void
test_calls(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *body;
   nir_shader *s;

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\tld.param.u64 %%rd1, [p];\n"
           "\tmov.u32 %%r1, %%tid.x;\n%s\tst.global.u32 [%%rd1], %%r2;\n"
           "\tret;\n}\n", call_funcs, call_site);
   s = accepted(ctx, "a call of a function that calls another lowers", body,
                "k");
   if (s) {
      check(count_functions(s) == 1, "a call is inlined: one function is left",
            "%u functions", count_functions(s));
      check(count_intr(s, nir_intrinsic_store_scratch) >= 6 &&
               count_intr(s, nir_intrinsic_load_scratch) >= 5,
            "the arguments and the return values pass through memory of the "
            "caller", "%u stores, %u loads",
            count_intr(s, nir_intrinsic_store_scratch),
            count_intr(s, nir_intrinsic_load_scratch));
      /* k: param0 and retval0; pick: param0, param1, retval0 (4 bytes each). */
      check(s->scratch_size == 20, "each .param object of a call has its room",
            "scratch_size %u", s->scratch_size);
   }

   /* The module built whole builds the functions on their own too. */
   {
      char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
      struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
      nir_shader *whole = m ? ptx_to_nir(ctx, m, &diag) : NULL;

      check(whole && count_functions(whole) == 3,
            "the module built whole has its functions and its kernel",
            "%s", diag.msg);
   }

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n"
           "\tsetp.lt.u32 %%p1, %%r1, 3;\n\t@%%p1 bra $Lskip;\n%s%s"
           "$Lskip:\n\tst.global.u32 [%%rd1], %%r2;\n\tret;\n}\n",
      call_funcs, call_site, call_site);
   s = accepted(ctx, "two calls, one behind a branch, lower", body, "k");
   check(s && s->scratch_size == 28, "two call sites have a room each, the "
         "function one", "scratch_size %u", s ? s->scratch_size : 0);

   body = ralloc_asprintf(
      ctx, "%s.visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n"
           "\tsetp.lt.u32 %%p1, %%r1, 3;\n\t@%%p1 bra $Lskip;\n%s"
           "$Lskip:\n\tst.global.u32 [%%rd1], %%r2;\n\tret;\n}\n",
      call_funcs, call_site);
   s = accepted(ctx, "a call behind a branch lowers", body, "k");
   check(s && count_functions(s) == 1, "the branch around the inlined call "
         "is structured", "");

   /* A guarded call, and a function with an array parameter. */
   body = ralloc_asprintf(
      ctx, ".func (.param .b32 rv) sum2(.param .align 4 .b8 v[8])\n"
           "{\n\t.reg .b32 %%r<5>;\n\tld.param.b32 %%r1, [v+0];\n"
           "\tld.param.b32 %%r2, [v+4];\n\tadd.s32 %%r3, %%r1, %%r2;\n"
           "\tst.param.b32 [rv+0], %%r3;\n\tret;\n}\n"
           ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n"
           "\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<2>;\n"
           "\tld.param.u64 %%rd1, [p];\n\tmov.u32 %%r1, %%tid.x;\n"
           "\tmov.b32 %%r2, 0;\n\tsetp.lt.u32 %%p1, %%r1, 3;\n"
           "\t{\n\t.param .align 4 .b8 param0[8];\n\t.param .b32 retval0;\n"
           "\tst.param.b32 [param0+0], %%r1;\n\tst.param.b32 [param0+4], %%r1;\n"
           "\t@%%p1 call.uni (retval0), sum2, (param0);\n"
           "\tld.param.b32 %%r2, [retval0+0];\n\t}\n"
           "\tst.global.u32 [%%rd1], %%r2;\n\tret;\n}\n");
   s = accepted(ctx, "a guarded call with an array argument lowers", body, "k");
   check(s && s->scratch_size == 12, "an array argument takes its bytes",
         "scratch_size %u", s ? s->scratch_size : 0);

   ralloc_free(ctx);
}


/* The shared and local objects of a called function sit beside the kernel's. */
static void
test_call_spaces(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *body;
   nir_shader *s;

   /* The shared and local objects of a function sit beside the kernel's. */
   body = ralloc_asprintf(
      ctx, ".func f()\n{\n\t.shared .align 4 .b8 fs[12];\n"
           "\t.local .align 4 .b8 fl[12];\n\tret;\n}\n"
           ".visible .entry k()\n{\n\t.shared .align 4 .b8 ks[8];\n"
           "\t.local .align 4 .b8 kl[8];\n\tcall.uni f, ();\n\tret;\n}\n");
   {
      struct ptx_nir_out out;

      s = lower_full(ctx, ralloc_asprintf(ctx, "%s", body), "k", &out, &diag);
      check(s && s->info.shared_size == 20 && s->scratch_size == 20,
            "a called function's shared and local objects do not overlap the "
            "kernel's", "shared %u scratch %u", s ? s->info.shared_size : 0,
            s ? s->scratch_size : 0);
   }

   /* A function that no kernel calls takes no room. */
   body = ralloc_asprintf(
      ctx, ".func f()\n{\n\t.shared .align 4 .b8 fs[12];\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tret;\n}\n");
   s = accepted(ctx, "an unused function lowers beside a kernel", body, "k");
   check(s && s->info.shared_size == 0, "an unused function takes no shared "
         "room", "shared %u", s ? s->info.shared_size : 1);
   ralloc_free(ctx);
}

static void
test_call_errors(void)
{
   refused("recursion is refused",
           ".func f()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n", "k",
           "recursion is not supported: f calls f");
   refused("mutual recursion is refused",
           ".func f()\n{\n\tcall.uni g, ();\n\tret;\n}\n"
           ".func g()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n", "k",
           "recursion is not supported");
   {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      char *text = ralloc_asprintf(ctx, "%s%s", test_header,
         ".func f()\n{\n\tcall.uni f, ();\n\tret;\n}\n"
         ".visible .entry k()\n{\n\tret;\n}\n");
      struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
      nir_shader *whole = m ? ptx_to_nir(ctx, m, &diag) : NULL;

      check(m && !whole && strstr(diag.msg, "recursion is not supported"),
            "recursion in a module built whole is refused", "%s", diag.msg);
      ralloc_free(ctx);
   }
   refused("a call of a function that is not defined is refused",
           ".visible .entry k()\n{\n\tcall.uni nothing, ();\n\tret;\n}\n", "k",
           "the function nothing is not defined in the module");
   refused("a call of a prototype is refused",
           ".extern .func ext();\n"
           ".visible .entry k()\n{\n\tcall.uni ext, ();\n\tret;\n}\n", "k",
           "the function ext has no body in the module");
   refused("a call of a kernel is refused",
           ".visible .entry a()\n{\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni a, ();\n\tret;\n}\n", "k",
           "a is a kernel: a kernel cannot be called");
   refused("a call through a register is refused",
           ".visible .entry k()\n{\n\t.reg .b64 %rd<2>;\n"
           "\tcall.uni %rd1, ();\n\tret;\n}\n", "k",
           "a call through the register %rd1 is not supported");
   refused("a call with a prototype is refused",
           ".func f()\n{\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, (), proto;\n\tret;\n}\n", "k",
           "has an operand after its arguments");
   refused("a call without a function is refused",
           ".visible .entry k()\n{\n\tcall.uni;\n\tret;\n}\n", "k",
           "does not name a function");
   refused("a call that names a constant is refused",
           ".visible .entry k()\n{\n\tcall.uni 5;\n\tret;\n}\n", "k",
           "does not name a function");
   refused("a call with a return list only is refused",
           ".visible .entry k()\n{\n\tcall.uni (r);\n\tret;\n}\n", "k",
           "does not name a function");

}

static void
test_call_arg_errors(void)
{
   static const char k0[] = ".visible .entry k()\n{\n\t";
   char *t;

   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t{\n\t.param .b32 p0;\n"
      "\t.param .b32 p1;\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (p0);\n\t}\n\tret;\n}\n");
   refused("too few arguments are refused", t, "k",
           "gives 1 argument and the function takes 2");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 p0;\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (p0, p0, p0);\n\t}\n\tret;\n}\n");
   refused("too many arguments are refused", t, "k",
           "gives 3 arguments and the function takes 2");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 p0;\n"
      "\tcall.uni addtwo, (p0, p0);\n\t}\n\tret;\n}\n");
   refused("a missing return value is refused", t, "k",
           "gives 0 return values and the function takes 1");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 p0;\n\t.param .b32 rv;\n"
      "\t.param .b32 rv2;\n\tcall.uni (rv, rv2), addtwo, (p0, p0);\n\t}\n"
      "\tret;\n}\n");
   refused("too many return values are refused", t, "k",
           "gives 2 return values and the function takes 1");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b64 p0;\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (p0, p0);\n\t}\n\tret;\n}\n");
   refused("an argument of the wrong size is refused", t, "k",
           "takes 8 bytes and a of the function takes 4");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (%r1, %r1);\n\t}\n\tret;\n}\n");
   refused("a register argument is refused", t, "k",
           "is not a .param object");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (5, 6);\n\t}\n\tret;\n}\n");
   refused("a constant argument is refused", t, "k", "is not a .param object");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k()\n{\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (nope, nope);\n\t}\n\tret;\n}\n");
   refused("an argument that is not declared is refused", t, "k",
           "is not a .param object of the caller");
   ralloc_free(t);
   t = ralloc_asprintf(NULL, "%s%s", call_funcs,
      ".visible .entry k(.param .u32 kp)\n{\n\t{\n\t.param .b32 rv;\n"
      "\tcall.uni (rv), addtwo, (kp, kp);\n\t}\n\tret;\n}\n");
   refused("a kernel parameter as an argument is refused", t, "k",
           "is not a .param object of the caller");
   ralloc_free(t);

   {
      /* More arguments than the parser takes: the parser refuses the list. */
      char big[2048] = "";
      unsigned i;

      strcat(big, k0);
      strcat(big, "call.uni f, (");
      for (i = 0; i < 65; i++)
         strcat(big, i ? ", p" : "p");
      strcat(big, ");\n\tret;\n}\n");
      refused("a call of 65 arguments is refused", big, "k",
              "too many arguments in a call");
   }
   refused("a list outside a call is refused",
           ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
           "\tmov.u32 %r1, (%r1);\n\tret;\n}\n", "k", "unexpected operand '('");
   refused("a list inside a list is refused",
           ".func f()\n{\n\tret;\n}\n"
           ".visible .entry k()\n{\n\tcall.uni f, ((p));\n\tret;\n}\n", "k",
           "a list element may not be a list");
}

/* ---- dynamic shared memory ---------------------------------------------- */

static void
test_dynamic_shared(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_nir_out out;
   struct ptx_diag diag;
   nir_shader *s;
   nir_intrinsic_instr *st;
   struct ev e = { 0 };

   memset(&out, 0xff, sizeof(out));
   s = lower_full(ctx,
      ".extern .shared .align 16 .b8 smem[];\n"
      ".visible .entry k()\n{\n\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<3>;\n"
      "\t.shared .align 4 .b8 st[20];\n\tmov.u32 %r1, %tid.x;\n"
      "\tmov.u64 %rd2, smem;\n\tst.shared.u32 [%rd2+4], %r1;\n"
      "\tret;\n}\n", "k", &out, &diag);
   check(s != NULL, "a kernel with dynamic shared memory lowers", "%s",
         diag.msg);
   if (s) {
      check(s->info.shared_size == 32, "the static shared memory is padded to "
            "the alignment of the dynamic array", "%u", s->info.shared_size);
      check(out.dynamic_shared && out.dynamic_shared_offset == 32 &&
               out.dynamic_shared_align == 16,
            "the build tells the offset and the alignment of the array",
            "%d %u %u", out.dynamic_shared, out.dynamic_shared_offset,
            out.dynamic_shared_align);
      st = find_intr(s, nir_intrinsic_store_shared, 0);
      check(st && ev_def(&e, st->src[1].ssa) == 36 && !e.bad,
            "the array starts at the end of the static shared memory", "");
   }

   memset(&out, 0xff, sizeof(out));
   s = lower_full(ctx,
      ".visible .entry k()\n{\n\t.shared .align 4 .b8 st[20];\n\tret;\n}\n",
      "k", &out, &diag);
   check(s && !out.dynamic_shared && out.dynamic_shared_offset == 20 &&
            out.dynamic_shared_align == 1,
         "a kernel without dynamic shared memory says so", "%d %u %u",
         out.dynamic_shared, out.dynamic_shared_offset,
         out.dynamic_shared_align);

   s = lower_full(ctx,
      ".extern .shared .align 4 .b8 a[];\n.extern .shared .align 16 .b8 b[];\n"
      ".visible .entry k()\n{\n\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<3>;\n"
      "\t.shared .align 4 .b8 st[4];\n\tmov.u32 %r1, 1;\n"
      "\tmov.u64 %rd1, a;\n\tst.shared.u32 [%rd1], %r1;\n"
      "\tmov.u64 %rd2, b;\n\tst.shared.u32 [%rd2], %r1;\n\tret;\n}\n", "k",
      &out, &diag);
   if (s) {
      nir_intrinsic_instr *s0 = find_intr(s, nir_intrinsic_store_shared, 0);
      nir_intrinsic_instr *s1 = find_intr(s, nir_intrinsic_store_shared, 1);
      struct ev e0 = { 0 }, e1 = { 0 };

      check(s0 && s1 && ev_def(&e0, s0->src[1].ssa) == 16 &&
               ev_def(&e1, s1->src[1].ssa) == 16,
            "two dynamic arrays start at the same address, aligned for both",
            "");
   } else {
      check(false, "two dynamic arrays lower", "%s", diag.msg);
   }

   s = lower_full(ctx,
      ".extern .shared .align 16 .b8 smem[];\n"
      ".visible .entry a()\n{\n\t.shared .align 4 .b8 s[8];\n\tret;\n}\n"
      ".visible .entry b()\n{\n\tret;\n}\n", "a", &out, &diag);
   check(s && out.dynamic_shared_offset == 16, "kernel a of two has its own "
         "offset", "%u", out.dynamic_shared_offset);
   s = lower_full(ctx,
      ".extern .shared .align 16 .b8 smem[];\n"
      ".visible .entry a()\n{\n\t.shared .align 4 .b8 s[8];\n\tret;\n}\n"
      ".visible .entry b()\n{\n\tret;\n}\n", "b", &out, &diag);
   check(s && out.dynamic_shared_offset == 0 && out.dynamic_shared,
         "kernel b of two has its own offset", "%u", out.dynamic_shared_offset);

   refused("an array without a size that is not extern is refused",
           ".shared .align 4 .b8 smem[];\n.visible .entry k()\n{\n\tret;\n}\n",
           "k", "is the dynamic shared memory, which is declared .extern");
   refused("a dynamic array of a type that is not built is refused",
           ".extern .shared .b128 smem[];\n.visible .entry k()\n{\n\tret;\n}\n",
           "k", "the type of the object smem is not supported yet");
   refused("a local array without a size is refused",
           ".visible .entry k()\n{\n\t.local .b8 x[];\n\tret;\n}\n",
           "k", "the object x has no size: it has no size of its own");
   refused("a dynamic array declared twice is refused",
           ".extern .shared .b8 smem[];\n.extern .shared .b8 smem[];\n"
           ".visible .entry k()\n{\n\tret;\n}\n", "k", "is declared twice");
   ralloc_free(ctx);
}

/* ---- the parameter layout, builder and helper alike ----------------------- */

static void
test_param_layout(void)
{
   static const char body[] =
      ".visible .entry k(.param .u8 a, .param .u64 b, .param .u32 c,\n"
      "                  .param .align 16 .b8 d[24], .param .u16 e,\n"
      "                  .param .f64 f, .param .align 2 .b8 g[3],\n"
      "                  .param .u32 h)\n{\n"
      "\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<3>;\n\t.reg .b16 %h<3>;\n"
      "\t.reg .b8 %c<3>;\n"
      "\tmov.u64 %rd0, 0;\n"
      "\tld.param.u8 %c1, [a];\n\tst.global.u8 [%rd0], %c1;\n"
      "\tld.param.u64 %rd1, [b];\n\tst.global.u64 [%rd0], %rd1;\n"
      "\tld.param.u32 %r1, [c];\n\tst.global.u32 [%rd0], %r1;\n"
      "\tld.param.u32 %r2, [d+8];\n\tst.global.u32 [%rd0], %r2;\n"
      "\tld.param.u16 %h1, [e];\n\tst.global.u16 [%rd0], %h1;\n"
      "\tld.param.u64 %rd2, [f];\n\tst.global.u64 [%rd0], %rd2;\n"
      "\tld.param.u8 %c2, [g+2];\n\tst.global.u8 [%rd0], %c2;\n"
      "\tld.param.u32 %r2, [h];\n\tst.global.u32 [%rd0], %r2;\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
   struct ptx_param_slot slots[8];
   uint64_t total = 0;
   nir_shader *s;
   unsigned i, same = 0;
   static const uint64_t want[] = { 0, 8, 16, 32, 56, 64, 72, 76 };
   static const uint64_t access[] = { 0, 8, 16, 40, 56, 64, 74, 76 };

   check(m != NULL, "the parameter layout module parses", "%s", diag.msg);
   if (!m) {
      ralloc_free(ctx);
      return;
   }
   check(ptx_param_layout(m->funcs[0].params, 8, slots, &total, NULL, 0) &&
            total == 80, "ptx_param_layout totals the parameters", "%llu",
         (unsigned long long)total);
   for (i = 0; i < 8; i++)
      same += slots[i].offset == want[i];
   check(same == 8, "ptx_param_layout puts each parameter at its alignment",
         "%u of 8", same);

   s = ptx_to_nak_nir(ctx, m, "k", NULL, NULL, &diag);
   check(s != NULL, "the layout kernel lowers", "%s", diag.msg);
   same = 0;
   for (i = 0; s && i < 8; i++) {
      nir_intrinsic_instr *ld = find_intr(s, nir_intrinsic_ldc_nv, i);

      struct ev e = { 0 };

      if (ld && ev_def(&e, ld->src[1].ssa) == PTX_CBUF_PARAMS + access[i] &&
          !e.bad)
         same++;
   }
   check(same == 8, "the code of the builder reads each parameter where "
         "ptx_param_layout puts it", "%u of 8", same);
   ralloc_free(ctx);
}

int
main(void)
{
   setvbuf(stdout, NULL, _IOLBF, 0);
   glsl_type_singleton_init_or_ref();

   test_barriers();
   test_fences();
   test_atomics();
   test_atomic_refusals();
   test_shfl();
   test_shfl_refusals();
   test_shifts();
   test_logic();
   test_div();
   test_div_forms();
   test_fma();
   test_fma_fused_numeric();
   test_mad_hi_values();
   test_sat_values();
   test_calls();
   test_call_spaces();
   test_call_errors();
   test_call_arg_errors();
   test_dynamic_shared();
   test_param_layout();

   printf("%u checks passed, %u failed\n", ok_count, bad_count);
   glsl_type_singleton_decref();
   return bad_count == 0 ? 0 : 1;
}
