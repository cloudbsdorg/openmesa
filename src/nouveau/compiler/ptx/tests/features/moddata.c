/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/moddata.c: the feature test of libnvptx: the .global objects of a
 * module, which live in the module data region (ptx_launch.h, Track #2433
 * item A3).  The region is what the launch places; the builder lays the
 * objects out, keeps their values, and reads the base of the region from
 * constant buffer 0 at PTX_CBUF_MODDATA.
 */

#include "features_test.h"
#include "ptx_launch.h"

#define KERNEL_K ".visible .entry k()\n{\n\tret;\n}\n"

static nir_shader *
build(void *ctx, const char *ptx, struct ptx_nir_out *out, struct ptx_diag *diag)
{
   memset(out, 0, sizeof(*out));
   return lower_full(ctx, ptx, "k", out, diag);
}

/* The loads of the base of the region in a shader. */
static unsigned
count_base_loads(nir_shader *s)
{
   unsigned n = 0, i;
   nir_intrinsic_instr *ldc;

   for (i = 0; s && (ldc = find_intr(s, nir_intrinsic_ldc_nv, i)); i++) {
      if (ldc->def.bit_size == 64 && nir_src_is_const(ldc->src[0]) &&
          nir_src_as_uint(ldc->src[0]) == PTX_CBUF_INDEX &&
          nir_src_is_const(ldc->src[1]) &&
          nir_src_as_uint(ldc->src[1]) == PTX_CBUF_MODDATA)
         n++;
   }
   return n;
}

static void
test_layout(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out;
   nir_shader *s;
   static const uint8_t four[] = { 1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0 };

   s = build(ctx, ".global .align 8 .b64 tab[2] = {1, 2};\n"
                  ".global .align 4 .b32 plain[3];\n"
                  ".global .align 16 .b8 wide[5];\n" KERNEL_K, &out, &diag);
   check(s != NULL, "a module with .global objects lowers", "%s", diag.msg);
   check(s && out.nmodvars == 3 && out.module_bytes == 16 + 12 + 4 + 5 &&
         out.module_align == 16,
         "the three objects take their rooms, aligned, and the region has the "
         "largest alignment", "n=%u bytes=%llu align=%u", out.nmodvars,
         (unsigned long long)out.module_bytes, out.module_align);
   check(s && out.nmodvars == 3 && !strcmp(out.modvars[0].name, "tab") &&
         out.modvars[0].offset == 0 && out.modvars[0].size == 16 &&
         out.modvars[0].init && !memcmp(out.modvars[0].init, four, sizeof(four)),
         "an initialized object has its values, little endian", "");
   check(s && out.nmodvars == 3 && !strcmp(out.modvars[1].name, "plain") &&
         out.modvars[1].offset == 16 && out.modvars[1].size == 12 &&
         out.modvars[1].init == NULL,
         "an object without values has no bytes (it holds zeros)", "");
   check(s && out.nmodvars == 3 && out.modvars[2].offset == 32 &&
         out.modvars[2].size == 5, "the alignment of the third object is kept", "");
   check(s && s->constant_data_size == 0 && out.const_bytes == 0,
         "a .global object is not constant data", "");

   ralloc_free(ctx);
}

static void
test_layout_values(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out;
   nir_shader *s;
   /* the values stay with their own object: the first holds none */
   s = build(ctx, ".global .align 8 .b64 first[2];\n"
                  ".global .align 8 .b64 second[2] = {7, 9};\n" KERNEL_K,
             &out, &diag);
   check(s && out.nmodvars == 2 && out.modvars[0].init == NULL &&
         out.modvars[1].init != NULL && out.modvars[1].offset == 16 &&
         out.modvars[1].init[0] == 7 && out.modvars[1].init[8] == 9,
         "the values are those of the object that has them", "");
   ralloc_free(ctx);
}

