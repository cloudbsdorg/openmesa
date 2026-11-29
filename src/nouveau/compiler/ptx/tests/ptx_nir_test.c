/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir_test: the NIR builder test of libnvptx, the PTX front end of native
 * CUDA (CloudBSD fork, Track #2426).
 *
 * A plain C program: no gtest, one line per check, exit status 1 when
 * anything failed.
 *
 * The corpus of the test is the PTX of a few kernels: the program reads
 * each of them, builds the NIR, checks that the NIR is valid and compares
 * the NIR that nir_print writes with the reference file that goes with the
 * kernel.
 *
 * The reference files are written when the environment holds
 * PTX_NIR_TEST_UPDATE=1.  Without it, a kernel whose reference file is
 * missing or different fails the test.
 */

#include "ptx.h"
#include "ptx_nir.h"
#include "ptx_test_util.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "nir.h"
#include "util/macros.h"
#include "util/memstream.h"
#include "util/ralloc.h"

/* Print a shader into a memory stream and hand back its text. */
static char *
print_shader(nir_shader *shader, size_t *len_out)
{
   struct u_memstream mem;
   char *buf = NULL;
   size_t len = 0;

   u_memstream_open(&mem, &buf, &len);
   nir_print_shader(shader, u_memstream_get(&mem));
   u_memstream_close(&mem);

   *len_out = len;
   return buf;
}

/* The NIR of a module of text. */
static struct nir_shader *
build_text(void *ctx, const char *text, struct ptx_diag *diag)
{
   struct ptx_module *m;

   m = ptx_parse(ctx, text, strlen(text), diag);
   if (!m)
      return NULL;

   return ptx_to_nir(ctx, m, diag);
}

static const char *shader_defect(nir_shader *shader);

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

/* The header of a module of the tests. */
static const char test_header[] =
   ".version 9.0\n"
   ".target sm_120\n"
   ".address_size 64\n";

/* Check that a module of text is refused with the message. */
static void
check_error(const char *name, const char *body, const char *msg)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct nir_shader *shader;

   memset(&diag, 0, sizeof(diag));
   shader = build_text(ctx, text, &diag);

   check(shader == NULL && strcmp(diag.msg, msg) == 0, name,
         "expected '%s', got '%s'", msg, shader ? "a shader" : diag.msg);

   ralloc_free(ctx);
}

/* Check that a module of text is refused with the message at the line. */
static void
check_error_at(const char *name, const char *body, const char *msg,
               unsigned line)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   struct nir_shader *shader;

   memset(&diag, 0, sizeof(diag));
   shader = build_text(ctx, text, &diag);

   check(shader == NULL && strcmp(diag.msg, msg) == 0 && diag.line == line,
         name, "expected '%s' at line %u, got '%s' at line %u", msg, line,
         shader ? "a shader" : diag.msg, diag.line);

   ralloc_free(ctx);
}

/*
 * The constructs that the builder does not take yet are refused with a
 * message that names them.
 */
static void
test_errors(void)
{
   check_error("error: a vote",
               ".visible .entry k()\n{\n\tvote.sync.all.pred %p1, %p2, -1;\n\tret;\n}\n",
               "the instruction vote is not supported yet");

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
               "the operand of the instruction is not supported yet");

   check_error("error: a vector destination",
               ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n"
               "\tmov.v2.b32 {%r1, %r2}, {%r1, %r2};\n\tret;\n}\n",
               "the first operand of the instruction mov is not a register");

   check_error("error: a 32-bit address space",
               ".version 9.0\n.target sm_120\n.address_size 32\n"
               ".visible .entry k()\n{\n\tret;\n}\n",
               "the address size 32 is not supported yet");

   check_error("error: a special register that is not supported",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\tmov.u32 %r1, %smid;\n\tret;\n}\n",
               "the special register %smid is not supported yet");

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

/* The NIR of a module made of the header and a body; NULL when refused. */
static struct nir_shader *
build_body(void *ctx, const char *body, struct ptx_diag *diag)
{
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);

   memset(diag, 0, sizeof(*diag));
   return build_text(ctx, text, diag);
}

/* How many ALU instructions of the operation does the shader hold? */
static unsigned
count_alu(nir_shader *shader, nir_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               n++;
         }
      }
   }

   return n;
}

/* How many intrinsics of the kind does the shader hold? */
static unsigned
count_intrinsic(nir_shader *shader, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

/* The block of the first ALU instruction of the operation, or NULL. */
static nir_block *
block_of_alu(nir_shader *shader, nir_op op)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               return block;
         }
      }
   }

   return NULL;
}

