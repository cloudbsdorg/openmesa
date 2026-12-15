/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/vec.c: the feature test of libnvptx: ld and st of a vector
 * (.v2 and .v4) in every state space, against a reference computed here.
 * A load reads an image of bytes and each element is checked in its
 * register; a store is evaluated and its address, elements and write mask
 * are checked.  Each access must be one access of NIR, not one per element.
 */

#include "features_test.h"

/* The element types the tests use and the register bank of each. */
struct vtype {
   const char *name;
   unsigned bits;
   bool is_signed;
   char bank;          /* r (b32), q (b64), f (f32) or d (f64) */
   const char *store;  /* the type of the scalar store of a register */
};

static const struct vtype vtypes[] = {
   { "u8", 8, false, 'r', "b32" },   { "s8", 8, true, 'r', "b32" },
   { "u16", 16, false, 'r', "b32" }, { "s16", 16, true, 'r', "b32" },
   { "b32", 32, false, 'r', "b32" }, { "s32", 32, true, 'r', "b32" },
   { "f32", 32, false, 'f', "f32" }, { "u64", 64, false, 'q', "b64" },
   { "f64", 64, false, 'd', "f64" },
};

/* The spaces the tests reach, with the prologue and the address of each. */
struct vspace {
   const char *name;
   const char *decl;   /* the object of the space, or "" */
   const char *base;   /* the base of the address */
   nir_intrinsic_op load_op, store_op;
};

static const struct vspace vspaces[] = {
   { "global", "", "%rd1", nir_intrinsic_load_global,
     nir_intrinsic_store_global },
   { "shared", "\t.shared .align 16 .b8 buf[64];\n", "buf",
     nir_intrinsic_load_shared, nir_intrinsic_store_shared },
   { "local", "\t.local .align 16 .b8 buf[64];\n", "buf",
     nir_intrinsic_load_scratch, nir_intrinsic_store_scratch },
};

#define IMAGE_BYTES 64

/* The registers every kernel of the tests declares. */
#define REGS "\t.reg .b64 %rd<5>;\n\t.reg .b32 %r<9>;\n\t.reg .b64 %q<9>;\n" \
             "\t.reg .f32 %f<9>;\n\t.reg .f64 %d<9>;\n"

/* A list of the registers of a bank: "{%r1, %r2}". */
static char *
reglist(void *ctx, char bank, unsigned n)
{
   char *s = ralloc_strdup(ctx, "{");
   unsigned i;

   for (i = 1; i <= n; i++)
      ralloc_asprintf_append(&s, "%s%%%c%u", i > 1 ? ", " : "", bank, i);
   ralloc_strcat(&s, "}");
   return s;
}

/* The reference: element k of the image at an offset, as the register holds it. */
static uint64_t
ref_element(const uint8_t *image, unsigned off, unsigned k,
            const struct vtype *t)
{
   unsigned bytes = t->bits / 8, i;
   uint64_t v = 0;

   for (i = 0; i < bytes; i++)
      v |= (uint64_t)image[off + k * bytes + i] << (8 * i);
   if (t->is_signed && t->bits < 32 && (v >> (t->bits - 1)) & 1)
      v |= 0xffffffffull << t->bits;
   if (t->bank == 'r' || t->bank == 'f')
      v &= 0xffffffffull;
   return v;
}

static void
fill_image(uint8_t *image)
{
   unsigned i;

   for (i = 0; i < IMAGE_BYTES; i++)
      image[i] = (uint8_t)(i * 37 + 0x83);
}

/* The kernel that loads a vector and stores one register of it. */
static char *
load_kernel(void *ctx, const struct vspace *sp, const struct vtype *t,
            unsigned w, unsigned off, unsigned reg)
{
   return ralloc_asprintf(
      ctx, ".visible .entry k(.param .u64 p)\n{\n%s%s"
           "\tld.param.u64 %%rd1, [p];\n"
           "\tld.%s.v%u.%s %s, [%s+%u];\n\tst.global.%s [%%rd1], %%%c%u;\n"
           "\tret;\n}\n",
      REGS, sp->decl, sp->name, w, t->name, reglist(ctx, t->bank, w), sp->base,
      off, t->store, t->bank, reg);
}

/* The load is one access of the width of the vector. */
static bool
one_access(const struct vspace *sp, const struct vtype *t, unsigned w,
           unsigned off, unsigned *shown)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, load_kernel(ctx, sp, t, w, off, 1), "k", NULL,
                              &diag);
   nir_intrinsic_instr *ld = s ? find_intr(s, sp->load_op, 0) : NULL;
   bool ok = ld && count_intr(s, sp->load_op) == 1 &&
             ld->def.num_components == w && ld->def.bit_size == t->bits;

   if (!ok && (*shown)++ < PTX_TEST_MAX_FAILURES)
      printf("# ld.%s.v%u.%s +%u: not one access of %u elements (%s)\n",
             sp->name, w, t->name, off, w, s ? "wrong access" : diag.msg);
   ralloc_free(ctx);
   return ok;
}

