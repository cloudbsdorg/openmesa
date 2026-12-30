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

/*
 * A .global object is writable: stores and atomics on it are built (they
 * were refused while an initialized .global object was constant data).  Each
 * case names the access it must produce and the address and the values the
 * access has: the evaluator reads the base of the region as zero, so the
 * address is the offset of the object plus the displacement.
 */
struct access_case {
   const char *what;
   const char *insns;      /* the instructions of the kernel */
   nir_intrinsic_op op;
   uint64_t address;
   unsigned nvalues;       /* how many of the values below the access has */
   uint64_t values[2];
};

#define ACCESS_PREFIX                                                        \
   ".global .align 4 .u32 pad[4];\n"                                         \
   ".global .align 8 .u64 cnt[2] = {10, 20};\n"                              \
   ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<6>;\n"
#define ACCESS_SUFFIX "\tret;\n}\n"

static void
test_access(void)
{
   /* pad is at 0 (16 bytes), cnt at 16 */
   static const struct access_case cases[] = {
      { "atom.add on an object by name",
        "\tatom.global.add.u32 %r1, [cnt], 1;\n",
        nir_intrinsic_global_atomic, 16, 1, { 1 } },
      { "red.add on an object by name",
        "\tred.global.add.u32 [cnt+4], 2;\n",
        nir_intrinsic_global_atomic, 20, 1, { 2 } },
      { "atom.exch on an object by name",
        "\tatom.global.exch.b32 %r1, [cnt+8], 9;\n",
        nir_intrinsic_global_atomic, 24, 1, { 9 } },
      { "atom.cas on an object by name",
        "\tatom.global.cas.b32 %r1, [cnt], 5, 7;\n",
        nir_intrinsic_global_atomic_swap, 16, 2, { 5, 7 } },
      { "atom.add.u64 on an object by name",
        "\tatom.global.add.u64 %rd2, [cnt+8], 3;\n",
        nir_intrinsic_global_atomic, 24, 1, { 3 } },
      { "atom.add through the address of an object",
        "\tmov.u64 %rd3, cnt;\n\tatom.global.add.u32 %r1, [%rd3+4], 4;\n",
        nir_intrinsic_global_atomic, 20, 1, { 4 } },
      { "red.add through the address of an object",
        "\tmov.u64 %rd3, cnt;\n\tred.global.add.u32 [%rd3+4], 6;\n",
        nir_intrinsic_global_atomic, 20, 1, { 6 } },
      { "a store to an object through its address",
        "\tmov.u64 %rd3, cnt;\n\tst.global.u32 [%rd3], 11;\n",
        nir_intrinsic_store_global, 16, 1, { 11 } },
      { "a store to an object by name",
        "\tst.global.u32 [pad+4], 12;\n",
        nir_intrinsic_store_global, 4, 1, { 12 } },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      struct ptx_nir_out out;
      nir_shader *s;
      char *text = ralloc_asprintf(ctx, "%s%s%s", ACCESS_PREFIX, cases[i].insns,
                                       ACCESS_SUFFIX);
      nir_intrinsic_instr *acc;
      struct ev e = { 0 };
      uint64_t addr = ~0ull, got[2] = { ~0ull, ~0ull };
      unsigned valsrc, addrsrc, j;
      bool right;

      s = build(ctx, text, &out, &diag);
      acc = s ? find_intr(s, cases[i].op, 0) : NULL;
      if (acc) {
         e.shader = s;
         e.cdata = s->constant_data;
         e.csize = s->constant_data_size;
         if (cases[i].op == nir_intrinsic_store_global) {
            valsrc = 0;
            addrsrc = 1;
         } else {
            addrsrc = 0;
            valsrc = 1;
         }
         addr = ev_def(&e, acc->src[addrsrc].ssa);
         for (j = 0; j < cases[i].nvalues; j++)
            got[j] = ev_def(&e, acc->src[valsrc + j].ssa);
      }
      right = acc && !e.bad && addr == cases[i].address;
      for (j = 0; right && j < cases[i].nvalues; j++)
         right = got[j] == cases[i].values[j];
      check(right, cases[i].what, "%s at %llu (want %llu): %s",
            acc ? "built" : "no such access", (unsigned long long)addr,
            (unsigned long long)cases[i].address, diag.msg);
      ralloc_free(ctx);
   }
}

static void
test_relocs(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out;
   nir_shader *s;
   uint64_t v[3];

   s = build(ctx, ".global .align 4 .b32 a[4] = {1, 2, 3, 4};\n"
                  ".global .align 8 .b64 b = 5;\n"
                  ".global .align 8 .u64 tbl[3] = {b, a, tbl};\n" KERNEL_K,
             &out, &diag);
   check(s && out.nmodvars == 3 && out.nmodrelocs == 3 &&
         out.modrelocs[0].var == 2 && out.modrelocs[0].at == 0 &&
         out.modrelocs[1].var == 2 && out.modrelocs[1].at == 8 &&
         out.modrelocs[2].var == 2 && out.modrelocs[2].at == 16,
         "each address in a value is a reloc of its object and byte", "%s",
         diag.msg);
   if (s && out.nmodvars == 3) {
      memcpy(v, out.modvars[2].init, sizeof(v));
      check(out.modvars[1].offset == 16 && out.modvars[2].offset == 24 &&
            v[0] == 16 && v[1] == 0 && v[2] == 24,
            "the values hold the offsets of the objects they name, a forward "
            "and the object itself included", "%llu %llu %llu",
            (unsigned long long)v[0], (unsigned long long)v[1],
            (unsigned long long)v[2]);
   }
   /* an object used before it is declared: the table comes first */
   s = build(ctx, ".global .align 8 .u64 tbl[1] = {later};\n"
                  ".global .align 8 .b64 later = 9;\n" KERNEL_K, &out, &diag);
   check(s && out.nmodrelocs == 1 && out.modvars[0].init[0] == 8,
         "the address of an object declared later is resolved", "%s", diag.msg);
   s = build(ctx, ".global .align 8 .b64 plain[2] = {1, 2};\n" KERNEL_K, &out,
             &diag);
   check(s && out.nmodrelocs == 0, "a module without addresses has no relocs", "");
   ralloc_free(ctx);
}

