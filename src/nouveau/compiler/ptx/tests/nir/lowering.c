/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nir/lowering.c: the NIR builder test of libnvptx: the lowering for NAK, its errors and the depth of calls.
 */

#include "nir_test.h"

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
nir_shader *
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
   unsigned offsets[16];
   unsigned n;

   check(shader != NULL, "lower: a fixed block lowers", "%s", diag.msg);
   if (shader) {
      /* The parameter and the grid (three values) come from the buffer; the
       * block is a constant, so the block size is not read.
       */
      n = ldc_offsets(shader, offsets, ARRAY_SIZE(offsets));
      check(read_offset(offsets, n, PTX_CBUF_PARAMS) &&
               read_offset(offsets, n, PTX_CBUF_NCTAID) &&
               read_offset(offsets, n, PTX_CBUF_NCTAID + 4) &&
               read_offset(offsets, n, PTX_CBUF_NCTAID + 8),
            "lower: a fixed block reads the parameter and the grid", "%u",
            n);
      check(!read_offset(offsets, n, PTX_CBUF_NTID) &&
               !read_offset(offsets, n, PTX_CBUF_NTID + 4) &&
               !read_offset(offsets, n, PTX_CBUF_NTID + 8),
            "lower: a fixed block is a constant", "%u", n);
   }

   /* A block that is set at launch is read from the buffer as well. */
   shader = lower_text(ctx, ".version 9.0\n.target sm_120\n.address_size 64\n"
                       ".visible .entry k(.param .u64 p)\n{\n"
                       "\t.reg .b32 %r<3>;\n\t.reg .b64 %rd<2>;\n"
                       "\tld.param.u64 %rd1, [p];\n\tmov.u32 %r1, %ntid.y;\n"
                       "\tmov.u32 %r2, %nctaid.x;\n\tadd.u32 %r1, %r1, %r2;\n"
                       "\tst.global.u32 [%rd1], %r1;\n\tret;\n}\n",
                       "k", &diag);
   n = shader ? ldc_offsets(shader, offsets, ARRAY_SIZE(offsets)) : 0;
   check(shader != NULL &&
             read_offset(offsets, n, PTX_CBUF_NTID) &&
             read_offset(offsets, n, PTX_CBUF_NTID + 4) &&
             read_offset(offsets, n, PTX_CBUF_NTID + 8),
         "lower: a block set at launch is read from the buffer",
         "got %u reads", n);
   ralloc_free(ctx);
}

static void
check_lower_error_at(const char *name, const char *body, const char *entry,
                     const char *msg, unsigned line)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text = ralloc_asprintf(ctx, "%s%s", test_header, body);
   nir_shader *shader = lower_text(ctx, text, entry, &diag);

   check(shader == NULL && strstr(diag.msg, msg) != NULL, name,
         "expected '%s', got '%s'", msg, shader ? "a shader" : diag.msg);
   check(shader == NULL && diag.line == line, name,
         "expected the line %u, got %u", line, diag.line);
   /* The builder reports the line of the statement, not the column of a
    * word in it: the column is always 1.
    */
   check(shader == NULL && diag.col == 1, name, "expected the column 1, got %u",
         diag.col);
   ralloc_free(ctx);
}

static void
check_lower_error(const char *name, const char *body, const char *entry,
                  const char *msg)
{
   check_lower_error_at(name, body, entry, msg, 0);
}

static void
test_lowering_errors(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m;
   nir_shader *shader;

   check_lower_error_at("lower error: a store to a parameter",
                     ".visible .entry k(.param .u32 p)\n{\n\t.reg .b32 %r<2>;\n"
                     "\tmov.u32 %r1, 1;\n\tst.param.u32 [p], %r1;\n\tret;\n}\n",
                     "k",
                     "a store to the parameter space is not supported yet", 8);

   check_lower_error_at("lower error: parameters beyond the buffer",
                     ".visible .entry k(.param .align 1 .b8 p[40000])\n{\n"
                     "\tret;\n}\n",
                     "k", "the parameters of the kernel k weigh 40000 bytes", 4);

   check_lower_error_at("lower error: parameters at the limit are taken",
                     ".visible .entry k(.param .align 1 .b8 p[32765])\n{\n"
                     "\tret;\n}\n",
                     "k", "weigh 32765 bytes: the limit is 32764", 4);

   check_lower_error_at("lower error: a kernel that is not in the module",
                     ".visible .entry k()\n{\n\tret;\n}\n", "nothing",
                     "the module has no kernel named nothing", 4);

   check_lower_error_at("lower error: a builder error comes through",
                     ".visible .entry k()\n{\n\tvote.sync.all.pred %p1, %p2, -1;\n\tret;\n}\n", "k",
                     "the instruction vote is not supported yet", 6);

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
   check(shader != NULL && !ptx_nir_lower(shader, m, &diag) &&
            strstr(diag.msg, "the shader holds 2 kernels") != NULL,
         "lower error: two kernels", "got '%s'", diag.msg);
   check(shader != NULL && !ptx_nir_lower(shader, NULL, NULL),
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

/*
 * The walk of the calls is bounded in depth: the calls may not be nested
 * deeper than the inlining of the calls allows.  A chain of functions that
 * calls itself is refused with the limit.
 */
static void
test_call_depth(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   char *text;
   unsigned i, n = 70;

   /* f0 calls f1, f1 calls f2, and the kernel calls f0. */
   text = ralloc_strdup(ctx, test_header);
   for (i = 0; i < n; i++)
      text = ralloc_asprintf(ctx, "%s.func f%u()\n{\n\tcall.uni f%u, ();\n"
                             "\tret;\n}\n", text, i, i + 1);
   text = ralloc_asprintf(ctx, "%s.visible .entry k()\n{\n\tcall.uni f0, ();\n"
                         "\tret;\n}\n", text);

   memset(&diag, 0, sizeof(diag));
   check(ptx_to_nir(ctx, NULL, &diag) == NULL, "a null module is refused", "");

   {
      struct ptx_module *m = ptx_parse(ctx, text, strlen(text), &diag);
      nir_shader *s = m ? ptx_to_nir(ctx, m, &diag) : NULL;

      check(s == NULL && strstr(diag.msg, "is nested too deep: the limit is "
                                  "64 calls") != NULL,
            "a chain of calls that is too deep is refused", "got '%s'",
            diag.msg);
   }

   ralloc_free(ctx);
}

void
run_lowering(void)
{
   test_lowering_corpus();
   test_lowering_loop();
   test_lowering_memory();
   test_lowering_launch_values();
   test_lowering_errors();
   test_call_depth();
   test_write_file_failure();
}