/* ld.v of every type, width, space and offset: each element is right. */
static void
test_vector_loads(void)
{
   static const unsigned widths[] = { 2, 4 };
   static const unsigned offs[] = { 0, 16, 32 };
   uint8_t image[IMAGE_BYTES];
   unsigned ti, wi, si, oi, k, bad = 0, n = 0, shown = 0;

   fill_image(image);
   ev_mem_set(image, sizeof(image));

   for (ti = 0; ti < ARRAY_SIZE(vtypes); ti++) {
      const struct vtype *t = &vtypes[ti];

      for (wi = 0; wi < ARRAY_SIZE(widths); wi++) {
         unsigned w = widths[wi];

         if (w * t->bits / 8 > 16)
            continue;
         for (si = 0; si < ARRAY_SIZE(vspaces); si++) {
            for (oi = 0; oi < ARRAY_SIZE(offs); oi++) {
               n++;
               if (!one_access(&vspaces[si], t, w, offs[oi], &shown))
                  bad++;
               for (k = 0; k < w; k++) {
                  void *ctx = ralloc_context(NULL);
                  char *b = load_kernel(ctx, &vspaces[si], t, w, offs[oi],
                                        k + 1);

                  n++;
                  if (!eval_case64(b, "k", ref_element(image, offs[oi], k, t),
                                   &shown, "ld.%s.v%u.%s +%u element %u",
                                   vspaces[si].name, w, t->name, offs[oi], k))
                     bad++;
                  ralloc_free(ctx);
               }
            }
         }
      }
   }

   check(bad == 0, "ld.v2 and ld.v4 load every element, in one access",
         "%u of %u cases are wrong", bad, n);
}

/* The reference value written to element k of a store. */
static uint64_t
store_value(const struct vtype *t, unsigned k)
{
   uint64_t v = 0x1122334455667788ull * (k + 1) + 0x0102030405060708ull;

   return t->bits == 64 ? v : v & ((1ull << t->bits) - 1);
}

/* st.v of every type, width and space: the address, elements and mask. */
static void
test_vector_stores(void)
{
   static const unsigned widths[] = { 2, 4 };
   static const unsigned offs[] = { 0, 16, 32 };
   unsigned ti, wi, si, oi, k, bad = 0, n = 0, shown = 0;

   for (ti = 0; ti < ARRAY_SIZE(vtypes); ti++) {
      const struct vtype *t = &vtypes[ti];

      /* The registers of the bank hold the type or more: u8 uses b32 ones. */
      for (wi = 0; wi < ARRAY_SIZE(widths); wi++) {
         unsigned w = widths[wi];

         if (w * t->bits / 8 > 16)
            continue;
         for (si = 0; si < ARRAY_SIZE(vspaces); si++) {
            const struct vspace *sp = &vspaces[si];

            for (oi = 0; oi < ARRAY_SIZE(offs); oi++) {
               void *ctx = ralloc_context(NULL);
               struct ptx_diag diag;
               struct ev_store st;
               char *movs = ralloc_strdup(ctx, "");
               /* The registers hold the bits: a float is set as bits. */
               char sb = t->bank == 'f' ? 'r' : t->bank == 'd' ? 'q' : t->bank;
               char *body;
               bool ok;

               for (k = 0; k < w; k++)
                  ralloc_asprintf_append(&movs, "\tmov.b%u %%%c%u, 0x%llx;\n",
                                         sb == 'q' ? 64 : 32, sb, k + 1,
                                         (unsigned long long)store_value(t, k));
               body = ralloc_asprintf(
                  ctx, ".visible .entry k(.param .u64 p)\n{\n%s%s"
                       "\tld.param.u64 %%rd1, [p];\n%s"
                       "\tst.%s.v%u.%s [%s+%u], %s;\n\tret;\n}\n",
                  REGS, sp->decl, movs, sp->name, w, t->name, sp->base,
                  offs[oi], reglist(ctx, sb, w));

               n++;
               ok = eval_store_vec(ctx, body, "k", sp->store_op, 0, &diag, &st);
               ok = ok && st.ncomp == w && st.mask == (1u << w) - 1 &&
                    st.align_mul == MIN2(w * t->bits / 8, 16) &&
                    st.addr == offs[oi] + (si == 0 ? EV_GLOBAL_BASE : 0);
               for (k = 0; ok && k < w; k++)
                  ok = st.vals[k] == store_value(t, k);
               if (!ok) {
                  if (shown++ < PTX_TEST_MAX_FAILURES)
                     printf("# st.%s.v%u.%s +%u: wrong store (%s)\n", sp->name,
                            w, t->name, offs[oi], diag.msg);
                  bad++;
               }
               ralloc_free(ctx);
            }
         }
      }
   }

   check(bad == 0, "st.v2 and st.v4 write every element, in one access",
         "%u of %u cases are wrong", bad, n);
}

