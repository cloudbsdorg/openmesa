/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/constdata.c: the feature test of libnvptx: the initializers of
 * .const and .local objects, and the .const objects without values
 * (Track #2433).
 *
 * A .const object is constant data of the shader (a .global object is in the
 * module data region: moddata.c): a read of it is a read of the constant
 * buffer PTX_CBUF_CONST_INDEX and the evaluator reads the values back from
 * the shader's bytes.  A .const object without values is zeros.  A .local
 * object is stored at the start of its function.  An initializer the builder
 * cannot represent is refused and is never zero.
 */

#include "features_test.h"
#include "ptx_launch.h"

/* A kernel that stores the value of one instruction line to its parameter. */
#define KERNEL(decls, regs, insns)                                           \
   decls                                                                     \
   ".visible .entry k(.param .u64 p)\n{\n"                                   \
   "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<8>;\n" regs                          \
   "\tld.param.u64 %rd1, [p];\n" insns                                       \
   "\tst.global.b32 [%rd1], %r1;\n\tret;\n}\n"

#define KERNEL64(decls, insns)                                               \
   decls                                                                     \
   ".visible .entry k(.param .u64 p)\n{\n"                                   \
   "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<8>;\n"                               \
   "\tld.param.u64 %rd1, [p];\n" insns                                       \
   "\tst.global.b64 [%rd1], %rd2;\n\tret;\n}\n"

static unsigned shown;

static void
test_values(void)
{
   check(eval_case(KERNEL(".const .align 4 .b32 tab[4] = {10, 20, 30, 40};\n",
                          "", "\tld.const.b32 %r1, [tab+8];\n"),
                   "k", 30, &shown, "a .const table read at a constant offset"),
         "a .const table is read back by value at a constant offset", "");

   /* The address is a run time value: the lane is zero, so tab[1]. */
   check(eval_case(KERNEL(".const .align 4 .b32 tab[4] = {10, 20, 30, 40};\n",
                          "",
                          "\tmov.u32 %r2, %tid.x;\n\tshl.b32 %r2, %r2, 2;\n"
                          "\tcvt.u64.u32 %rd3, %r2;\n"
                          "\tmov.b64 %rd4, tab;\n\tadd.u64 %rd4, %rd4, %rd3;\n"
                          "\tld.const.b32 %r1, [%rd4+4];\n"),
                   "k", 20, &shown, "a .const table read at a run time index"),
         "a .const table is read back by value at a run time index", "");

   /* Wider than a register: eight bytes of a byte table, little endian. */
   check(eval_case64(KERNEL64(".const .align 8 .b8 bytes[16] = {0, 1, 2, 3, 4, "
                              "5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};\n",
                              "\tld.const.b64 %rd2, [bytes+8];\n"),
                     "k", 0x0f0e0d0c0b0a0908ull, &shown,
                     "a 64-bit read of a byte table"),
         "an initializer larger than one register keeps every byte", "");

   check(eval_case(KERNEL(".const .align 1 .b8 t[4] = {1, 2, 250, 4};\n", "",
                          "\tld.const.u8 %r1, [t+2];\n"),
                   "k", 250, &shown, "a byte of a byte table"),
         "a byte of a .b8 table is read back by value", "");

   check(eval_case(KERNEL(".const .align 4 .s32 n[2] = {-2, 7};\n", "",
                          "\tld.const.b32 %r1, [n];\n"),
                   "k", 0xfffffffeu, &shown, "a negative value"),
         "a negative value of a signed table keeps its bits", "");
}

static void
test_mixed(void)
{
   /* The ISA zero fills what a list leaves out: the string of clang, "ab". */
   check(eval_case(KERNEL(".const .align 1 .b8 s[4] = {97, 98};\n", "",
                          "\tld.const.u8 %r1, [s+3];\n"),
                   "k", 0, &shown, "the zero fill"),
         "the elements a short initializer leaves out are zero", "");
   check(eval_case(KERNEL(".const .align 1 .b8 s[4] = {97, 98};\n", "",
                          "\tld.const.u8 %r1, [s+1];\n"),
                   "k", 98, &shown, "the listed value"),
         "the values of a short initializer keep their places", "");

   check(eval_case64(KERNEL64(".const .align 1 .b8 a[4] = {1, 2, 3, 4};\n"
                              ".const .align 8 .b64 b[2] = {0x1122334455667788, "
                              "5};\n",
                              "\tld.const.b64 %rd2, [b];\n"),
                     "k", 0x1122334455667788ull, &shown, "the b64 table"),
         "a table of 64-bit values after a byte table is read back", "");

   check(eval_case(KERNEL(".const .align 1 .b8 a[4] = {1, 2, 3, 4};\n"
                          ".const .align 4 .f32 c[2] = {0f3F800000, "
                          "0f40000000};\n", "",
                          "\tld.const.b32 %r1, [c+4];\n"),
                   "k", 0x40000000u, &shown, "the f32 table"),
         "a table of floats after a byte table is read back", "");

}

static void
test_const_generic(void)
{
   /* The generic form of a .const table, as the corpus writes it. */
   check(eval_case(KERNEL(".const .align 4 .b32 t[2] = {7, 9};\n", "",
                          "\tmov.b64 %rd2, t;\n"
                          "\tcvta.const.u64 %rd3, %rd2;\n"
                          "\tld.b32 %r1, [%rd3+4];\n"),
                   "k", 9, &shown, "a .const table through cvta"),
         "a .const table is read through cvta.const", "");
}

static void
test_bytes(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out = { 0 };
   nir_shader *s;
   static const uint8_t want[] = { 1, 0, 0, 0, 0xaa, 0, 0, 0,
                                   0xbb, 0, 0, 0 };

   s = lower_full(ctx, ".const .align 1 .b8 a[1] = {1};\n"
                       ".const .align 4 .b32 b[2] = {0xaa, 0xbb};\n"
                       ".visible .entry k()\n{\n\tret;\n}\n",
                  "k", &out, &diag);
   check(s != NULL, "a module with tables lowers", "%s", diag.msg);
   check(s && s->constant_data_size == sizeof(want) &&
            !memcmp(s->constant_data, want, sizeof(want)) &&
            out.const_bytes == sizeof(want),
         "the constant data is the values at the rooms of the objects, "
         "padding zero", "size %u", s ? s->constant_data_size : 0);

   s = lower_full(ctx, ".visible .entry k()\n{\n\tret;\n}\n", "k", &out, &diag);
   check(s && s->constant_data_size == 0 && out.const_bytes == 0,
         "a module with no tables has no constant data", "");
   ralloc_free(ctx);
}

static void
test_local(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   unsigned i;
   bool ok = true;

   s = accepted(ctx, "a local array with an initializer lowers",
                ".visible .entry k()\n{\n\t.local .align 4 .b32 arr[3] = "
                "{5, 6, 7};\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_store_scratch) == 3,
         "a local array with an initializer is three scratch stores", "");
   for (i = 0; s && i < 3; i++) {
      nir_intrinsic_instr *st = find_intr(s, nir_intrinsic_store_scratch, i);

      struct ev e = { 0 };

      ok = ok && st && ev_def(&e, st->src[0].ssa) == 5 + i &&
           ev_def(&e, st->src[1].ssa) == 4 * i && !e.bad;
   }
   check(ok, "the stores hold the values at the offsets of the elements", "");
   ralloc_free(ctx);
}

/* A .const object without values is constant data of zeros. */
static void
test_const_zeros(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_nir_out out = { 0 };
   nir_shader *s;

   s = lower_full(ctx, ".const .align 8 .b64 tab[4];\n"
                       ".visible .entry k()\n{\n\tret;\n}\n", "k", &out, &diag);
   check(s != NULL && out.const_bytes == 32 && out.nmodvars == 0,
         "a .const object without values is 32 bytes of constant data",
         "%s", diag.msg);
   check(eval_case(KERNEL(".const .align 4 .b32 z[4];\n", "",
                          "\tld.const.b32 %r1, [z+8];\n"),
                   "k", 0, &shown, "a .const object without values"),
         "a .const object without values reads as zero", "");
   ralloc_free(ctx);
}

/*
 * The fixed-offset .const modules of the A3 package, run under the evaluator:
 * the kernels read tab[1] and tab[0] (the .const noinit one is zero), so a wrong offset reads another value.
 * The indexed variant (const_init.ptx) has the shape of "a .const table read
 * at a run time index" above, which the evaluator can run and this one cannot
 * (it reads a 32-bit parameter beyond the words the evaluator models); the
 * .global modules cannot be run here at all (their data is device memory the
 * evaluator has not got), and moddata.c checks their addressing.
 */
static char *
read_fixture(void *ctx, const char *name)
{
   char path[128];
   FILE *f;
   char *text;
   long n;

   snprintf(path, sizeof(path), "moddata/%s", name);
   f = fopen(path, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   n = ftell(f);
   rewind(f);
   text = ralloc_size(ctx, n + 1);
   n = (long)fread(text, 1, n, f);
   text[n] = '\0';
   fclose(f);
   return text;
}

static void
test_a3_fixtures(void)
{
   static const struct {
      const char *file;
      uint64_t want;
   } cases[] = {
      { "direct_const_init.ptx", 2 },
      { "direct_const_noinit.ptx", 0 },
   };
   void *ctx = ralloc_context(NULL);
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++) {
      char *text = read_fixture(ctx, cases[i].file);

      check(text != NULL, "the A3 fixture is there", "%s", cases[i].file);
      if (!text)
         continue;
      /* the fixtures say sm_121; the builder takes the text as it is */
      check(eval_case64(text, "k", cases[i].want, &shown, "A3 %s",
                        cases[i].file),
            "an A3 .const fixture reads the value its addressing names", "%s",
            cases[i].file);
   }
   ralloc_free(ctx);
}

static void
test_refused(void)
{
   refused("more values than elements is refused",
           ".const .align 4 .b32 t[1] = {1, 2};\n"
           ".visible .entry k()\n{\n\tret;\n}\n", "k", "the array holds");
   refused("the address of an object as a value is refused",
           ".const .align 4 .b32 t[1] = {1};\n"
           ".const .align 8 .u64 p[1] = {t};\n"
           ".visible .entry k()\n{\n\tret;\n}\n", "k", "is the address of t");
   refused("a value wider than its element is refused",
           ".const .align 1 .b8 t[1] = {300};\n"
           ".visible .entry k()\n{\n\tret;\n}\n", "k", "does not fit in 8 bits");
   refused("an integer in a float table is refused",
           ".const .align 4 .f32 t[1] = {1};\n"
           ".visible .entry k()\n{\n\tret;\n}\n", "k", "write the bits");
   refused("a float literal of the wrong width is refused",
           ".const .align 4 .b32 t[1] = {0d3FF0000000000000};\n"
           ".visible .entry k()\n{\n\tret;\n}\n", "k", "float literal of 64 bits");
   refused("an initializer of a shared object is refused",
           ".visible .entry k()\n{\n\t.shared .align 4 .b32 t[1] = {1};\n"
           "\tret;\n}\n", "k", "only .const, .global and .local");
   refused("a store to a .const table is refused",
           ".const .align 4 .b32 t[1] = {1};\n"
           ".visible .entry k()\n{\n\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<2>;\n"
           "\tmov.b64 %rd1, t;\n\tcvta.const.u64 %rd2, %rd1;\n"
           "\tmov.b32 %r1, 3;\n\tst.b32 [%rd2], %r1;\n\tret;\n}\n", "k",
           "store to the constant data");
}

void
run_constdata(void)
{
   test_values();
   test_mixed();
   test_const_generic();
   test_bytes();
   test_const_zeros();
   test_a3_fixtures();
   test_local();
   test_refused();
}
