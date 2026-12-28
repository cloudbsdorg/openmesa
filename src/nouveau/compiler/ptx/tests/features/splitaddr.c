/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/splitaddr.c: the feature test of libnvptx: an access through the
 * result of a selp of two addresses (middle/splitaddr.c).  When the two
 * addresses are in two spaces the access is built twice behind the predicate
 * of the selp, each copy in the space of its own address, and the selp must be
 * the only write of the register and must be followed by the access in one
 * run of instructions; when they are in the same space the access is built as
 * for any address.
 */

#include "features_test.h"

/* How many intrinsics of an operation a list of control flow nodes holds, nested ifs included. */
static unsigned
count_in_list(struct exec_list *list, nir_intrinsic_op op)
{
   unsigned n = 0;

   foreach_list_typed(nir_cf_node, node, node, list) {
      if (node->type == nir_cf_node_block) {
         nir_foreach_instr(instr, nir_cf_node_as_block(node)) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      } else if (node->type == nir_cf_node_if) {
         n += count_in_list(&nir_cf_node_as_if(node)->then_list, op);
         n += count_in_list(&nir_cf_node_as_if(node)->else_list, op);
      }
   }
   return n;
}


/* The kernels: the local depot and p, chosen by %p1; an access follows the selp. */
#define SPLIT_KERNEL(ACCESS)                                                 \
   ".visible .entry k(.param .u64 p, .param .u32 q)\n{\n"                    \
   "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<4>;\n\t.reg .pred %p<3>;\n"          \
   "\tld.param.u64 %rd1, [p];\n\t.local .align 4 .b8 depot[8];\n"              \
   "\tmov.b64 %rd2, depot;\n\tcvta.local.u64 %rd3, %rd2;\n"                    \
   "\tld.param.u32 %r3, [q];\n\tsetp.eq.u32 %p1, %r3, 0;\n"                           \
   "\tselp.b64 %rd4, %rd3, %rd1, %p1;\n\tmov.b32 %r1, 5;\n"                  \
   "\t" ACCESS "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n"

/* The same with a shared object chosen against the global pointer: atomics exist in both spaces. */
#define SPLIT_SHARED(ACCESS)                                                 \
   ".shared .align 4 .b32 sh[2];\n"                                           \
   ".visible .entry k(.param .u64 p, .param .u32 q)\n{\n"                    \
   "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<4>;\n\t.reg .pred %p<3>;\n"          \
   "\tld.param.u64 %rd1, [p];\n"                                              \
   "\tmov.b64 %rd2, sh;\n\tcvta.shared.u64 %rd3, %rd2;\n"                       \
   "\tld.param.u32 %r3, [q];\n\tsetp.eq.u32 %p1, %r3, 0;\n"                      \
   "\tselp.b64 %rd4, %rd3, %rd1, %p1;\n\tmov.b32 %r1, 5;\n"                     \
   "\t" ACCESS "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n"

/* One case: the access, and the operations the chosen address (the first of the selp) uses and the other uses. */
static const struct {
   const char *what, *kernel;
   nir_intrinsic_op first, second;
} split_cases[] = {
   { "a load", SPLIT_KERNEL("ld.b32 %r2, [%rd4];\n"), nir_intrinsic_load_scratch, nir_intrinsic_load_global },
   { "a store", SPLIT_KERNEL("st.b32 [%rd4], %r1;\n\tmov.b32 %r2, 1;\n"),
     nir_intrinsic_store_scratch, nir_intrinsic_store_global },
   { "a load of a shared or a global address", SPLIT_SHARED("ld.b32 %r2, [%rd4];\n"),
     nir_intrinsic_load_shared, nir_intrinsic_load_global },
   { "an atom of a shared or a global address", SPLIT_SHARED("atom.add.u32 %r2, [%rd4], %r1;\n"),
     nir_intrinsic_shared_atomic, nir_intrinsic_global_atomic },
   { "a red of a shared or a global address", SPLIT_SHARED("red.add.u32 [%rd4], %r1;\n\tmov.b32 %r2, 1;\n"),
     nir_intrinsic_shared_atomic, nir_intrinsic_global_atomic },
};

