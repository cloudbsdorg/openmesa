/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nir/structure.c: the NIR builder test of libnvptx: options, nested scopes and guarded instructions.
 */

#include "nir_test.h"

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

void
run_structure(void)
{
   test_options_outlive_build();
   test_nested_scopes();
   test_guards();
}
