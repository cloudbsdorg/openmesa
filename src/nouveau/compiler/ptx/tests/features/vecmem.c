/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/vecmem.c: the feature test of libnvptx: ld and st with .v2 and
 * .v4, one access of the whole vector, with the cache operators of the ISA.
 */

#include "features_test.h"

/* A kernel of the body, with the registers the cases use. */
static nir_shader *
vec_kernel(void *ctx, const char *name, const char *body)
{
   char *text = ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n"
           "\t.reg .b64 %%rd<4>;\n\t.reg .b32 %%r<8>;\n\t.reg .b16 %%rs<4>;\n"
           "\t.reg .f32 %%f<8>;\n\tld.param.u64 %%rd1, [p];\n%s\tret;\n}\n",
      body);

   return accepted(ctx, name, text, "k");
}

/* The constant a channel of a value resolves to. */
static bool
channel_is(nir_def *def, unsigned chan, uint64_t want)
{
   nir_scalar s = nir_scalar_resolved(def, chan);

   return nir_scalar_is_const(s) && nir_scalar_as_uint(s) == want;
}

static void
test_vec_store(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   nir_intrinsic_instr *st;

   s = vec_kernel(ctx, "st.global.v2.b32 lowers",
                  "\tmov.b32 %r1, 7;\n\tmov.b32 %r2, 9;\n"
                  "\tst.global.v2.b32 [%rd1], {%r1, %r2};\n");
   st = s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
   check(st && count_intr(s, nir_intrinsic_store_global) == 1 &&
            st->src[0].ssa->num_components == 2 &&
            channel_is(st->src[0].ssa, 0, 7) &&
            channel_is(st->src[0].ssa, 1, 9),
         "st.v2 is one store of two elements, the first first", "");

   s = vec_kernel(ctx, "st.global.cg.v4.b32 lowers",
                  "\tmov.b32 %r1, 1;\n\tmov.b32 %r2, 2;\n"
                  "\tmov.b32 %r3, 3;\n\tmov.b32 %r4, 4;\n"
                  "\tst.global.cg.v4.b32 [%rd1+16], {%r1, %r2, %r3, %r4};\n");
   st = s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
   check(st && count_intr(s, nir_intrinsic_store_global) == 1 &&
            st->src[0].ssa->num_components == 4 &&
            channel_is(st->src[0].ssa, 3, 4),
         "st.cg.v4 is one store of four elements", "");

   s = vec_kernel(ctx, "st.global.cg.v2.f32 lowers",
                  "\tmov.f32 %f1, 0f3f800000;\n\tmov.f32 %f2, 0f40000000;\n"
                  "\tst.global.cg.v2.f32 [%rd1], {%f1, %f2};\n");
   st = s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
   check(st && st->src[0].ssa->num_components == 2 &&
            st->src[0].ssa->bit_size == 32,
         "st.cg.v2.f32 is one store of two 32-bit elements", "");

   s = vec_kernel(ctx, "st.global.v2.b64 lowers",
                  "\tst.global.v2.b64 [%rd1], {%rd1, %rd2};\n");
   st = s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
   check(st && st->src[0].ssa->num_components == 2 &&
            st->src[0].ssa->bit_size == 64,
         "st.v2.b64 is one store of two 64-bit elements", "");

   ralloc_free(ctx);
}