/* An atomic has no local branch: it is refused by name. */
static void
test_split_atomic_local(void)
{
   refused("an atom through a selp of a local and a global address",
           SPLIT_KERNEL("atom.add.u32 %r2, [%rd4], %r1;\n"), "k", "which has no atomics");
}

/* The innermost if whose branches hold the first operation of a case, or NULL. */
static nir_if *
find_split_if(struct exec_list *list, nir_intrinsic_op op)
{
   nir_if *found = NULL;

   foreach_list_typed(nir_cf_node, node, node, list) {
      nir_if *branch = node->type == nir_cf_node_if ? nir_cf_node_as_if(node) : NULL;
      nir_if *inner;

      if (!branch)
         continue;
      inner = find_split_if(&branch->then_list, op);
      inner = inner ? inner : find_split_if(&branch->else_list, op);
      if (inner)
         found = inner;
      else if (count_in_list(&branch->then_list, op) + count_in_list(&branch->else_list, op))
         found = branch;
   }
   return found;
}

/*
 * The branch a value of the selector takes holds the operation of the
 * address that value chooses, and only that one.  The selector is the word q
 * of the parameters: 0 chooses the first address of the selp (the local
 * one), anything else the second.
 */
static bool
split_takes(nir_if *branch, const nir_intrinsic_op ops[2], unsigned selector)
{
   struct ev e = { .in = { [PTX_CBUF_PARAMS / 4 + 2] = selector } };
   struct exec_list *taken = ev_def(&e, branch->condition.ssa) ? &branch->then_list : &branch->else_list;
   nir_intrinsic_op want = ops[selector ? 1 : 0], other = ops[selector ? 0 : 1];

   return !e.bad && count_in_list(taken, want) == 1 && count_in_list(taken, other) == 0;
}

/*
 * An access through the selp of a local and a global address is built twice:
 * behind the predicate, the first address (scratch) when it is true, and the
 * second (global) when it is not.  The evaluator has no memory, so the test
 * evaluates the condition of the branch for both selectors.
 */
static void
test_split_address(void)
{
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(split_cases); i++) {
      struct ptx_diag diag;
      nir_shader *s = lower_full(ctx, split_cases[i].kernel, "k", NULL, &diag);
      nir_function_impl *impl = s ? nir_shader_get_entrypoint(s) : NULL;
      nir_if *branch;

      if (s)
         nir_opt_constant_folding(s);
      branch = impl ? find_split_if(&impl->body, split_cases[i].first) : NULL;
      const nir_intrinsic_op ops[2] = { split_cases[i].first, split_cases[i].second };

      check(branch && split_takes(branch, ops, 0) && split_takes(branch, ops, 1),
            split_cases[i].what, "%s: a selector must take the branch of its address",
            s ? "no such branch" : diag.msg);
   }
   ralloc_free(ctx);
}

/* The access must follow the selp in one run of instructions: otherwise it is refused. */
static void
test_split_refused(void)
{
   static const struct {
      const char *what, *between;
   } cases[] = {
      { "a label between the selp and the access", "L: " },
      { "a write of a chosen address between the selp and the access", "add.u64 %rd3, %rd3, 0; " },
      { "a write of the predicate between the selp and the access", "setp.ne.u32 %p1, %r3, 0; " },
   };
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char *kernel = ralloc_asprintf(ctx,
         ".visible .entry k(.param .u64 p, .param .u32 q)\n{\n"
         "\t.reg .b64 %%rd<8>;\n\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<3>;\n"
         "\tld.param.u64 %%rd1, [p];\n\t.local .align 4 .b8 depot[8];\n"
         "\tmov.b64 %%rd2, depot;\n\tcvta.local.u64 %%rd3, %%rd2;\n"
         "\tld.param.u32 %%r3, [q];\n\tsetp.eq.u32 %%p1, %%r3, 0;\n"
         "\tselp.b64 %%rd4, %%rd3, %%rd1, %%p1;\n\t%s"
         "ld.b32 %%r2, [%%rd4];\n\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n", cases[i].between);

      refused(cases[i].what, kernel, "k", "the result of a selp between two addresses");
   }
   ralloc_free(ctx);
}