/* Is the block reached only through a conditional jump? */
static bool
is_conditional(nir_block *block)
{
   bool all = block != nir_start_block(nir_cf_node_get_function(&block->cf_node));
   unsigned n = 0;

   util_dynarray_foreach(&block->predecessors, nir_block *, entry) {
      const nir_block *pred = *entry;

      n++;
      if (!pred->successors[0] || !pred->successors[1])
         all = false;
   }

   return all && n > 0;
}

/*
 * What nir_validate_shader checks but compiles away under NDEBUG, and what
 * it does not check at all: a swizzle inside its source, a jump at the end
 * of every block and an index as wide as the address it is made from.
 * Returns NULL when the shader is sane, the first thing that is not else.
 */
static const char *
shader_defect(nir_shader *shader)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         if (!nir_block_ends_in_jump(block))
            return "a block does not end with a jump";

         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_deref) {
               nir_deref_instr *d = nir_instr_as_deref(instr);

               if (d->deref_type == nir_deref_type_array &&
                   d->arr.index.ssa->bit_size != 64)
                  return "an index is narrower than an address";
            }
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            for (unsigned s = 0; s < nir_op_infos[alu->op].num_inputs; s++) {
               unsigned n = alu->src[s].src.ssa->num_components;

               for (unsigned c = 0; c < alu->def.num_components; c++) {
                  if (alu->src[s].swizzle[c] >= n)
                     return "a swizzle reads a channel that is not there";
               }
            }
         }
      }
   }

   return NULL;
}

/* Build a body that must be accepted and sane, and hand back the shader. */
static nir_shader *
build_sane(void *ctx, const char *name, const char *body)
{
   struct ptx_diag diag;
   nir_shader *shader = build_body(ctx, body, &diag);
   const char *defect;

   check(shader != NULL, name, "%s at %u:%u", diag.msg, diag.line, diag.col);
   if (!shader)
      return NULL;

   defect = shader_defect(shader);
   check(defect == NULL, name, "%s", defect ? defect : "");
   return shader;
}

/* The shader keeps the pointer to its options: they must outlive the call. */
static nir_shader *
build_for_options(void *ctx, struct ptx_diag *diag)
{
   return build_body(ctx, ".visible .entry k()\n{\n\tret;\n}\n", diag);
}

static void
test_options_outlive_build(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *shader = build_for_options(ctx, &diag);
   char here;
   uintptr_t opts, frame = (uintptr_t)&here;

   check(shader != NULL, "options: the shader builds", "%s", diag.msg);
   if (shader) {
      opts = (uintptr_t)shader->options;
      check(opts != 0 && (opts + (1u << 20) < frame || opts > frame + (1u << 20)),
            "options: the options of the shader are not on the stack", "");
   }

   ralloc_free(ctx);
}

/*
 * A scope inside the body: the flat list must hold the statements of it.
 * The count is large so that a list sized by the top-level statements only
 * (one, here) runs far past its end and takes the program down with it.
 */
#define NESTED_STMTS 60000

static void
test_nested_scopes(void)
{
   void *ctx = ralloc_context(NULL);
   char *body = ralloc_strdup(ctx, ".visible .entry k()\n{\n\t.reg .b32 %r<4>;\n");
   nir_shader *shader;
   unsigned i;

   ralloc_strcat(&body, "\t{\n\t\t{\n");
   for (i = 0; i < NESTED_STMTS; i++)
      ralloc_strcat(&body, "\t\t\tmov.u32 %r1, 7;\n");
   ralloc_strcat(&body, "\t\t}\n\t}\n\tret;\n}\n");

   shader = build_sane(ctx, "nested scopes: many statements build", body);
   if (shader) {
      check(count_intrinsic(shader, nir_intrinsic_store_deref) == NESTED_STMTS,
            "nested scopes: every statement is lowered", "got %u",
            count_intrinsic(shader, nir_intrinsic_store_deref));
   }

   ralloc_free(ctx);
}

/* The start of the kernels of the guard tests: %p1 holds "tid.x is 0". */
static const char guard_head[] =
   ".visible .entry k(.param .u64 p)\n{\n"
   "\t.reg .pred %p<3>;\n\t.reg .b32 %r<4>;\n\t.reg .b64 %rd<3>;\n"
   "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %tid.x;\n"
   "\tsetp.eq.u32 %p1, %r1, 0;\n";