/* The .const objects are listed with their offsets in the constant data. */
static void
test_const_vars(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out;
   nir_shader *s;

   s = build(ctx, ".const .align 4 .b32 a[2] = {1, 2};\n"
                  ".global .align 8 .b64 g[1];\n"
                  ".const .align 1 .b8 b[3];\n"
                  ".const .align 8 .b64 c[1] = {5};\n" KERNEL_K, &out, &diag);
   check(s && out.nconstvars == 3 &&
         !strcmp(out.constvars[0].name, "a") && out.constvars[0].offset == 0 &&
         out.constvars[0].size == 8 &&
         !strcmp(out.constvars[1].name, "b") && out.constvars[1].offset == 8 &&
         out.constvars[1].size == 3 &&
         !strcmp(out.constvars[2].name, "c") && out.constvars[2].offset == 16 &&
         out.constvars[2].size == 8 && out.const_bytes == 24 &&
         out.nmodvars == 1,
         "the .const objects have their offsets in the constant data, and the "
         ".global object is not one of them", "n=%u", out.nconstvars);
   s = build(ctx, ".extern .const .b8 e[];\n" KERNEL_K, &out, &diag);
   check(s && out.nconstvars == 0, "an extern .const is no object", "");
   ralloc_free(ctx);
}

static void
test_use(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out;
   nir_shader *s;

   /* A write and a read at an explicit offset: the region is writable. */
   s = build(ctx, ".global .align 8 .b64 tab[4];\n"
                  ".visible .entry k(.param .u64 p)\n{\n"
                  "\t.reg .b64 %rd<4>;\n"
                  "\tld.param.u64 %rd1, [p];\n"
                  "\tmov.b64 %rd2, 5;\n"
                  "\tst.global.b64 [tab+8], %rd2;\n"
                  "\tld.global.b64 %rd3, [tab+8];\n"
                  "\tst.global.b64 [%rd1], %rd3;\n\tret;\n}\n", &out, &diag);
   check(s != NULL && count_base_loads(s) == 2 &&
         count_intr(s, nir_intrinsic_store_global) == 2 &&
         count_intr(s, nir_intrinsic_load_global) == 1,
         "a store to and a load from a .global object are a store and a load "
         "from the base plus the offset", "%s", diag.msg);
   check(s && out.nmodvars == 1 && out.module_bytes == 32,
         "the object is in the region", "");

   /* The address of the object, as clang writes it. */
   s = build(ctx, ".global .align 8 .b64 tab[4] = {1, 2, 3, 4};\n"
                  ".visible .entry k(.param .u64 p)\n{\n"
                  "\t.reg .b64 %rd<6>;\n"
                  "\tld.param.u64 %rd1, [p];\n"
                  "\tmov.u64 %rd3, tab;\n"
                  "\tadd.u64 %rd4, %rd3, 16;\n"
                  "\tld.global.b64 %rd5, [%rd4];\n"
                  "\tst.global.b64 [%rd1], %rd5;\n\tret;\n}\n", &out, &diag);
   check(s != NULL && count_base_loads(s) == 1 &&
         count_intr(s, nir_intrinsic_load_global) == 1,
         "the address of a .global object by mov is the base plus the offset",
         "%s", diag.msg);

   /* A module with an extern .global declares no object. */
   s = build(ctx, ".extern .global .b8 ext[];\n" KERNEL_K, &out, &diag);
   check(s != NULL && out.nmodvars == 0 && out.module_bytes == 0,
         "an extern .global declaration is not an object", "%s", diag.msg);

   s = build(ctx, KERNEL_K, &out, &diag);
   check(s != NULL && out.nmodvars == 0 && out.module_align == 1,
         "a module without .global objects has no region", "");
   ralloc_free(ctx);
}

/*
 * The address of an object is the base the launch wrote at PTX_CBUF_MODDATA
 * of constant buffer 0 plus the offset of the object.  The evaluator reads
 * constant buffer 0 as zeros, so the value the kernel stores is the offset
 * itself; the load of the base is found in the NIR by its index and offset.
 */
static unsigned shown;