/* The forms the ISA does not have, and the addresses that are wrong. */
static void
test_vector_refusals(void)
{
   static const struct ptx_refusal r[] = {
      { .name = "ld.shared.v4.u32 at an address that is not a multiple of 16",
        .insn = "\t.shared .align 16 .b8 buf[64];\n"
        "\tld.shared.v4.u32 {%r1, %r2, %r3, %r4}, [buf+4];",
        .msg = "is not a multiple of 16" },
      { .name = "st.local.v2.u64 at an address that is not a multiple of 16",
        .insn = "\t.local .align 16 .b8 buf[64];\n"
        "\tst.local.v2.u64 [buf+8], {%q1, %q2};",
        .msg = "is not a multiple of 16" },
      { .name = "ld.shared.v4.u64 is for global memory",
        .insn = "\t.shared .align 16 .b8 buf[64];\n"
        "\tld.shared.v4.u64 {%q1, %q2, %q1, %q2}, [buf];",
        .msg = "for global memory only" },
      { .name = "ld.global.v3.u32 is not a width of the ISA",
        .insn = "\tld.global.v3.u32 {%r1, %r2, %r3}, [%rd1];",
        .msg = "is not supported" },
      { .name = "ld.global.v4.u32 with two registers",
        .insn = "\tld.global.v4.u32 {%r1, %r2}, [%rd1];",
        .msg = "names 2 elements" },
      { .name = "ld.global.v2.u32 with a register and no braces",
        .insn = "\tld.global.v2.u32 %r1, [%rd1];",
        .msg = "takes a vector operand" },
      { .name = "ld.global.v2.u32 into registers of 16 bits",
        .insn = "\t.reg .b16 %h<3>;\n\tld.global.v2.u32 {%h1, %h2}, [%rd1];",
        .msg = "holds 16 bits" },
      { .name = "st.param.v2.u32 is read only",
        .insn = "\tst.param.v2.u32 [%rd1], {%r1, %r2};",
        .msg = "parameter space" },
      { .name = "st.global.v2.u32 of a register narrower than the type",
        .insn = "\t.reg .b16 %h<3>;\n\tst.global.v2.u32 [%rd1], {%r1, %h1};",
        .msg = "holds 16 bits" },
      { .name = "ld.global.v2.pred is not a vector of the ISA",
        .insn = "\t.reg .pred %pp<3>;\n\tld.global.v2.pred {%pp1, %pp2}, [%rd1];",
        .msg = "no vector of predicates" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(r); i++)
      refused_insn(r[i].name, r[i].insn, r[i].msg);
}

/* A kernel of the registers and the body, lowered; checks its stores and reads. */
static void
space_case(const char *name, const char *body, unsigned stores, unsigned reads,
           nir_intrinsic_op read_op)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);

   check(s && count_intr(s, nir_intrinsic_store_global) == stores &&
            count_intr(s, read_op) == reads,
         name, "%s", diag.msg);
   ralloc_free(ctx);
}

/* A pointer in a vector keeps its state space through the stack and the parameters. */
static void
test_vector_spaces(void)
{
   space_case("ld.param.v2.u64 gives global pointers",
              ".visible .entry k(.param .align 8 .b8 pp[16])\n{\n" REGS
              "\tld.param.v2.u64 {%rd1, %rd2}, [pp];\n"
              "\tst.b32 [%rd1], %r1;\n\tst.b32 [%rd2], %r1;\n\tret;\n}\n",
              2, 2, nir_intrinsic_ldc_nv);
   space_case("pointers spilled and loaded as a vector keep their space",
              ".visible .entry k(.param .u64 p)\n{\n" REGS
              "\t.local .align 16 .b8 depot[32];\n"
              "\tld.param.u64 %rd1, [p];\n\tadd.s64 %rd2, %rd1, 8;\n"
              "\tst.local.v2.b64 [depot], {%rd1, %rd2};\n"
              "\tld.local.v2.b64 {%rd3, %rd4}, [depot];\n"
              "\tst.b32 [%rd4], %r1;\n\tret;\n}\n",
              1, 1, nir_intrinsic_load_scratch);
}