/* A kernel of the guard tests with one more instruction. */
static nir_shader *
build_guard(void *ctx, const char *name, const char *ins)
{
   return build_sane(ctx, name,
                     ralloc_asprintf(ctx, "%s\t%s\n\tret;\n}\n", guard_head, ins));
}

/* Count the stores to the global space and how many are conditional. */
static void
count_global_stores(nir_shader *shader, unsigned *stores, unsigned *cond)
{
   *stores = *cond = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;
            nir_variable *var;

            if (instr->type != nir_instr_type_intrinsic)
               continue;
            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;

            var = nir_deref_instr_get_variable(nir_src_as_deref(intr->src[0]));
            if (!var || strcmp(var->name, "global"))
               continue;

            (*stores)++;
            if (is_conditional(block))
               (*cond)++;
         }
      }
   }
}

/* How many blocks of the shader end with a return? */
static unsigned
count_return_blocks(nir_shader *shader)
{
   unsigned returns = 0;

   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_instr *last = nir_block_last_instr(block);

         if (last && last->type == nir_instr_type_jump &&
             nir_instr_as_jump(last)->type == nir_jump_return)
            returns++;
      }
   }

   return returns;
}

static void
test_guarded_store_and_add(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *shader;
   unsigned stores, cond;
   nir_block *b;

   shader = build_guard(ctx, "guard: a guarded st builds",
                        "@%p1 st.global.u32 [%rd1], %r1;");
   if (shader) {
      count_global_stores(shader, &stores, &cond);
      check(stores == 1 && cond == 1,
            "guard: the guarded st runs only when the predicate holds",
            "%u global stores, %u conditional", stores, cond);
   }

   shader = build_guard(ctx, "guard: a negated guarded add builds",
                        "@!%p1 add.u32 %r2, %r1, %r1;");
   if (shader) {
      b = block_of_alu(shader, nir_op_iadd);
      check(b && is_conditional(b), "guard: the guarded add is conditional", "");
   }

   ralloc_free(ctx);
}

static void
test_guarded_jumps(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *shader;
   unsigned two = 0;

   shader = build_guard(ctx, "guard: a guarded ret builds",
                        "@%p1 ret;\n\tmov.u32 %r2, 5;");
   if (shader) {
      check(count_return_blocks(shader) >= 2,
            "guard: the guarded ret leaves a path that continues", "%u",
            count_return_blocks(shader));
   }

   /* a guarded bra then a declaration then a label keeps its fall-through */
   shader = build_body(ctx,
      ".visible .entry k()\n{\n\t.reg .pred %p<2>;\n\t.reg .b32 %r<3>;\n"
      "\tsetp.eq.u32 %p1, %r1, 0;\n\t@%p1 bra $L1;\n\t.reg .b32 %q<2>;\n"
      "$L1:\n\tmov.u32 %r1, 1;\n\tret;\n}\n", &diag);
   check(shader != NULL, "guard: bra, a declaration and a label build",
         "%s", diag.msg);
   if (shader) {
      const char *defect = shader_defect(shader);

      check(defect == NULL, "guard: bra, a declaration and a label are sane",
            "%s", defect ? defect : "");

      /* both exits of the guard are reachable: no block is lost */
      nir_foreach_function_impl(impl, shader) {
         nir_foreach_block_unstructured(block, impl) {
            if (block->successors[0] && block->successors[1])
               two++;
         }
      }
      check(two == 1, "guard: the guarded bra has two exits", "%u", two);
   }

   ralloc_free(ctx);
}

static void
test_guards(void)
{
   test_guarded_store_and_add();
   test_guarded_jumps();

   /* the guard names a register: it must exist */
   check_error("error: a guard on a register that is not declared",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\t@%p9 mov.u32 %r1, 1;\n\tret;\n}\n",
               "the register %p9 is not declared");
}

/* A kernel of one instruction. */
static char *
one_insn(void *ctx, const char *head, const char *ins)
{
   return ralloc_asprintf(ctx, "%s\t%s\n\tret;\n}\n", head, ins);
}

/*
 * An instruction and what it must build: the operation that must appear n
 * times and one that must not appear (other_n counts how many do).
 */
struct sem_case {
   const char *ins;
   nir_op op;
   unsigned n;
   nir_op other;
   unsigned other_n;
};