#define ADDR_KERNEL(decls, insns)                                            \
   decls                                                                     \
   ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %rd<8>;\n"             \
   "\tld.param.u64 %rd1, [p];\n" insns                                      \
   "\tst.global.b64 [%rd1], %rd2;\n\tret;\n}\n"

static void
test_address(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out;
   nir_shader *s;

   check(eval_case64(ADDR_KERNEL(".global .align 8 .b64 a[2];\n"
                                 ".global .align 8 .b64 b[1];\n",
                                 "\tmov.u64 %rd2, b;\n"),
                     "k", 16, &shown, "the address of the second object"),
         "the address of an object is the base plus its offset (16)", "");
   check(eval_case64(ADDR_KERNEL(".global .align 8 .b64 a[2];\n"
                                 ".global .align 8 .b64 b[1];\n",
                                 "\tmov.u64 %rd3, b;\n"
                                 "\tadd.u64 %rd2, %rd3, 8;\n"),
                     "k", 24, &shown, "an address plus an offset"),
         "an offset added to the address of an object is kept (24)", "");
   check(eval_case64(ADDR_KERNEL(".global .align 8 .b64 a[2];\n",
                                 "\tmov.u64 %rd2, a;\n"),
                     "k", 0, &shown, "the address of the first object"),
         "the address of the first object is the base itself (0)", "");

   check(eval_case64(ADDR_KERNEL(".global .align 8 .b64 a[2];\n"
                                 ".global .align 8 .b64 b[1];\n",
                                 "\tmov.b64 %rd3, b;\n"
                                 "\tcvta.global.u64 %rd2, %rd3;\n"),
                     "k", 16, &shown, "cvta of the address of an object"),
         "cvta.global of the address of an object keeps the base and the "
         "offset (16)", "");
   s = build(ctx, ADDR_KERNEL(".global .align 8 .b64 a[2];\n",
                              "\tmov.u64 %rd2, a;\n"), &out, &diag);
   check(s && count_base_loads(s) == 1,
         "the base is read from constant buffer 0 at PTX_CBUF_MODDATA", "");
   s = build(ctx, ".global .align 8 .b64 a[2] = {1, 2};\n"
                  ".visible .entry k(.param .u64 p)\n{\n"
                  "\t.reg .b64 %rd<4>;\n\tld.param.u64 %rd1, [p];\n"
                  "\tld.global.b64 %rd2, [a+8];\n"
                  "\tst.global.b64 [%rd1], %rd2;\n\tret;\n}\n", &out, &diag);
   check(s && count_base_loads(s) == 1 && s->constant_data_size == 0,
         "a read of an initialized .global object goes through the base and "
         "not through constant data", "");
   ralloc_free(ctx);
}

static void
test_refused(void)
{
   char body[256];

   refused("the address of an object in a .global initializer is refused",
           ".global .align 4 .b32 t[1] = {1};\n"
           ".global .align 8 .u64 p[1] = {t};\n" KERNEL_K, "k",
           "is the address of t");
   snprintf(body, sizeof(body), ".global .align %u .b8 t[8];\n" KERNEL_K,
            (unsigned)PTX_MODDATA_MAX_ALIGN * 2);
   refused("a .global object above the alignment limit is refused", body, "k",
           "above the limit");
   snprintf(body, sizeof(body), ".global .align 1 .b8 t[%u];\n" KERNEL_K,
            (unsigned)PTX_MODDATA_MAX_BYTES + 1);
   refused("a .global region above the size limit is refused", body, "k",
           "does not fit in the region");
   refused("a .global object that is declared twice is refused",
           ".global .align 4 .b32 t[1];\n.global .align 4 .b32 t[1];\n"
           KERNEL_K, "k", "declared twice");
   refused("a .global value that does not fit is refused",
           ".global .align 1 .b8 t[1] = {300};\n" KERNEL_K, "k",
           "does not fit in 8 bits");
}

void
run_moddata(void)
{
   test_layout();
   test_layout_values();
   test_const_vars();
   test_use();
   test_address();
   test_refused();
}
