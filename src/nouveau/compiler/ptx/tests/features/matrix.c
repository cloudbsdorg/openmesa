/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/matrix.c: the feature test of libnvptx: ldmatrix, the warp-level
 * matrix load, against the NIR intrinsic that lowers to NAK's LDSM.
 */

#include "features_test.h"

/*
 * The value of an address built only of constants (a load, a mov, an add or
 * a truncation to 32 bits), or false when a variable is part of it.
 */
static bool
const_address(nir_def *d, uint64_t *value)
{
   nir_instr *instr = nir_def_instr(d);

   if (instr->type == nir_instr_type_load_const) {
      *value = nir_instr_as_load_const(instr)->value[0].u64;
      return true;
   }

   if (instr->type == nir_instr_type_alu) {
      nir_alu_instr *alu = nir_instr_as_alu(instr);
      uint64_t a, b;

      if (alu->op == nir_op_mov && const_address(alu->src[0].src.ssa, &a)) {
         *value = a;
         return true;
      }
      if (alu->op == nir_op_iadd &&
          const_address(alu->src[0].src.ssa, &a) &&
          const_address(alu->src[1].src.ssa, &b)) {
         *value = a + b;
         return true;
      }
      if (alu->op == nir_op_u2u32 && const_address(alu->src[0].src.ssa, &a)) {
         *value = (uint32_t)a;
         return true;
      }
   }

   return false;
}

/* ldmatrix.sync.aligned.m8n8.x{1,2,4}.b16{.trans} d, [a]. */
static void
test_ldmatrix(void)
{
   static const struct {
      const char *form; /* the modifiers after ldmatrix */
      const char *dst;  /* the destination vector */
      unsigned count;
      bool trans;
   } forms[] = {
      { "sync.aligned.m8n8.x1.b16", "{%r1}", 1, false },
      { "sync.aligned.m8n8.x1.trans.b16", "{%r1}", 1, true },
      { "sync.aligned.m8n8.x2.b16", "{%r1, %r2}", 2, false },
      { "sync.aligned.m8n8.x2.trans.b16", "{%r1, %r2}", 2, true },
      { "sync.aligned.m8n8.x4.b16", "{%r1, %r2, %r3, %r4}", 4, false },
      { "sync.aligned.m8n8.x4.trans.b16", "{%r1, %r2, %r3, %r4}", 4, true },
      { "sync.aligned.m8n8.x4.shared.b16", "{%r1, %r2, %r3, %r4}", 4, false },
   };
   unsigned fi, bad = 0, n = 0;

   for (fi = 0; fi < ARRAY_SIZE(forms); fi++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n"
              "\t.reg .b32 %%r<5>;\n"
              "\t.shared .align 16 .b8 smem[64];\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tldmatrix.%s %s, [smem];\n"
              "\tst.global.b32 [%%rd1], %%r1;\n"
              "\tst.global.b32 [%%rd1], %%r4;\n"
              "\tret;\n}\n", forms[fi].form, forms[fi].dst);
      nir_shader *s = accepted(ctx, "ldmatrix lowers", body, "k");
      nir_intrinsic_instr *ld =
         s ? find_intr(s, nir_intrinsic_cmat_load_shared_nv, 0) : NULL;
      enum glsl_matrix_layout want =
         forms[fi].trans ? GLSL_MATRIX_LAYOUT_COLUMN_MAJOR
                         : GLSL_MATRIX_LAYOUT_ROW_MAJOR;

      n++;
      if (!ld || nir_intrinsic_num_matrices(ld) != forms[fi].count ||
          nir_intrinsic_matrix_layout(ld) != want) {
         printf("# ldmatrix %s: ld=%p matrices=%u layout=%u\n", forms[fi].form,
                (void *)ld, ld ? nir_intrinsic_num_matrices(ld) : 0,
                ld ? (unsigned)nir_intrinsic_matrix_layout(ld) : 0);
         bad++;
      }
      ralloc_free(ctx);
   }

   check(bad == 0, "ldmatrix lowers to a shared-matrix load of its count and "
         "layout", "%u of %u cases are wrong", bad, n);

   /* The address, with an offset, is the intrinsic's per-lane address. */
   {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<5>;\n"
              "\t.shared .align 16 .b8 smem[64];\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tldmatrix.sync.aligned.m8n8.x1.b16 {%%r1}, [smem+16];\n"
              "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n");
      nir_shader *s = accepted(ctx, "ldmatrix of an address with an offset",
                               body, "k");
      nir_intrinsic_instr *ld =
         s ? find_intr(s, nir_intrinsic_cmat_load_shared_nv, 0) : NULL;
      uint64_t offset = 0;

      check(ld && const_address(ld->src[0].ssa, &offset) &&
            (uint32_t)offset == 16,
            "the offset of the address reaches the shared-matrix load",
            "%s", ld ? "the address is not the offset 16" : "no load was built");
      ralloc_free(ctx);
   }
}