static const struct sem_case sem_cases[] = {
   { "rem.s32 %r1, %r2, %r3;", nir_op_irem, 1, nir_op_imod, 0 },
   { "rem.u32 %r1, %r2, %r3;", nir_op_umod, 1, nir_op_imod, 0 },
   { "div.s32 %r1, %r2, %r3;", nir_op_idiv, 1, nir_op_udiv, 0 },
   { "div.u32 %r1, %r2, %r3;", nir_op_udiv, 1, nir_op_idiv, 0 },
   { "div.approx.f32 %f1, %f2, %f3;", nir_op_fdiv, 1, nir_op_idiv, 0 },
   { "div.full.f32 %f1, %f2, %f3;", nir_op_fdiv, 1, nir_op_idiv, 0 },
   { "mul.hi.s32 %r1, %r2, %r3;", nir_op_imul_high, 1, nir_op_imul, 0 },
   { "mul.hi.u32 %r1, %r2, %r3;", nir_op_umul_high, 1, nir_op_imul, 0 },
   { "mul.hi.u64 %rd1, %rd2, %rd3;", nir_op_umul_high, 1, nir_op_imul, 0 },
   { "mul.lo.s32 %r1, %r2, %r3;", nir_op_imul, 1, nir_op_imul_high, 0 },
   { "mad.hi.s32 %r1, %r2, %r3, %r4;", nir_op_imul_high, 1, nir_op_iadd, 1 },
   { "cvt.rn.f32.s32 %f1, %r1;", nir_op_i2f32, 1, nir_op_u2f32, 0 },
   { "cvt.u64.u32 %rd1, %r1;", nir_op_u2u64, 1, nir_op_i2i64, 0 },
   { "cvt.s64.s32 %rd1, %r1;", nir_op_i2i64, 1, nir_op_u2u64, 0 },
   { "cvt.rzi.s32.f32 %r1, %f1;", nir_op_f2i32, 1, nir_op_f2u32, 0 },
   { "setp.lt.f32 %p1, %f1, %f2;", nir_op_flt, 1, nir_op_ilt, 0 },
   { "cvta.to.global.u64 %rd1, %rd2;", nir_op_u2u64, 0, nir_op_i2i64, 0 },
};

/* The integer operations follow the PTX ISA. */
static void
test_arith_semantics(void)
{
   static const char head[] =
      ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n\t.reg .b64 %rd<5>;\n"
      "\t.reg .f32 %f<4>;\n\t.reg .pred %p<2>;\n";
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(sem_cases); i++) {
      const struct sem_case *c = &sem_cases[i];
      void *ctx = ralloc_context(NULL);
      nir_shader *s = build_sane(ctx, c->ins, one_insn(ctx, head, c->ins));

      if (s) {
         check(count_alu(s, c->op) == c->n &&
               count_alu(s, c->other) == c->other_n,
               c->ins, "%s x%u, %s x%u", nir_op_infos[c->op].name,
               count_alu(s, c->op), nir_op_infos[c->other].name,
               count_alu(s, c->other));
      }

      ralloc_free(ctx);
   }
}

/* An instruction the builder refuses and the message that says why. */
struct err_case {
   const char *ins;
   const char *msg;
};

#define ERR_HEAD ".visible .entry k()\n{\n\t.reg .b32 %r<5>;\n\t.reg .b64 %rd<5>;\n" \
                 "\t.reg .f32 %f<4>;\n\t.reg .pred %p<2>;\n"