/*
 * A selp under a predicate does not always write its register: the register
 * may still hold an older address, so the access cannot be split by the
 * predicate of the selp.  The kernels: the older address written first (a
 * local address in the register), and the guarded selp as the only write.
 */
static void
test_split_guarded(void)
{
   static const struct {
      const char *what, *before, *first;
   } cases[] = {
      { "a guarded selp over an older address in the register", "mov.b64 %rd4, %rd3;\n\t", "%rd1" },
      { "a guarded selp of a local and a global address as the only write", "", "%rd3" },
   };
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      char *kernel = ralloc_asprintf(ctx,
         ".visible .entry k(.param .u64 p, .param .u32 q)\n{\n"
         "\t.reg .b64 %%rd<8>;\n\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<3>;\n"
         "\tld.param.u64 %%rd1, [p];\n\t.local .align 4 .b8 depot[8];\n"
         "\tmov.b64 %%rd2, depot;\n\tcvta.local.u64 %%rd3, %%rd2;\n\tadd.u64 %%rd5, %%rd1, 8;\n"
         "\tld.param.u32 %%r3, [q];\n\tsetp.eq.u32 %%p1, %%r3, 0;\n\tsetp.ne.u32 %%p2, %%r3, 1;\n"
         "\t%s@%%p2 selp.b64 %%rd4, %s, %%rd5, %%p1;\n"
         "\tld.b32 %%r2, [%%rd4];\n\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n", cases[i].before, cases[i].first);

      refused(cases[i].what, kernel, "k", "reads or writes through %rd4");
   }
   ralloc_free(ctx);
}
/*
 * Two addresses of the same space need no split: the access is built as for
 * any address, with a label, another write or a guard between the selp and the
 * access.  The kernel: p and p + 8, both global, chosen by %p1; %rd3 is a local
 * address that the cases that mix spaces use.
 */
static const struct {
   const char *what, *before, *after_selp, *first;
   bool built;
} same_space_cases[] = {
   { "a selp of two global addresses", "", "", "%rd1", true },
   { "a label between the selp and the access", "", "L: ", "%rd1", true },
   { "a write of a chosen address between the selp and the access", "", "add.u64 %rd5, %rd5, 0; ", "%rd1", true },
   { "a write of the predicate between the selp and the access", "", "setp.ne.u32 %p1, %r3, 0; ", "%rd1", true },
   { "a guarded selp over an older global address", "mov.b64 %rd4, %rd1;\n\t@%p2 ", "", "%rd1", true },
   { "a guarded selp of two global addresses as the only write", "@%p2 ", "", "%rd1", true },
   { "the same label between a local and a global address", "", "L: ", "%rd3", false },
   { "the same write between a local and a global address", "", "add.u64 %rd5, %rd5, 0; ", "%rd3", false },
};

static void
test_split_same_space(void)
{
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(same_space_cases); i++) {
      char *kernel = ralloc_asprintf(ctx,
         ".visible .entry k(.param .u64 p, .param .u32 q)\n{\n"
         "\t.reg .b64 %%rd<8>;\n\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<3>;\n"
         "\tld.param.u64 %%rd1, [p];\n\t.local .align 4 .b8 depot[8];\n"
         "\tmov.b64 %%rd2, depot;\n\tcvta.local.u64 %%rd3, %%rd2;\n\tadd.u64 %%rd5, %%rd1, 8;\n"
         "\tld.param.u32 %%r3, [q];\n\tsetp.eq.u32 %%p1, %%r3, 0;\n\tsetp.ne.u32 %%p2, %%r3, 1;\n"
         "\t%sselp.b64 %%rd4, %s, %%rd5, %%p1;\n\t%sld.b32 %%r2, [%%rd4];\n"
         "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n",
         same_space_cases[i].before, same_space_cases[i].first, same_space_cases[i].after_selp);

      if (same_space_cases[i].built)
         accepted(ctx, same_space_cases[i].what, kernel, "k");
      else
         refused(same_space_cases[i].what, kernel, "k", "the result of a selp between two addresses");
   }
   ralloc_free(ctx);
}

