/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nir/layout.c: the NIR builder test of libnvptx: scopes, spaces, layouts and work group sizes.
 */

#include "nir_test.h"

/* Objects live in the scope that declares them. */
static void
test_scopes(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   /* Blocks side by side may declare the same name; one does not see the
    * other's.
    */
   s = build_sane(ctx, "the same object name in sibling scopes builds",
      ".visible .entry a()\n{\n\t.reg .b64 %rd<3>;\n"
      "\t{\n\t\t.shared .b8 x[8];\n\t\tmov.b64 %rd1, x;\n\t}\n"
      "\t{\n\t\t.shared .b8 x[8];\n\t\tmov.b64 %rd2, x;\n\t}\n\tret;\n}\n");
   if (s) {
      unsigned slen = 0;

      nir_foreach_variable_in_shader(v, s) {
         if (!strcmp(v->name, "shared"))
            slen = glsl_get_length(v->type);
      }
      check(slen == 16, "sibling scopes each take room for their object",
            "the shared space holds %u bytes", slen);
   }

   s = build_sane(ctx, "an inner scope may shadow an outer object",
      ".visible .entry a()\n{\n\t.reg .b64 %rd<3>;\n"
      "\t.shared .b8 x[8];\n"
      "\t{\n\t\t.shared .b8 x[8];\n\t\tmov.b64 %rd1, x;\n\t}\n"
      "\tmov.b64 %rd2, x;\n\tret;\n}\n");
   if (s) {
      uint64_t seen[4];
      unsigned n = 0;

      /* The outer x is at 0 and the inner one at 8: the first mov names
       * the inner object, the second the outer one.
       */
      nir_foreach_function_impl(impl, s) {
         nir_foreach_block_unstructured(block, impl) {
            nir_foreach_instr(instr, block) {
               nir_load_const_instr *lc;

               if (instr->type != nir_instr_type_load_const)
                  continue;
               lc = nir_instr_as_load_const(instr);
               if (lc->def.bit_size == 64 && n < ARRAY_SIZE(seen))
                  seen[n++] = lc->value[0].u64;
            }
         }
      }
      check(n == 2 && seen[0] == 8 && seen[1] == 0,
            "a name finds the innermost object that declares it",
            "got %u addresses, the first %llu", n,
            n ? (unsigned long long)seen[0] : 0ull);
   }

   check_error("error: an object does not outlive its scope",
      ".visible .entry a()\n{\n\t.reg .b64 %rd<2>;\n"
      "\t{\n\t\t.shared .b8 x[8];\n\t}\n"
      "\tmov.b64 %rd1, x;\n\tret;\n}\n",
      "the symbol x is declared at line 8, not in the scope of this use: it "
      "is in another scope, in another kernel or in a block that has closed");

   /* The name is used before the block that declares it is opened. */
   check_error("error: an object of a block that comes later",
      ".visible .entry a()\n{\n\t.reg .b64 %rd<2>;\n"
      "\tmov.b64 %rd1, x;\n"
      "\t{\n\t\t.shared .b8 x[8];\n\t}\n\tret;\n}\n",
      "the symbol x is declared at line 9, not in the scope of this use: it "
      "is in another scope, in another kernel or in a block that has closed");

   /* A name that is nowhere is not declared at all. */
   check_error("error: a symbol that is nowhere",
      ".visible .entry a()\n{\n\t.reg .b64 %rd<2>;\n"
      "\tmov.b64 %rd1, nowhere;\n\tret;\n}\n",
      "the symbol nowhere is not declared");

   check_error("error: an object declared twice in a nested scope",
      ".visible .entry a()\n{\n"
      "\t{\n\t\t.shared .b8 x[8];\n\t\t.shared .b8 x[8];\n\t}\n\tret;\n}\n",
      "the object x is declared twice");

   ralloc_free(ctx);
}

/*
 * The spaces of a module: how large they may be, and the alignment of the
 * declarations that take room in them.
 */