static const struct err_case err_cases[] = {
   { "rem.f32 %f1, %f2, %f3;", "the instruction rem has no form for floats" },
   { "mul.lo.f32 %f1, %f2, %f3;", "the instruction mul with .lo needs an integer type" },
   { "cvt.rzi.f32.f32 %f1, %f2;", "the modifier rzi of the instruction cvt is not supported yet for a float result" },
   { "mul.hi.f32 %f1, %f2, %f3;", "the instruction mul with .hi needs an integer type" },
   { "add.hi.s32 %r1, %r2, %r3;", "the instruction add has no .hi form" },
   { "mul.hi.wide.s32 %rd1, %r2, %r3;", "the instruction mul names both .hi and .wide" },
   { "add.sat.s32 %r1, %r2, %r3;", "the modifier sat of the instruction add is not supported yet" },
   { "add.rz.f32 %f1, %f2, %f3;", "the modifier rz of the instruction add is not supported yet" },
   { "cvt.sat.s32.s64 %r1, %rd1;", "the modifier sat of the instruction cvt is not supported yet" },
   { "cvt %r1, %r2;", "the instruction cvt does not name the type of its result" },
   { "add.s32 %r1, %r2;", "the instruction add takes 3 operands, not 2" },
   { "mad.lo.s32 %r1, %r2, %r3;", "the instruction mad takes 4 operands, not 3" },
   { "add.s32;", "the instruction add takes 3 operands, not 0" },
   { "mov.u32 %r1;", "the instruction mov takes 2 operands, not 1" },
   { "cvt.s32.s64 %r1;", "the instruction cvt takes 2 operands, not 1" },
   { "cvta.to.global.u64 %rd1;", "the instruction cvta takes 2 operands, not 1" },
   { "setp.eq.u32 %p1, %r1;", "the instruction setp takes 3 operands, not 2" },
   { "ld.global.u32 %r1;", "the instruction ld takes 2 operands, not 1" },
   { "bra $L1, $L1;", "the instruction bra takes 1 operand, not 2" },
   { "mov.u32 %tid.x, %r1;", "the first operand of the instruction mov is not a register" },
   { "add.s32 5, %r2, %r3;", "the first operand of the instruction add is not a register" },
   { "ld.u32 %r1, [%rd1];", "the instruction ld does not name the state space it reads" },
   { "st.u32 [%rd1], %r1;", "the instruction st does not name the state space it writes" },
   { "ld.global.u32 %r1, %rd1;", "the instruction ld does not read an address" },
   { "st.global.u32 %rd1, %r1;", "the instruction st does not write an address" },
   { "setp.lo.f32 %p1, %f1, %f2;", "the comparison lo does not exist for floats" },
   { "setp.equ.f32 %p1, %f1, %f2;", "the comparison equ is not supported yet" },
};

/* Operations and modifiers the builder cannot honour are refused. */
static void
test_arith_errors(void)
{
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(err_cases); i++) {
      void *ctx = ralloc_context(NULL);

      check_error(err_cases[i].ins,
                  ralloc_asprintf(ctx, "%s\t%s\n\tret;\n}\n", ERR_HEAD,
                                  err_cases[i].ins),
                  err_cases[i].msg);
      ralloc_free(ctx);
   }

   check_error("error: a type that the builder does not build",
               ".visible .entry k()\n{\n\t.reg .b128 %q<2>;\n\tret;\n}\n",
               "the type of the register %q is not supported yet");
}

/* The special registers: exact names, and %tid.w is the unused zero. */
static void
test_sreg_defects(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   s = build_sane(ctx, "%tid.w stays inside the vector",
      ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
      "\tmov.u32 %r1, %tid.w;\n\tret;\n}\n");
   if (s) {
      check(count_intrinsic(s, nir_intrinsic_load_local_invocation_id) == 0,
            "%tid.w reads no system value", "");
   }

   check_error("error: a special register with a suffix",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\tmov.u32 %r1, %tid.xx;\n\tret;\n}\n",
               "the register %tid.xx is not declared");
   check_error("error: a special register with a longer name",
               ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
               "\tmov.u32 %r1, %tidfoo.x;\n\tret;\n}\n",
               "the register %tidfoo.x is not declared");
   ralloc_free(ctx);
}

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
      "the symbol x is not declared");

   check_error("error: an object declared twice in a nested scope",
      ".visible .entry a()\n{\n"
      "\t{\n\t\t.shared .b8 x[8];\n\t\t.shared .b8 x[8];\n\t}\n\tret;\n}\n",
      "the object x is declared twice");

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
      "the symbol only_a is not declared");

   check_error("error: a parameter of another kernel",
      ".visible .entry a(.param .u64 pa)\n{\n\tret;\n}\n"
      ".visible .entry b()\n{\n\t.reg .b64 %rd<2>;\n"
      "\tld.param.u64 %rd1, [pa];\n\tret;\n}\n",
      "the symbol pa is not declared");

   check_error("error: an object declared twice",
      ".visible .entry a()\n{\n\t.shared .b8 x[8];\n\t.shared .b8 x[8];\n\tret;\n}\n",
      "the object x is declared twice");

   check_error("error: a label defined twice",
      ".visible .entry a()\n{\n$L1:\n\tret;\n$L1:\n\tret;\n}\n",
      "the label $L1 is defined twice");

   check_error("error: a space too large for an array",
      ".visible .entry a()\n{\n\t.shared .b64 big[3000000000];\n\tret;\n}\n",
      "the shared space of 24000000000 bytes is too large for the kernel a: "
      "the limit is 4294967295 bytes");

   check_error_at("error: a space too large carries the line of the kernel",
      ".visible .entry a()\n{\n\t.shared .b64 big[3000000000];\n\tret;\n}\n",
      "the shared space of 24000000000 bytes is too large for the kernel a: "
      "the limit is 4294967295 bytes", 4);

   check_error_at("error: a module space too large carries the line of the object",
      ".shared .b64 big[3000000000];\n"
      ".visible .entry a()\n{\n\tret;\n}\n",
      "the shared space of 24000000000 bytes is too large for the module: "
      "the limit is 4294967295 bytes", 4);

   check_error("error: a local space too large for a function",
      ".func f()\n{\n\t.local .b64 big[3000000000];\n\tret;\n}\n"
      ".visible .entry a()\n{\n\tret;\n}\n",
      "the local space of 24000000000 bytes is too large for the function f: "
      "the limit is 4294967295 bytes");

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
        "the .maxntid size 65536 of the kernel a is not between 1 and 65535", 4 },
      { ".visible .entry a() .reqntid 1, 65536, 1;\n{\n\tret;\n}\n",
        "the .reqntid size 65536 of the kernel a is not between 1 and 65535", 4 },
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
            !strcmp(diag.msg, "the .maxntid size 0 of the kernel a is not "
                              "between 1 and 65535"),
            "a maxntid of zero is refused", "got '%s' at line %u", diag.msg,
            diag.line);

      m->funcs[0].maxntid[1] = 4;
      m->funcs[0].reqntid[2] = 0;
      memset(&diag, 0, sizeof(diag));
      s = ptx_to_nir(ctx, m, &diag);
      check(!s && diag.line == 4 &&
            !strcmp(diag.msg, "the .reqntid size 0 of the kernel a is not "
                              "between 1 and 65535"),
            "a reqntid of zero is refused", "got '%s' at line %u", diag.msg,
            diag.line);
   }

   ralloc_free(ctx);
}