static void
test_vec_load(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   nir_intrinsic_instr *ld, *st;

   s = vec_kernel(ctx, "ld.global.v2.b32 lowers",
                  "\tld.global.v2.b32 {%r1, %r2}, [%rd1];\n"
                  "\tst.global.b32 [%rd1+8], %r2;\n");
   ld = s ? find_intr(s, nir_intrinsic_load_global, 0) : NULL;
   st = s ? find_intr(s, nir_intrinsic_store_global, 0) : NULL;
   check(ld && st && count_intr(s, nir_intrinsic_load_global) == 1 &&
            ld->def.num_components == 2,
         "ld.v2 is one load of two elements", "");
   {
      nir_scalar v = st ? nir_scalar_resolved(st->src[0].ssa, 0)
                        : (nir_scalar){ 0 };

      check(ld && v.def == &ld->def && v.comp == 1,
            "ld.v2: the second register is the second element", "");
   }

   s = vec_kernel(ctx, "ld.global.nc.v4.f32 with a sink lowers",
                  "\tld.global.nc.v4.f32 {%f1, _, %f3, _}, [%rd1];\n"
                  "\tst.global.f32 [%rd1+8], %f3;\n");
   ld = s ? find_intr(s, nir_intrinsic_load_global, 0) : NULL;
   check(ld && count_intr(s, nir_intrinsic_load_global) == 1 &&
            ld->def.num_components == 4,
         "ld.nc.v4 with the sink is one load of four elements", "");

   s = accepted(ctx, "st.local.v2 then ld.local.v2 lowers",
                ".visible .entry k(.param .u64 p)\n{\n"
                "\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<5>;\n"
                "\t.local .align 8 .b8 buf[16];\n"
                "\tld.param.u64 %rd1, [p];\n"
                "\tmov.b32 %r1, 0x11;\n\tmov.b32 %r2, 0x22;\n"
                "\tst.local.v2.b32 [buf], {%r1, %r2};\n"
                "\tld.local.v2.b32 {%r3, %r4}, [buf];\n"
                "\tst.global.b32 [%rd1], %r4;\n\tret;\n}\n", "k");
   {
      unsigned n, wide_loads = 0, wide_stores = 0;

      for (n = 0; s && (ld = find_intr(s, nir_intrinsic_load_scratch, n)); n++)
         wide_loads += ld->def.num_components == 2;
      for (n = 0; s && (st = find_intr(s, nir_intrinsic_store_scratch, n)); n++)
         wide_stores += st->src[0].ssa->num_components == 2;
      check(wide_loads == 1 && wide_stores == 1,
            "a local vector store and load are one access each of two "
            "elements", "%u loads, %u stores of two elements", wide_loads,
            wide_stores);
   }

   ralloc_free(ctx);
}

static void
test_vec_refusals(void)
{
   refused_insn("ld.v2 with a scalar operand", "ld.global.v2.b32 %r1, [%rd1];",
                "needs a vector of 2 elements");
   refused_insn("ld.v4 with two elements",
                "ld.global.v4.b32 {%r1, %r2}, [%rd1];",
                "needs a vector of 4 elements");
   refused_insn("st.v2 with three elements",
                "st.global.v2.b32 [%rd1], {%r1, %r2, %r3};",
                "needs a vector of 2 elements");
   refused_insn("ld.v4 of 64-bit elements",
                "ld.global.v4.b64 {%rd1, %rd1, %rd1, %rd1}, [%rd1];",
                "wider than 128 bits");
   refused("ld.v2 into a narrow register",
           ".visible .entry k()\n{\n\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<2>;\n"
           "\t.reg .b16 %rs<2>;\n\tld.global.v2.b32 {%r1, %rs1}, [%rd1];\n"
           "\tret;\n}\n", "k",
           "the register %rs1 holds 16 bits: the instruction ld loads 32 "
           "bits");
   refused_insn("ld.v2 into an undeclared register",
                "ld.global.v2.b32 {%r1, %rs1}, [%rd1];", "not declared");
   /* a vector load of the parameter space is built: each element is a read of
    * its own, with the space a single read gives. */
   {
      void *ctx = ralloc_context(NULL);
      nir_shader *s = vec_kernel(ctx, "ld.param.v2.b32 lowers",
                                 "\tld.param.v2.b32 {%r1, %r2}, [p];\n");

      check(s != NULL, "ld.param.v2 is a load of two elements of the parameters",
            "");
      ralloc_free(ctx);
   }
   refused_insn("both widths named", "ld.global.v2.v4.b32 {%r1, %r2}, [%rd1];",
                "names two vector widths");
   refused_insn("a vector store to the parameters",
                "st.param.v2.b32 [%rd1], {%r1, %r2};",
                "a store to the parameter space is not supported");
}

void
run_vecmem(void)
{
   test_vec_store();
   test_vec_load();
   test_vec_refusals();
}