/* The forms the builder refuses, and why. */
static void
test_ldmatrix_refusals(void)
{
   static const char *const bad[] = {
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.aligned.m8n8.x4.b16 {%r1, %r2, %r3}, [smem];\n"
      "\tret;\n}\n|and the destination has 3",
      ".visible .entry k()\n{\n\t.reg .pred %p<2>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.aligned.m8n8.x1.b16 {%p1}, [smem];\n"
      "\tret;\n}\n|needs 32-bit integer registers",
      ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
      "\t.reg .b32 %r<2>;\n\tld.param.u64 %rd1, [p];\n"
      "\tldmatrix.sync.aligned.m8n8.x1.b16 {%r1}, [%rd1];\n"
      "\tret;\n}\n|use a .shared address",
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.aligned.m16n16.x1.b16 {%r1}, [smem];\n"
      "\tret;\n}\n|takes .m8n8 with .b16",
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.m8n8.x1.b16 {%r1}, [smem];\n"
      "\tret;\n}\n|missing .aligned",
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.aligned.m8n8.x1.x4.b16 {%r1, %r2, %r3, %r4}, [smem];\n"
      "\tret;\n}\n|names the number of matrices twice",
      ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.aligned.m8n8.x1.b16 %r1, [smem];\n"
      "\tret;\n}\n|is not a vector",
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.aligned.m8n8.x2.b16 {%r1, 5}, [smem];\n"
      "\tret;\n}\n|is not a register (the elements count from 1)",
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
      "\t.shared .align 16 .b8 smem[64];\n"
      "\tldmatrix.sync.aligned.m8n8.x1.b16 {%r1}, %r2;\n"
      "\tret;\n}\n|write the source as [address]",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      const char *sep = strchr(bad[i], '|');
      char *body = ralloc_strndup(NULL, bad[i], sep - bad[i]);
      char name[96];

      snprintf(name, sizeof(name), "ldmatrix refusal %u", i);
      refused(name, body, "k", sep + 1);
      ralloc_free(body);
   }
}


/* mma.sync.aligned.{shape}.row.col.{dtype}.{atype}.{btype}.{ctype} d, a, b, c. */
static void
test_mma(void)
{
   static const struct {
      const char *form; /* the modifiers after mma */
      const char *d;    /* the destination vector */
      const char *a;
      const char *b;
      const char *c;
      uint32_t flags;   /* the packed flags of the intrinsic */
      unsigned bits;    /* the bit size of the result */
   } forms[] = {
      { "sync.aligned.m16n8k16.row.col.f32.f16.f16.f32",
        "{%r1, %r2, %r3, %r4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%r1, %r2, %r3, %r4}",
        4u | (GLSL_TYPE_FLOAT16 << 3) | (GLSL_TYPE_FLOAT16 << 8), 32 },
      { "sync.aligned.m16n8k16.row.col.f16.f16.f16.f16",
        "{%r1, %r2}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%r1, %r2}",
        4u | (GLSL_TYPE_FLOAT16 << 3) | (GLSL_TYPE_FLOAT16 << 8), 16 },
      { "sync.aligned.m16n8k32.row.col.s32.s8.s8.s32",
        "{%r1, %r2, %r3, %r4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%r1, %r2, %r3, %r4}",
        2u | (GLSL_TYPE_INT8 << 3) | (GLSL_TYPE_INT8 << 8), 32 },
      { "sync.aligned.m16n8k32.row.col.s32.u8.u8.s32",
        "{%r1, %r2, %r3, %r4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%r1, %r2, %r3, %r4}",
        2u | (GLSL_TYPE_UINT8 << 3) | (GLSL_TYPE_UINT8 << 8), 32 },
      { "sync.aligned.m16n8k32.row.col.s32.s8.u8.s32",
        "{%r1, %r2, %r3, %r4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%r1, %r2, %r3, %r4}",
        2u | (GLSL_TYPE_INT8 << 3) | (GLSL_TYPE_UINT8 << 8), 32 },
      { "sync.aligned.m16n8k32.row.col.s32.u8.s8.s32",
        "{%r1, %r2, %r3, %r4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%r1, %r2, %r3, %r4}",
        2u | (GLSL_TYPE_UINT8 << 3) | (GLSL_TYPE_INT8 << 8), 32 },
   };
   unsigned fi, bad = 0, n = 0;

   for (fi = 0; fi < ARRAY_SIZE(forms); fi++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n"
              "\t.reg .b32 %%r<11>;\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tmma.%s %s, %s, %s, %s;\n"
              "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n",
              forms[fi].form, forms[fi].d, forms[fi].a, forms[fi].b,
              forms[fi].c);
      nir_shader *s = accepted(ctx, "mma lowers", body, "k");
      nir_intrinsic_instr *mul =
         s ? find_intr(s, nir_intrinsic_cmat_muladd_nv, 0) : NULL;

      n++;
      if (!mul || mul->def.num_components != 4 ||
          mul->def.bit_size != forms[fi].bits ||
          nir_intrinsic_flags(mul) != forms[fi].flags)
         bad++;
      ralloc_free(ctx);
   }

   check(bad == 0, "mma lowers to a cooperative-matrix muladd of its shape, "
         "types and accumulator width", "%u of %u cases are wrong", bad, n);
}