/*
 * The lowering for NAK.  The NIR of a kernel that ptx_nir_lower has
 * lowered is structured, holds no variable of a register and no
 * dereference, and is valid.
 */
static const char *
lowered_defect(nir_shader *shader)
{
   const char *defect = NULL;

   nir_foreach_function_impl(impl, shader) {
      if (!impl->structured)
         return "the function is not structured";

      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_deref)
               return "a dereference is left";
            if (instr->type == nir_instr_type_intrinsic) {
               nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

               if (intr->intrinsic == nir_intrinsic_load_workgroup_size ||
                   intr->intrinsic == nir_intrinsic_load_num_workgroups)
                  return "a launch system value is left";
            }
         }
      }
   }

   nir_foreach_variable_in_shader(var, shader)
      defect = "a variable of a state space is left";

   return defect;
}

/* The lowered NIR of the kernel of a module of text; NULL when refused. */
static nir_shader *
lower_text(void *ctx, const char *text, const char *entry,
           struct ptx_diag *diag)
{
   struct ptx_module *m;

   memset(diag, 0, sizeof(*diag));
   m = ptx_parse(ctx, text, strlen(text), diag);
   if (!m)
      return NULL;

   return ptx_to_nak_nir(ctx, m, entry, NULL, NULL, diag);
}

static void
test_lowering_corpus(void)
{
   static const struct {
      const char *file;
      const char *entry;
   } files[] = {
      { "vector_add.ptx", "_Z4vaddPKfS0_Pfi" },
      { "saxpy.ptx", "_Z5saxpyPfS_fi" },
      { "reduce_part.ptx", "_Z12reduce_partPKfPfi" },
      { "loop_sum.ptx", "loop_sum" },
      { "shared_local.ptx", "shared_local" },
      { "reduce_sum.ptx", "_Z10reduce_sumPKfPfi" },
      { "reduce_sum.ptx", "_Z14reduce_max_i32PKiPii" },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(files); i++) {
      void *ctx = ralloc_context(NULL);
      struct ptx_diag diag;
      struct ptx_module *m = parse_file(ctx, files[i].file, &diag);
      nir_shader *shader;
      char name[160];

      snprintf(name, sizeof(name), "lower: %s lowers", files[i].file);
      shader = m ? ptx_to_nak_nir(ctx, m, files[i].entry, NULL, NULL, &diag) : NULL;
      check(shader != NULL, name, "%s", diag.msg);
      if (shader) {
         const char *defect = lowered_defect(shader);

         snprintf(name, sizeof(name), "lower: %s is structured SSA for NAK",
                  files[i].file);
         check(defect == NULL, name, "%s", defect ? defect : "");
      }
      ralloc_free(ctx);
   }
}