static void
test_spaces_and_alignments(void)
{
   void *ctx = ralloc_context(NULL);

   check_error("error: a space too large for an array",
      ".visible .entry a()\n{\n\t.shared .b64 big[3000000000];\n\tret;\n}\n",
      "the shared space of 24000000000 bytes is too large for the kernel a: "
      "the limit is 2147483647 bytes");

   check_error_at("error: a space too large carries the line of the kernel",
      ".visible .entry a()\n{\n\t.shared .b64 big[3000000000];\n\tret;\n}\n",
      "the shared space of 24000000000 bytes is too large for the kernel a: "
      "the limit is 2147483647 bytes", 4);

   check_error_at("error: a module space too large carries the line of the object",
      ".shared .b64 big[3000000000];\n"
      ".visible .entry a()\n{\n\tret;\n}\n",
      "the shared space of 24000000000 bytes is too large for the module: "
      "the limit is 2147483647 bytes", 4);

   check_error("error: a local space too large for a function",
      ".func f()\n{\n\t.local .b64 big[3000000000];\n\tret;\n}\n"
      ".visible .entry a()\n{\n\tret;\n}\n",
      "the local space of 24000000000 bytes is too large for the function f: "
      "the limit is 2147483647 bytes");

   /*
    * A space of more than two gigabytes fits in the 32 bits NIR addresses
    * it in, but not in the length of an array, which is a signed int: the
    * builder must refuse it instead of building a variable of a negative
    * length.
    */
   check_error("error: a space of more than two gigabytes",
      ".visible .entry a()\n{\n\t.local .b64 big[375000000];\n\tret;\n}\n",
      "the local space of 3000000000 bytes is too large for the kernel a: "
      "the limit is 2147483647 bytes");

   /* The alignment of a declaration must be a power of two. */
   check_error("error: a parameter at an alignment that is not a power of two",
      ".visible .entry a(.param .align 3 .b8 p[8])\n{\n\tret;\n}\n",
      "the parameter p has no layout: its alignment is not a power of two");

   check_error("error: an object at an alignment that is not a power of two",
      ".visible .entry a()\n{\n\t.shared .align 3 .b8 x[8];\n\tret;\n}\n",
      "the object x has no size: its alignment is not a power of two");

   check_error("error: a dynamic shared array at an alignment that is not a "
      "power of two",
      ".extern .shared .align 3 .b8 smem[];\n"
      ".visible .entry a()\n{\n\tret;\n}\n",
      "the alignment 3 of the object smem is not a power of two");

   ralloc_free(ctx);
}

/* Layouts: each function has its own parameters and objects. */
static void
test_layouts(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s;

   s = build_sane(ctx, "two kernels build",
      ".visible .entry a(.param .u64 pa, .param .u32 pa2)\n{\n"
      "\t.shared .align 4 .b8 buf[64];\n\t.reg .b64 %rd<3>;\n"
      "\tld.param.u64 %rd1, [pa2];\n\tret;\n}\n"
      ".visible .entry b(.param .u64 pb)\n{\n"
      "\t.shared .align 4 .b8 buf[32];\n\t.reg .b64 %rd<3>;\n"
      "\tld.param.u64 %rd1, [pb];\n\tret;\n}\n");
   if (s) {
      nir_variable *v;
      unsigned plen = 0, slen = 0;

      nir_foreach_variable_in_shader(v2, s) {
         v = v2;
         if (!strcmp(v->name, "param"))
            plen = glsl_get_length(v->type);
         if (!strcmp(v->name, "shared"))
            slen = glsl_get_length(v->type);
      }
      check(plen == 12, "the parameters of each kernel start at zero",
            "the parameter space holds %u bytes", plen);
      check(slen == 64, "the shared objects of each kernel start at the same base",
            "the shared space holds %u bytes", slen);
   }

   check_error("error: an object of another kernel",
      ".visible .entry a()\n{\n\t.shared .b8 only_a[8];\n\tret;\n}\n"
      ".visible .entry b()\n{\n\t.reg .b64 %rd<2>;\n"
      "\tmov.b64 %rd1, only_a;\n\tret;\n}\n",
      "the symbol only_a is declared at line 6, not in the scope of this use: "
      "it is in another scope, in another kernel or in a block that has closed");

   check_error("error: a parameter of another kernel",
      ".visible .entry a(.param .u64 pa)\n{\n\tret;\n}\n"
      ".visible .entry b()\n{\n\t.reg .b64 %rd<2>;\n"
      "\tld.param.u64 %rd1, [pa];\n\tret;\n}\n",
      "the symbol pa is declared at line 4, not in the scope of this use: it "
      "is in another scope, in another kernel or in a block that has closed");

   check_error("error: an object declared twice",
      ".visible .entry a()\n{\n\t.shared .b8 x[8];\n\t.shared .b8 x[8];\n\tret;\n}\n",
      "the object x is declared twice");

   check_error("error: a label defined twice",
      ".visible .entry a()\n{\n$L1:\n\tret;\n$L1:\n\tret;\n}\n",
      "the label $L1 is defined twice");

   check_error("error: a type that is not built for an object",
      ".visible .entry a()\n{\n\t.shared .b128 x[2];\n\tret;\n}\n",
      "the type of the object x is not supported yet");

   check_error("error: an array with no size that is not extern",
      ".shared .align 16 .b8 smem[];\n"
      ".visible .entry a()\n{\n\tret;\n}\n",
      "the object smem has no size: an array without a size is the dynamic "
      "shared memory, which is declared .extern .shared");

   check_error("error: a parameter of a type that is not built",
      ".visible .entry a(.param .b128 p)\n{\n\tret;\n}\n",
      "the type of the parameter p is not supported yet");

   /* a parameter array takes its whole size */
   s = build_body(ctx,
      ".visible .entry a(.param .align 8 .b8 buf[24], .param .u32 n)\n{\n\tret;\n}\n",
      &diag);
   check(s != NULL, "an array parameter builds", "%s", diag.msg);
   if (s) {
      unsigned plen = 0;

      nir_foreach_variable_in_shader(v, s) {
         if (!strcmp(v->name, "param"))
            plen = glsl_get_length(v->type);
      }
      check(plen == 28, "an array parameter takes count times size",
            "the parameter space holds %u bytes", plen);
   }

   ralloc_free(ctx);
}