/*
 * A CUDA compiler declares the accumulators of the f32 forms .f32 (the
 * fragments of a and b stay untyped 32-bit registers).  The builder takes the
 * f32 accumulators of c and d, not an f32 fragment of a or b and not an f32
 * register for the packed f16 accumulator.
 */
static void
test_mma_f32_accumulators(void)
{
   static const struct {
      const char *name;
      const char *form, *d, *a, *b, *c;
      bool accepted;
      const char *msg;
   } cases[] = {
      { "f32 accumulators", "sync.aligned.m16n8k16.row.col.f32.f16.f16.f32",
        "{%f1, %f2, %f3, %f4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%f1, %f2, %f3, %f4}", true, NULL },
      { "f32 destination only", "sync.aligned.m16n8k16.row.col.f32.f16.f16.f32",
        "{%f1, %f2, %f3, %f4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%r1, %r2, %r3, %r4}", true, NULL },
      { "an f32 fragment of a", "sync.aligned.m16n8k16.row.col.f32.f16.f16.f32",
        "{%f1, %f2, %f3, %f4}", "{%f1, %f2, %f3, %f4}", "{%r9, %r10}",
        "{%f1, %f2, %f3, %f4}", false, "operand a element %f1 is a f32" },
      { "f32 registers for the f16 accumulator", "sync.aligned.m16n8k16.row.col.f16.f16.f16.f16",
        "{%f1, %f2}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}", "{%f1, %f2}",
        false, "destination element %f1 is a f32" },
      { "f32 accumulators of the integer form", "sync.aligned.m16n8k32.row.col.s32.s8.s8.s32",
        "{%f1, %f2, %f3, %f4}", "{%r5, %r6, %r7, %r8}", "{%r9, %r10}",
        "{%f1, %f2, %f3, %f4}", false, "destination element %f1 is a f32" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      char *body = ralloc_asprintf(
         ctx, ".visible .entry k(.param .u64 p)\n{\n"
              "\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<11>;\n\t.reg .f32 %%f<5>;\n"
              "\tld.param.u64 %%rd1, [p];\n"
              "\tmma.%s %s, %s, %s, %s;\n"
              "\tst.global.f32 [%%rd1], %%f1;\n\tret;\n}\n",
              cases[i].form, cases[i].d, cases[i].a, cases[i].b, cases[i].c);

      if (cases[i].accepted) {
         nir_shader *s = accepted(ctx, cases[i].name, body, "k");

         check(s && find_intr(s, nir_intrinsic_cmat_muladd_nv, 0),
               "mma takes f32 accumulators", "%s", cases[i].name);
      } else {
         refused(cases[i].name, body, "k", cases[i].msg);
      }
      ralloc_free(ctx);
   }
}

/* The forms of mma the builder refuses, and why. */
static void
test_mma_refusals(void)
{
   static const struct {
      const char *body, *msg;
   } bad[] = {
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "missing .sync" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.m16n8k16.row.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "missing .aligned" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "names .sync twice" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "names .aligned twice" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.m16n8k16.col.row.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n",
        "needs the .row.col layouts" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.m16n8k8.row.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "the shape m16n8k8" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.m16n8k16.row.col.satfinite.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n",
        "only the unsaturated mma" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.m16n8k16.rowx.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "remove it" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f16 "
        "{%r1, %r2, %r3, %r4}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "m16n8k16 takes" },
      { ".visible .entry k()\n{\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3}, {%r5, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n", "needs 4 registers" },
      { ".visible .entry k()\n{\n\t.reg .pred %p<2>;\n\t.reg .b32 %r<11>;\n"
        "\tmma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
        "{%r1, %r2, %r3, %r4}, {%p1, %r6, %r7, %r8}, {%r9, %r10}, "
        "{%r1, %r2, %r3, %r4};\n\tret;\n}\n",
        "needs 32-bit integer registers" },
      { ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<2>;\n"
        "\t.reg .f32 %f<5>;\n\tld.param.u64 %rd1, [p];\n"
        "\tmma.sync.aligned.m16n8k16.row.col.f32.f16.f16.f32 "
        "{%f1, %f2, %f3, %f4}, {%f1, %f2, %f3, %f4}, {%f1, %f2}, "
        "{%f1, %f2, %f3, %f4};\n\tret;\n}\n", ".reg .b32" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(bad); i++) {
      char name[96];

      snprintf(name, sizeof(name), "mma refusal %u", i);
      refused(name, bad[i].body, "k", bad[i].msg);
   }
}

void
run_matrix(void)
{
   test_ldmatrix();
   test_ldmatrix_refusals();
   test_mma();
   test_mma_f32_accumulators();
   test_mma_refusals();
}