static void
test_lowering_loop(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_file(ctx, "loop_sum.ptx", &diag);
   nir_shader *shader = m ? ptx_to_nak_nir(ctx, m, "loop_sum", NULL, NULL, &diag) : NULL;
   unsigned loops = 0, phis = 0;

   if (shader) {
      nir_foreach_function_impl(impl, shader) {
         nir_foreach_block(block, impl) {
            if (nir_block_cf_tree_next(block) &&
                block->cf_node.parent->type == nir_cf_node_loop &&
                block == nir_loop_first_block(
                            nir_cf_node_as_loop(block->cf_node.parent)))
               loops++;
            nir_foreach_phi(phi, block)
               phis++;
         }
      }
   }
   check(loops == 1, "lower: the backward branch is one loop", "got %u", loops);
   check(phis >= 2, "lower: the loop carries its registers in phis", "got %u",
         phis);
   ralloc_free(ctx);
}

static void
test_lowering_memory(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_file(ctx, "shared_local.ptx", &diag);
   nir_shader *shader = m ? ptx_to_nak_nir(ctx, m, "shared_local", NULL, NULL, &diag) : NULL;

   check(shader != NULL, "lower: the memory kernel lowers", "%s", diag.msg);
   if (shader) {
      check(shader->info.shared_size == 256, "lower: the shared size is 256",
            "got %u", shader->info.shared_size);
      check(shader->scratch_size == 16, "lower: the scratch size is 16",
            "got %u", shader->scratch_size);
      check(count_intrinsic(shader, nir_intrinsic_load_shared) == 1 &&
               count_intrinsic(shader, nir_intrinsic_store_shared) == 1 &&
               count_intrinsic(shader, nir_intrinsic_load_scratch) == 1 &&
               count_intrinsic(shader, nir_intrinsic_store_scratch) == 1 &&
               count_intrinsic(shader, nir_intrinsic_store_global) == 1 &&
               count_intrinsic(shader, nir_intrinsic_ldc_nv) == 1,
            "lower: every space has its own operation", "");
   }
   ralloc_free(ctx);
}