/*
 * .reqntid is the exact work group size.  .maxntid is only a bound: the size
 * stays variable and the bound is kept in the shader info.
 */
static void
test_workgroup_size(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = build_sane(ctx, "a kernel without ntid builds",
                  ".visible .entry k()\n{\n\tret;\n}\n");
   if (s) {
      check(s->info.workgroup_size_variable &&
            s->info.cs.workgroup_size_hint[0] == 0,
            "no ntid: the work group size is variable and unbounded", "");
   }

   s = build_sane(ctx, "a kernel with reqntid builds",
                  ".visible .entry k() .reqntid 8, 4, 2;\n{\n\tret;\n}\n");
   if (s) {
      check(!s->info.workgroup_size_variable &&
            s->info.workgroup_size[0] == 8 && s->info.workgroup_size[1] == 4 &&
            s->info.workgroup_size[2] == 2,
            "reqntid: the work group size is fixed", "");
   }

   s = build_sane(ctx, "a kernel with fewer reqntid components builds",
                  ".visible .entry k() .reqntid 8;\n{\n\tret;\n}\n");
   if (s) {
      check(!s->info.workgroup_size_variable &&
            s->info.workgroup_size[0] == 8 && s->info.workgroup_size[1] == 1 &&
            s->info.workgroup_size[2] == 1,
            "reqntid 8: the missing components are 1", "");
   }

   s = build_sane(ctx, "a kernel with maxntid builds",
                  ".visible .entry k() .maxntid 8, 4, 2;\n{\n\tret;\n}\n");
   if (s) {
      check(s->info.workgroup_size_variable,
            "maxntid: the work group size is still variable", "");
      check(s->info.cs.workgroup_size_hint[0] == 8 &&
            s->info.cs.workgroup_size_hint[1] == 4 &&
            s->info.cs.workgroup_size_hint[2] == 2,
            "maxntid: the bound is recorded", "");
   }

   s = build_sane(ctx, "reqntid within maxntid builds",
                  ".visible .entry k() .maxntid 8, 4, 2; .reqntid 4, 4, 2;\n"
                  "{\n\tret;\n}\n");
   if (s) {
      check(!s->info.workgroup_size_variable &&
            s->info.workgroup_size[0] == 4,
            "both: reqntid gives the size", "");
   }

   ralloc_free(ctx);
}