/* cp.async reads global memory: a .global object is a source, at the base of
 * the region plus its offset (it was refused while it was constant data). */
static void
test_cpasync_source(void)
{
   static const char *const forms[] = {
      "\tcp.async.ca.shared.global [%rd2], [gi+8], 4;\n",
      "\tmov.u64 %rd3, gi;\n\tcp.async.ca.shared.global [%rd2], [%rd3+8], 4;\n",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(forms); i++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      struct ptx_nir_out out;
      char *text = ralloc_asprintf(ctx,
         ".shared .align 16 .b8 sh[64];\n"
         ".global .align 4 .u32 pad[4];\n"
         ".global .align 4 .b32 gi[4] = {1, 2, 3, 4};\n"
         ".visible .entry k()\n{\n\t.reg .b64 %%rd<4>;\n"
         "\tmov.u64 %%rd2, sh;\n%s\tret;\n}\n", forms[i]);
      nir_shader *s = build(ctx, text, &out, &diag);
      nir_intrinsic_instr *ld = s ? find_intr(s, nir_intrinsic_load_global, 0) : NULL;
      struct ev e = { 0 };
      uint64_t addr = ~0ull;

      if (ld) {
         e.shader = s;
         addr = ev_def(&e, ld->src[0].ssa);
      }
      check(ld && !e.bad && addr == 24 && count_base_loads(s) >= 1,
            "cp.async from a .global object reads its address, the base plus 24",
            "%s: %llu", s ? "built" : diag.msg, (unsigned long long)addr);
      ralloc_free(ctx);
   }
}

static void
test_refused(void)
{
   char body[256];

   refused("the address of an object in a .const initializer is refused",
           ".global .align 4 .b32 t[1] = {1};\n"
           ".const .align 8 .u64 p[1] = {t};\n" KERNEL_K, "k",
           "only the values of a .global object hold addresses");
   refused("the address of an object in a .global initializer of 32 bits is refused",
           ".global .align 4 .b32 t[1] = {1};\n"
           ".global .align 4 .u32 p[1] = {t};\n" KERNEL_K, "k",
           "holds 32-bit values");
   refused("the address of an object that is not in the region is refused",
           ".global .align 8 .u64 p[1] = {nowhere};\n" KERNEL_K, "k",
           "the module declares no object of that name");
   refused("the address of a .const object is refused as an object of another space",
           ".const .align 8 .b64 c = 1;\n.global .align 8 .u64 p[1] = {c};\n" KERNEL_K, "k",
           "an object of another state space");
   refused("a name shared by a .const and a .global object is refused",
           ".const .align 8 .b64 x = 1;\n.global .align 8 .b64 x = 2;\n"
           ".global .align 8 .u64 p[1] = {x};\n" KERNEL_K, "k", "is declared twice");
   refused("a table of the address of an object, and of a name that is later a .const one, is refused",
           ".global .align 8 .u64 p[1] = {x};\n.const .align 8 .b64 x = 1;\n" KERNEL_K, "k",
           "an object of another state space");
   snprintf(body, sizeof(body), ".global .align %u .b8 t[8];\n" KERNEL_K,
            (unsigned)PTX_MODDATA_MAX_ALIGN * 2);
   refused("a .global object above the alignment limit is refused", body, "k",
           "above the limit");
   snprintf(body, sizeof(body), ".global .align 1 .b8 t[%u];\n" KERNEL_K,
            (unsigned)PTX_MODDATA_MAX_BYTES + 1);
   refused("a .global region above the size limit is refused", body, "k",
           "does not fit in the region");
   snprintf(body, sizeof(body), ".global .align 1 .b8 t[%u] = {1};\n" KERNEL_K,
            (unsigned)PTX_MODDATA_MAX_INIT_BYTES + 1);
   refused("an object with values above the limit of the image is refused",
           body, "k", "carries at most");
   /* the sum of the objects with values is what the image carries: two that fit alone do not fit together */
   snprintf(body, sizeof(body), ".global .align 1 .b8 s[%u] = {1};\n.global .align 1 .b8 t[%u] = {1};\n" KERNEL_K,
            (unsigned)PTX_MODDATA_MAX_INIT_BYTES / 2 + 1, (unsigned)PTX_MODDATA_MAX_INIT_BYTES / 2);
   refused("two objects with values above the limit of the image together are refused",
           body, "k", "carries at most");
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
   test_use();
   test_address();
   test_access();
   test_relocs();
   test_cpasync_source();
   test_refused();
}