/* The forms the first tests did not reach: sinks, immediates, wide global. */
static void
test_vector_extras(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ev_store st;
   nir_shader *s;
   nir_intrinsic_instr *ld;
   unsigned shown = 0;

   /* The elements of the parameter are read one by one, at their offsets. */
   check(eval_case(".visible .entry k(.param .u64 p, .param .align 8 .b8 pp[16])"
                   "\n{\n" REGS "\tld.param.u64 %rd1, [p];\n"
                   "\tld.param.v2.u32 {%r1, %r2}, [pp+4];\n"
                   "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n", "k",
                   EV_PARAM_BASE + 16, &shown, "ld.param.v2 element 1"),
         "ld.param.v2.u32 reads the second element at its own offset", "");

   /* A sink skips an element; an immediate is an element of a store. */
   s = lower_full(ctx, ralloc_asprintf(ctx, ".visible .entry k(.param .u64 p)"
                  "\n{\n%s\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%r1, 5;\n"
                  "\tld.global.v2.u32 {%%r2, _}, [%%rd1];\n"
                  "\tst.global.v2.u32 [%%rd1], {%%r1, 7};\n"
                  "\tst.global.b32 [%%rd1+8], %%r2;\n\tret;\n}\n", REGS),
                  "k", NULL, &diag);
   ld = s ? find_intr(s, nir_intrinsic_load_global, 0) : NULL;
   check(s && ld && ld->def.num_components == 2,
         "a sink in ld.v2 and an immediate in st.v2 build", "%s", diag.msg);
   check(eval_store_vec(ctx, ralloc_asprintf(ctx, ".visible .entry k(.param "
                        ".u64 p)\n{\n%s\tld.param.u64 %%rd1, [p];\n"
                        "\tmov.b32 %%r1, 5;\n\tst.global.v2.u32 [%%rd1], "
                        "{%%r1, 7};\n\tret;\n}\n", REGS), "k",
                        nir_intrinsic_store_global, 0, &diag, &st) &&
            st.vals[0] == 5 && st.vals[1] == 7,
         "an immediate element of st.v2 is its value", "%s", diag.msg);

   /* A vector of 32 bytes in global memory is one access of four elements. */
   s = lower_full(ctx, ralloc_asprintf(ctx, ".visible .entry k(.param .u64 p)"
                  "\n{\n%s\tld.param.u64 %%rd1, [p];\n"
                  "\tld.global.v4.u64 {%%q1, %%q2, %%q3, %%q4}, [%%rd1+32];\n"
                  "\tst.global.b64 [%%rd1], %%q4;\n\tret;\n}\n", REGS),
                  "k", NULL, &diag);
   ld = s ? find_intr(s, nir_intrinsic_load_global, 0) : NULL;
   check(ld && ld->def.num_components == 4 && ld->def.bit_size == 64 &&
            nir_intrinsic_align_mul(ld) == PTX_NIR_VEC_ALIGN_MAX,
         "ld.global.v4.u64 is one access of four 64-bit elements", "%s",
         diag.msg);

   /* The vector arguments of a call go through the objects of the call. */
   check(lower_full(ctx, ".func (.param .b32 rv) sum2(.param .align 8 .b8 v[8])"
                    "\n{\n\t.reg .b32 %r<5>;\n"
                    "\tld.param.v2.b32 {%r1, %r2}, [v+0];\n"
                    "\tadd.s32 %r3, %r1, %r2;\n\tst.param.b32 [rv+0], %r3;\n"
                    "\tret;\n}\n.visible .entry k(.param .u64 p)\n{\n"
                    "\t.reg .b64 %rd<2>;\n\t.reg .b32 %r<4>;\n"
                    "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %tid.x;\n"
                    "\t{\n\t.param .align 8 .b8 param0[8];\n"
                    "\t.param .b32 retval0;\n"
                    "\tst.param.v2.b32 [param0+0], {%r1, %r1};\n"
                    "\tcall.uni (retval0), sum2, (param0);\n"
                    "\tld.param.b32 %r2, [retval0+0];\n\t}\n"
                    "\tst.global.u32 [%rd1], %r2;\n\tret;\n}\n", "k", NULL,
                    &diag) != NULL,
         "st.param.v2 and ld.param.v2 through the objects of a call", "%s",
         diag.msg);
   /* The evaluator reads inside its image only: below the base it is bad. */
   {
      uint64_t value = 0;

      check(!eval_stored(ctx, ralloc_asprintf(ctx, ".visible .entry k(.param "
                         ".u64 p)\n{\n%s\tld.param.u64 %%rd1, [p];\n"
                         "\tadd.s64 %%rd2, %%rd1, -4;\n"
                         "\tld.global.b32 %%r1, [%%rd2];\n"
                         "\tst.global.b32 [%%rd1], %%r1;\n\tret;\n}\n", REGS),
                         "k", &diag, &value),
            "the evaluator refuses a load below the base of its image", "");
   }
   ralloc_free(ctx);
}

void
run_vec(void)
{
   test_vector_loads();
   test_vector_stores();
   test_vector_refusals();
   test_vector_spaces();
   test_vector_extras();
}