/* The entry points of a module must agree on the work group size. */
static void
test_workgroup_disagreement(void)
{
   static const struct {
      const char *text, *msg;
      unsigned line;
   } cases[] = {
      { ".visible .entry a() .reqntid 8, 4, 2;\n{\n\tret;\n}\n"
        ".visible .entry b() .reqntid 4, 4, 2;\n{\n\tret;\n}\n",
        "the kernel b names the work group size 4, 4, 2 and the kernel a "
        "names 8, 4, 2", 8 },
      { ".visible .entry a() .maxntid 8, 4, 2;\n{\n\tret;\n}\n"
        ".visible .entry b() .maxntid 4, 4, 2;\n{\n\tret;\n}\n",
        "the kernel b names the work group size 4, 4, 2 and the kernel a "
        "names 8, 4, 2", 8 },
      { ".visible .entry a() .maxntid 8, 4, 2;\n{\n\tret;\n}\n"
        ".visible .entry b() .reqntid 8, 4, 2;\n{\n\tret;\n}\n",
        "the kernel b gives its work group size with .reqntid and the kernel "
        "a with .maxntid: use the same directive in both", 8 },
      { ".visible .entry a() .reqntid 8, 4, 2;\n{\n\tret;\n}\n"
        ".visible .entry b()\n{\n\tret;\n}\n",
        "the kernel b names no work group size but the kernel a does: add "
        ".reqntid or .maxntid to b, or remove it from a", 8 },
      { ".visible .entry a()\n{\n\tret;\n}\n"
        ".visible .entry b() .maxntid 8, 4, 2;\n{\n\tret;\n}\n",
        "the kernel a names no work group size but the kernel b does: add "
        ".reqntid or .maxntid to a, or remove it from b", 8 },
      { ".visible .entry a() .maxntid 65536, 1, 1;\n{\n\tret;\n}\n",
        "the .maxntid component x (65536) of the kernel a is not between 1 and 65535", 4 },
      { ".visible .entry a() .reqntid 1, 65536, 1;\n{\n\tret;\n}\n",
        "the .reqntid component y (65536) of the kernel a is not between 1 and 65535", 4 },
      { ".visible .entry a() .maxntid 8, 4, 2; .reqntid 16, 4, 2;\n"
        "{\n\tret;\n}\n",
        "the .reqntid component x (16) of the kernel a is larger than its "
        ".maxntid (8; a component that is not given is 1)", 4 },
      { ".visible .entry a() .maxntid 8; .reqntid 8, 2, 1;\n"
        "{\n\tret;\n}\n",
        "the .reqntid component y (2) of the kernel a is larger than its "
        ".maxntid (1; a component that is not given is 1)", 4 },
   };
   void *ctx = ralloc_context(NULL);
   nir_shader *s;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(cases); i++)
      check_error_at(cases[i].msg, cases[i].text, cases[i].msg, cases[i].line);

   s = build_sane(ctx, "two kernels with the same reqntid build",
                  ".visible .entry a() .reqntid 8, 4, 2;\n{\n\tret;\n}\n"
                  ".visible .entry b() .reqntid 8, 4, 2;\n{\n\tret;\n}\n");
   if (s) {
      check(!s->info.workgroup_size_variable && s->info.workgroup_size[0] == 8,
            "kernels that agree give the work group size", "");
   }

   s = build_sane(ctx, "two kernels with the same maxntid build",
                  ".visible .entry a() .maxntid 8, 4, 2;\n{\n\tret;\n}\n"
                  ".visible .entry b() .maxntid 8, 4, 2;\n{\n\tret;\n}\n");
   if (s) {
      check(s->info.workgroup_size_variable &&
            s->info.cs.workgroup_size_hint[0] == 8,
            "kernels that agree on a bound give the bound", "");
   }

   ralloc_free(ctx);
}

/*
 * A size of zero cannot come from the parser, which refuses it; the builder
 * refuses it too, for a tree built by other means.
 */
static void
test_workgroup_zero(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header,
      ".visible .entry a() .maxntid 8, 4, 2; .reqntid 8, 4, 2;\n"
      "{\n\tret;\n}\n");
   struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
   nir_shader *s;

   check(m != NULL, "the module of the zero size test parses", "%s", diag.msg);
   if (m) {
      m->funcs[0].maxntid[1] = 0;
      memset(&diag, 0, sizeof(diag));
      s = ptx_to_nir(ctx, m, &diag);
      check(!s && diag.line == 4 &&
            !strcmp(diag.msg, "the .maxntid component y (0) of the kernel "
                              "a is not between 1 and 65535"),
            "a maxntid of zero is refused", "got '%s' at line %u", diag.msg,
            diag.line);

      m->funcs[0].maxntid[1] = 4;
      m->funcs[0].reqntid[2] = 0;
      memset(&diag, 0, sizeof(diag));
      s = ptx_to_nir(ctx, m, &diag);
      check(!s && diag.line == 4 &&
            !strcmp(diag.msg, "the .reqntid component z (0) of the kernel "
                              "a is not between 1 and 65535"),
            "a reqntid of zero is refused", "got '%s' at line %u", diag.msg,
            diag.line);
   }

   ralloc_free(ctx);
}

void
run_layout(void)
{
   test_layouts();
   test_spaces_and_alignments();
   test_scopes();
   test_workgroup_size();
   test_workgroup_disagreement();
   test_workgroup_zero();
}