/* A kernel with a fixed block reads %ntid as a constant. */
static void
test_lowering_launch_values(void)
{
   static const char fixed[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k(.param .u64 p) .reqntid 64, 2, 1;\n{\n"
      "\t.reg .b32 %r<3>;\n\t.reg .b64 %rd<2>;\n"
      "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %ntid.y;\n"
      "\tmov.u32 %r2, %nctaid.x;\n\tadd.u32 %r1, %r1, %r2;\n"
      "\tst.global.u32 [%rd1], %r1;\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *shader = lower_text(ctx, fixed, "k", &diag);

   check(shader != NULL, "lower: a fixed block lowers", "%s", diag.msg);
   if (shader) {
      /* The parameter and the grid (three values) come from the buffer; the
       * block is a constant.
       */
      check(count_intrinsic(shader, nir_intrinsic_ldc_nv) == 4,
            "lower: a fixed block is a constant", "got %u reads",
            count_intrinsic(shader, nir_intrinsic_ldc_nv));
   }

   /* A block that is set at launch is read from the buffer as well. */
   shader = lower_text(ctx, ".version 9.0\n.target sm_120\n.address_size 64\n"
                       ".visible .entry k(.param .u64 p)\n{\n"
                       "\t.reg .b32 %r<3>;\n\t.reg .b64 %rd<2>;\n"
                       "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %ntid.y;\n"
                       "\tmov.u32 %r2, %nctaid.x;\n\tadd.u32 %r1, %r1, %r2;\n"
                       "\tst.global.u32 [%rd1], %r1;\n\tret;\n}\n",
                       "k", &diag);
   check(shader != NULL && count_intrinsic(shader, nir_intrinsic_ldc_nv) == 7,
         "lower: a block set at launch is read from the buffer",
         "got %u reads", shader ? count_intrinsic(shader, nir_intrinsic_ldc_nv) : 0);
   ralloc_free(ctx);
}

static void
check_lower_error(const char *name, const char *body, const char *entry,
                  const char *msg)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   nir_shader *shader = lower_text(ctx, text, entry, &diag);

   check(shader == NULL && strstr(diag.msg, msg) != NULL, name,
         "expected '%s', got '%s'", msg, shader ? "a shader" : diag.msg);
   ralloc_free(ctx);
}

static void
test_lowering_errors(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   nir_shader *shader;

   check_lower_error("lower error: a store to a parameter",
                     ".visible .entry k(.param .u32 p)\n{\n\t.reg .b32 %r<2>;\n"
                     "\tmov.u32 %r1, 1;\n\tst.param.u32 [p], %r1;\n\tret;\n}\n",
                     "k",
                     "a store to the parameter space is not supported yet");

   check_lower_error("lower error: parameters beyond the buffer",
                     ".visible .entry k(.param .align 1 .b8 p[40000])\n{\n"
                     "\tret;\n}\n",
                     "k", "the parameters of the kernel k weigh 40000 bytes");

   check_lower_error("lower error: parameters at the limit are taken",
                     ".visible .entry k(.param .align 1 .b8 p[32765])\n{\n"
                     "\tret;\n}\n",
                     "k", "weigh 32765 bytes: the limit is 32764");

   check_lower_error("lower error: a kernel that is not in the module",
                     ".visible .entry k()\n{\n\tret;\n}\n", "nothing",
                     "the module has no kernel named nothing");

   check_lower_error("lower error: a builder error comes through",
                     ".visible .entry k()\n{\n\tvote.sync.all.pred %p1, %p2, -1;\n\tret;\n}\n", "k",
                     "the instruction vote is not supported yet");

   /* A shader of two kernels is not what the lowering takes. */
   m = ptx_parse(ctx,
                 ".version 9.0\n.target sm_120\n.address_size 64\n"
                 ".visible .entry a()\n{\n\tret;\n}\n"
                 ".visible .entry b()\n{\n\tret;\n}\n",
                 strlen(".version 9.0\n.target sm_120\n.address_size 64\n"
                        ".visible .entry a()\n{\n\tret;\n}\n"
                        ".visible .entry b()\n{\n\tret;\n}\n"),
                 &diag);
   shader = m ? ptx_to_nir(ctx, m, &diag) : NULL;
   check(shader != NULL && !ptx_nir_lower(shader, &diag) &&
            strstr(diag.msg, "the shader holds 2 kernels") != NULL,
         "lower error: two kernels", "got '%s'", diag.msg);
   check(shader != NULL && !ptx_nir_lower(shader, NULL),
         "lower error: two kernels without a diagnostic", "");

   /* One kernel of two builds alone, and with its own sizes. */
   shader = lower_text(ctx,
                       ".version 9.0\n.target sm_120\n.address_size 64\n"
                       ".visible .entry a()\n{\n\t.shared .b8 x[64];\n\tret;\n}\n"
                       ".visible .entry b()\n{\n\t.shared .b8 y[128];\n\tret;\n}\n",
                       "b", &diag);
   check(shader != NULL && shader->info.shared_size == 128,
         "lower: one kernel of two has its own shared size", "got %u",
         shader ? shader->info.shared_size : 0);

   /* Code after a jump nothing enters does not break the structure. */
   shader = lower_text(ctx,
                       ".version 9.0\n.target sm_120\n.address_size 64\n"
                       ".visible .entry k()\n{\n\t.reg .b32 %r<2>;\n"
                       "\tbra $L1;\n\tmov.u32 %r1, 1;\n$L1:\n\tret;\n"
                       "\tmov.u32 %r1, 2;\n}\n",
                       "k", &diag);
   check(shader != NULL && lowered_defect(shader) == NULL,
         "lower: unreachable code is dropped", "%s", diag.msg);

   ralloc_free(ctx);
}

/* The corpus writer reports a file it cannot write. */
static void
test_write_file_failure(void)
{
   check(!write_file("no-such-directory/x.nir", "x", 1),
         "write_file reports a path that cannot be opened", "");
}

int
main(void)
{
   /* A crash must not eat the lines of the checks that ran before it. */
   setvbuf(stdout, NULL, _IOLBF, 0);

   /* The types of the variables of the shader live in the cache of the
    * types of GLSL, so the cache is held while the program runs.
    */
   glsl_type_singleton_init_or_ref();

   static void (*const tests[])(void) = {
      test_corpus,
      test_errors,
      test_null_module,
      test_sreg_components,
      test_properties,
      test_options_outlive_build,
      test_nested_scopes,
      test_guards,
      test_arith_semantics,
      test_arith_errors,
      test_sreg_defects,
      test_layouts,
      test_scopes,
      test_workgroup_size,
      test_workgroup_disagreement,
      test_workgroup_zero,
      test_lowering_corpus,
      test_lowering_loop,
      test_lowering_memory,
      test_lowering_launch_values,
      test_lowering_errors,
      test_write_file_failure,
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(tests); i++)
      tests[i]();

   printf("%u checks passed, %u failed\n", ok_count, bad_count);

   glsl_type_singleton_decref();

   return bad_count == 0 ? 0 : 1;
}