/*
 * The shader of two addresses of one space: the address of the access is the
 * value of the selp, not one of its sources.  The kernels: p and p + 8 (both
 * global, read plain and with .global named) and two shared addresses.
 */
#define SAME_SPACE_KERNEL(DECL, SETUP, ACCESS)                                   \
   DECL ".visible .entry k(.param .u64 p, .param .u32 q)\n{\n"                   \
   "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<4>;\n\t.reg .pred %p<3>;\n"              \
   "\tld.param.u64 %rd1, [p];\n" SETUP "\tld.param.u32 %r3, [q];\n"               \
   "\tsetp.eq.u32 %p1, %r3, 0;\n\tselp.b64 %rd4, %rd3, %rd5, %p1;\n"              \
   "\t" ACCESS "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n"

#define GLOBAL_PAIR "\tmov.b64 %rd3, %rd1;\n\tadd.u64 %rd5, %rd1, 8;\n"
#define SHARED_PAIR "\tmov.b64 %rd2, sh;\n\tcvta.shared.u64 %rd3, %rd2;\n\tadd.u64 %rd5, %rd3, 8;\n"

static const struct {
   const char *what, *kernel;
   nir_intrinsic_op load;
} same_space_shader_cases[] = {
   { "a load through two global addresses",
     SAME_SPACE_KERNEL("", GLOBAL_PAIR, "ld.b32 %r2, [%rd4];\n"), nir_intrinsic_load_global },
   { "a .global load through two global addresses",
     SAME_SPACE_KERNEL("", GLOBAL_PAIR, "ld.global.b32 %r2, [%rd4];\n"), nir_intrinsic_load_global },
   { "a load through two shared addresses",
     SAME_SPACE_KERNEL(".shared .align 4 .b32 sh[8];\n", SHARED_PAIR, "ld.b32 %r2, [%rd4];\n"),
     nir_intrinsic_load_shared },
};

/* The definition an address comes from, past the conversions of its width. */
static const nir_alu_instr *
address_source(nir_def *addr)
{
   while (nir_def_instr(addr)->type == nir_instr_type_alu) {
      const nir_alu_instr *alu = nir_instr_as_alu(nir_def_instr(addr));

      if (alu->op != nir_op_u2u32 && alu->op != nir_op_u2u64 && alu->op != nir_op_i2i32 &&
          alu->op != nir_op_i2i64)
         return alu;
      addr = alu->src[0].src.ssa;
   }
   return NULL;
}

static void
test_split_same_space_shader(void)
{
   void *ctx = ralloc_context(NULL);

   for (unsigned i = 0; i < ARRAY_SIZE(same_space_shader_cases); i++) {
      struct ptx_diag diag;
      nir_shader *s = lower_full(ctx, same_space_shader_cases[i].kernel, "k", NULL, &diag);
      nir_intrinsic_instr *load = s ? find_intr(s, same_space_shader_cases[i].load, 0) : NULL;
      const nir_alu_instr *alu = load ? address_source(load->src[0].ssa) : NULL;

      check(load && count_intr(s, same_space_shader_cases[i].load) == 1 && alu && alu->op == nir_op_bcsel,
            same_space_shader_cases[i].what, "%s: the address is the value of the selp",
            s ? "no load, or its address is not a select" : diag.msg);
   }
   ralloc_free(ctx);
}

/* An access that names a space is believed only when the selp's addresses are not in two spaces: .global is refused. */
static void
test_split_named_space(void)
{
   refused("a .global load through a selp of a local and a global address",
           SPLIT_KERNEL("ld.global.b32 %r2, [%rd4];\n"), "k", "reads or writes through %rd4");
}


void
run_splitaddr(void)
{
   test_split_guarded();
   test_split_atomic_local();
   test_split_refused();
   test_split_address();
   test_split_same_space();
   test_split_same_space_shader();
   test_split_named_space();
}
