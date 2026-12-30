/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nir/corpus.c: the NIR builder test of libnvptx: the corpus, the errors of the builder and its properties.
 */

#include "nir_test.h"

/* The kernel of the corpus and the file of its reference. */
struct corpus_entry {
   const char *ptx;
   const char *golden;
   const char *name;
};

static const struct corpus_entry corpus[] = {
   { "vector_add.ptx", "golden/vector_add.nir", "vector_add" },
   { "saxpy.ptx", "golden/saxpy.nir", "saxpy" },
   { "reduce_part.ptx", "golden/reduce_part.nir", "reduce_part" },
};

/*
 * A kernel of the corpus: the program reads it, builds the NIR, checks that
 * the NIR is valid and compares it with the reference file.
 */
static void
test_corpus(void)
{
   unsigned i;

   /* The reference files go in a directory of their own. */
   if (getenv("PTX_NIR_TEST_UPDATE"))
      mkdir("golden", 0777);

   for (i = 0; i < ARRAY_SIZE(corpus); i++) {
      const struct corpus_entry *entry = &corpus[i];
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      struct ptx_module *m;
      struct nir_shader *shader;
      char *text, *golden;
      size_t len = 0, golden_len = 0;
      char name[128];

      snprintf(name, sizeof(name), "the kernel %s builds", entry->name);

      m = parse_file(ctx, entry->ptx, &diag);
      if (!m) {
         check(false, name, "%s at %u:%u", diag.msg, diag.line, diag.col);
         ralloc_free(ctx);
         continue;
      }
      check(true, name, "");

      snprintf(name, sizeof(name), "the kernel %s is built", entry->name);
      shader = ptx_to_nir(ctx, m, &diag);
      check(shader != NULL, name, "%s at %u:%u", diag.msg, diag.line,
            diag.col);
      if (!shader) {
         ralloc_free(ctx);
         continue;
      }

      snprintf(name, sizeof(name), "the kernel %s is a compute shader",
               entry->name);
      check(shader->info.stage == MESA_SHADER_COMPUTE, name, "");

      snprintf(name, sizeof(name), "the kernel %s has one entry point",
               entry->name);
      {
         unsigned entries = 0;

         nir_foreach_function(func, shader) {
            if (func->is_entrypoint)
               entries++;
         }
         check(entries == 1, name, "got %u entry points", entries);
      }

      /*
       * The NIR must be valid.  nir_validate_shader aborts the program when
       * it is not, but it compiles away under NDEBUG, so the test also
       * checks what it can on its own.
       */
      snprintf(name, sizeof(name), "the NIR of the kernel %s is valid",
               entry->name);
      nir_validate_shader(shader, entry->name);
      {
         const char *defect = shader_defect(shader);

         check(defect == NULL, name, "%s", defect ? defect : "");
      }

      text = print_shader(shader, &len);
      golden = read_file(entry->golden, &golden_len);

      snprintf(name, sizeof(name), "the NIR of the kernel %s is the reference",
               entry->name);
      if (golden && len == golden_len && memcmp(text, golden, len) == 0) {
         check(true, name, "");
      } else if (getenv("PTX_NIR_TEST_UPDATE")) {
         /* The update mode writes the file: that is what it is for. */
         check(write_file(entry->golden, text, len), name,
               "the reference file %s cannot be written", entry->golden);
      } else if (!golden) {
         check(false, name, "the reference file %s is missing", entry->golden);
      } else {
         check(false, name, "the NIR differs from the reference file %s",
               entry->golden);
      }

      free(golden);
      free(text);
      ralloc_free(ctx);
   }
}

/*
 * The constructs that the builder does not take yet are refused with a
 * message that names them.
 */
static void
test_errors(void)
{
   check_error("error: an instruction the builder does not lower",
               ".visible .entry k()\n{\n\tfoo.bar %r1;\n\tret;\n}\n",
               "the instruction foo is not supported yet");

   check_error("error: a call of a function that is not there",
               ".visible .entry k()\n{\n\tcall.uni f, ();\n\tret;\n}\n",
               "the function f is not defined in the module");

   check_error("error: a register that is not declared",
               ".visible .entry k()\n{\n\tmov.u32 %r1, %r2;\n\tret;\n}\n",
               "the register %r2 is not declared");

   check_error("error: a label that is not defined",
               ".visible .entry k()\n{\n\tbra $Lnowhere;\n\tret;\n}\n",
               "the label $Lnowhere is not defined");

   check_error("error: a symbol that is not declared",
               ".visible .entry k()\n{\n\t.reg .b64 %rd<2>;\n"
               "\tmov.b64 %rd1, nowhere;\n\tret;\n}\n",
               "the symbol nowhere is not declared");

   check_error("error: a vector operand",
               ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
               "\tmov.v2.b32 %r1, {%r1, %r2};\n\tret;\n}\n",
               "the vector-qualified mov.v2 is not supported; split it into scalar "
               "moves, or write mov.b32 {a, b}, r to unpack and mov.b32 r, "
               "{a, b} to pack");

   check_error("error: a vector destination",
               ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
               "\tmov.v2.b32 {%r1, %r2}, {%r1, %r2};\n\tret;\n}\n",
               "the vector-qualified mov.v2 is not supported; split it into scalar "
               "moves, or write mov.b32 {a, b}, r to unpack and mov.b32 r, "
               "{a, b} to pack");

   check_error("error: a 32-bit address space",
               ".version 9.0\n.target sm_120\n.address_size 32\n"
               ".visible .entry k()\n{\n\tret;\n}\n",
               "the address size 32 is not supported yet");

   check_error("error: a special register that is not supported",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\tmov.u32 %r1, %nsmid;\n\tret;\n}\n",
               "the special register %nsmid is not supported yet");

   check_error("error: a fourth component of the work group index",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\tmov.u32 %r1, %ctaid.w;\n\tret;\n}\n",
               "the special register %ctaid.w does not exist");

   check_error("error: a fourth component of the work group size",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\tmov.u32 %r1, %ntid.w;\n\tret;\n}\n",
               "the special register %ntid.w does not exist");

   check_error("error: a fourth component of the grid size",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\tmov.u32 %r1, %nctaid.w;\n\tret;\n}\n",
               "the special register %nctaid.w does not exist");

   check_error("error: setp with a comparison that is unknown",
               ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n\t.reg .pred %p<2>;\n"
               "\tsetp.zz.u32 %p1, %r1, %r2;\n\tret;\n}\n",
               "the comparison zz does not exist");

   check_error("error: setp that names only a type",
               ".visible .entry k()\n{\n\t.reg .b32 %r<3>;\n\t.reg .pred %p<2>;\n"
               "\tsetp.u32 %p1, %r1, %r2;\n\tret;\n}\n",
               "the instruction setp does not name its comparison");
}

/* The builder refuses a missing module instead of reading it. */
static void
test_null_module(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct nir_shader *shader;

   memset(&diag, 0, sizeof(diag));
   shader = ptx_to_nir(ctx, NULL, &diag);
   check(shader == NULL && strcmp(diag.msg, "there is no module to build") == 0,
         "error: no module", "got '%s'", shader ? "a shader" : diag.msg);

   shader = ptx_to_nir(ctx, NULL, NULL);
   check(shader == NULL, "error: no module and no diagnostic", "");

   ralloc_free(ctx);
}

/* The thread index has a w component; the other system values do not. */
static void
test_sreg_components(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   static const char text[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n"
      "\tmov.u32 %r0, %tid.x;\n\tmov.u32 %r1, %tid.w;\n"
      "\tmov.u32 %r2, %ctaid.z;\n\tmov.u32 %r3, %ntid.y;\n"
      "\tmov.u32 %r4, %nctaid.x;\n\tret;\n}\n";
   struct nir_shader *shader;

   memset(&diag, 0, sizeof(diag));
   shader = build_text(ctx, text, &diag);
   check(shader != NULL, "the components in range build", "%s at %u:%u",
         diag.msg, diag.line, diag.col);

   ralloc_free(ctx);
}

/*
 * A kernel that is built must have the properties the builder promises: a
 * compute stage, an entry point and the work group the module asks for.
 */
static void
test_properties(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   static const char text[] =
      ".version 9.0\n"
      ".target sm_120\n"
      ".address_size 64\n"
      ".visible .entry k(.param .u32 n) .reqntid 64, 2, 1;\n"
      "{\n"
      "\t.reg .b32 %r<2>;\n"
      "\tld.param.b32 %r1, [n];\n"
      "\tmov.u32 %r0, %tid.x;\n"
      "\tret;\n"
      "}\n";
   struct nir_shader *shader;

   memset(&diag, 0, sizeof(diag));
   shader = build_text(ctx, text, &diag);

   check(shader != NULL, "a kernel with a work group builds", "%s at %u:%u",
         diag.msg, diag.line, diag.col);
   if (shader) {
      check(shader->info.stage == MESA_SHADER_COMPUTE,
            "the kernel is a compute shader", "");
      check(shader->info.workgroup_size[0] == 64 &&
            shader->info.workgroup_size[1] == 2 &&
            shader->info.workgroup_size[2] == 1,
            "the work group of the kernel is the one the module asks for",
            "got %u %u %u", shader->info.workgroup_size[0],
            shader->info.workgroup_size[1], shader->info.workgroup_size[2]);
   }

   ralloc_free(ctx);
}

void
run_corpus(void)
{
   test_corpus();
   test_errors();
   test_null_module();
   test_sreg_components();
   test_properties();
}
