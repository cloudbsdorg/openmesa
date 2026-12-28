/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/mem.c: the feature test of libnvptx: the generic ld and st, whose
 * state space the builder learns from the address.  A generic address is a
 * 64-bit pointer with no state space in the instruction; the builder tracks
 * where the value came from: a cvta names the space, a pointer loaded from
 * the kernel's parameters is a global address, an add or a sub of an address
 * keeps the space, and a pointer spilled to the local memory and loaded back
 * keeps it too.  An address whose space is not known is refused.
 */

#include "features_test.h"

/*
 * The lowered NIR of a kernel uses the given number of loads and stores of
 * one space.  The check is the reference: a generic ld or st of a space must
 * lower to the operation of that space, not to another one.
 */
static void
check_space(void *ctx, const char *name, const char *body,
            nir_intrinsic_op load_op, unsigned loads,
            nir_intrinsic_op store_op, unsigned stores)
{
   struct ptx_diag diag;
   nir_shader *s = lower_full(ctx, body, "k", NULL, &diag);

   check(s != NULL, name, "%s at line %u", diag.msg, diag.line);
   if (!s)
      return;

   check(count_intr(s, load_op) == loads && count_intr(s, store_op) == stores,
         name, "loads %u (want %u), stores %u (want %u)",
         count_intr(s, load_op), loads, count_intr(s, store_op), stores);
}

/* The prologue every case shares: the parameter p is a global pointer. */
#define HEAD ".visible .entry k(.param .u64 p)\n{\n"                       \
             "\t.reg .b64 %rd<8>;\n\t.reg .b32 %r<4>;\n"                    \
             "\tld.param.u64 %rd1, [p];\n"

/* A generic store and load through the local space a cvta names. */
static void
test_generic_local(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a generic st and ld through a cvta.local address are "
               "scratch memory",
               HEAD
               "\t.local .align 4 .b8 depot[8];\n"
               "\tmov.b64 %rd2, depot;\n"
               "\tcvta.local.u64 %rd3, %rd2;\n"
               "\tst.b32 [%rd3], %r1;\n"
               "\tld.b32 %r2, [%rd3];\n"
               "\tst.global.b32 [%rd1], %r2;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_scratch, 1,
               nir_intrinsic_store_scratch, 1);
   ralloc_free(ctx);
}

/* A generic store and load through the shared space a cvta names. */
static void
test_generic_shared(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a generic st and ld through a cvta.shared address are "
               "shared memory",
               HEAD
               "\t.shared .align 4 .b8 buf[8];\n"
               "\tmov.u64 %rd2, buf;\n"
               "\tcvta.shared.u64 %rd3, %rd2;\n"
               "\tst.b32 [%rd3], %r1;\n"
               "\tld.b32 %r2, [%rd3];\n"
               "\tst.global.b32 [%rd1], %r2;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_shared, 1,
               nir_intrinsic_store_shared, 1);
   ralloc_free(ctx);
}

/* A generic store and load through a cvta.global address. */
static void
test_generic_global(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a generic st and ld through a cvta.global address are "
               "global memory",
               HEAD
               "\tcvta.global.u64 %rd2, %rd1;\n"
               "\tst.b32 [%rd2], %r1;\n"
               "\tld.b32 %r3, [%rd2];\n"
               "\tst.global.b32 [%rd1], %r3;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_global, 1,
               nir_intrinsic_store_global, 2);
   ralloc_free(ctx);
}

/*
 * A pointer loaded from the kernel's parameters is a global address: the
 * launch passes global pointers, so a generic ld or st through it is a
 * global access.
 */
static void
test_param_pointer(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a generic ld through a pointer loaded from the kernel's "
               "parameters is global memory",
               HEAD
               "\tld.b32 %r1, [%rd1];\n"
               "\tst.global.b32 [%rd1], %r1;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_global, 1,
               nir_intrinsic_store_global, 1);
   ralloc_free(ctx);
}

/*
 * A pointer spilled to the local memory and loaded back keeps its space: the
 * value stored at an offset of a known local address is the value loaded from
 * it, so a global pointer that went through the stack is still global.
 */
static void
test_spilled_pointer(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a global pointer spilled to the local memory and loaded "
               "back is still global",
               HEAD
               "\t.local .align 8 .b8 depot[16];\n"
               "\tmov.b64 %rd2, depot;\n"
               "\tcvta.local.u64 %rd3, %rd2;\n"
               "\tst.b64 [%rd3], %rd1;\n"
               "\tld.b64 %rd4, [%rd3];\n"
               "\tst.b32 [%rd4], %r1;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_scratch, 1,
               nir_intrinsic_store_scratch, 1);
   ralloc_free(ctx);
}

/*
 * A store through another base (a dynamic index into an array of the stack)
 * does not lose the spill of a pointer at its own slot.
 */
static void
test_spill_across_bases(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a store through another base of the stack does not lose "
               "a pointer spilled at its own slot",
               HEAD
               "\t.local .align 8 .b8 depot[256];\n"
               "\tmov.b64 %rd2, depot;\n"
               "\tcvta.local.u64 %rd3, %rd2;\n"
               "\tst.b64 [%rd3], %rd1;\n"
               "\tmov.b64 %rd6, 4;\n"
               "\tadd.s64 %rd4, %rd3, 128;\n"
               "\tadd.s64 %rd5, %rd4, %rd6;\n"
               "\tst.b8 [%rd5], 0;\n"
               "\tld.b64 %rd7, [%rd3];\n"
               "\tst.b32 [%rd7], %r1;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_scratch, 1,
               nir_intrinsic_store_scratch, 2);
   ralloc_free(ctx);
}

/*
 * A load keeps the space the pointer was stored with.  (The same register as
 * the address and the destination, a chase of a pointer through the stack, is
 * an address of a local object on one way and a pointer on another for the kind
 * of the register, MIXED and refused: nvptx_kinds_test.py.)
 */
static void
test_pointer_chase(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a load through a pointer spilled to the stack keeps the space it "
               "was stored with",
               HEAD
               "\t.local .align 8 .b8 depot[8];\n"
               "\tmov.b64 %rd2, depot;\n"
               "\tcvta.local.u64 %rd3, %rd2;\n"
               "\tst.b64 [%rd3], %rd1;\n"
               "\tld.b64 %rd5, [%rd3];\n"
               "\tst.b32 [%rd5], %r1;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_scratch, 1,
               nir_intrinsic_store_scratch, 1);
   ralloc_free(ctx);
}

/*
 * The parameters of a call are objects of local memory, not the parameters of
 * the kernel: a pointer passed to a function keeps the space it was stored
 * with, so a shared address passed through a .param is shared, not global.
 */
static void
test_func_param_space(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a shared address passed through a .param of a call is "
               "still shared",
               ".shared .align 4 .b8 sbuf[4];\n"
               HEAD
               "\t.param .u64 cp;\n"
               "\t.shared .align 4 .b8 buf[8];\n"
               "\tmov.u64 %rd2, buf;\n"
               "\tcvta.shared.u64 %rd3, %rd2;\n"
               "\tst.param.b64 [cp], %rd3;\n"
               "\tcall.uni f, (cp);\n"
               "\tret;\n}\n"
               ".func f(.param .u64 q)\n{\n"
               "\t.reg .b64 %rd<3>;\n\t.reg .b32 %r<2>;\n"
               "\tld.param.b64 %rd1, [q];\n"
               "\tld.b32 %r1, [%rd1];\n"
               "\tmov.u64 %rd2, sbuf;\n"
               "\tst.shared.b32 [%rd2], %r1;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_shared, 1,
               nir_intrinsic_store_shared, 1);
   ralloc_free(ctx);
}

/* An address plus or minus an offset is still an address of its space. */
static void
test_address_arithmetic(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "an address plus an offset keeps its space",
               HEAD
               "\tadd.s64 %rd2, %rd1, 16;\n"
               "\tst.b32 [%rd2], %r1;\n"
               "\tsub.s64 %rd3, %rd2, 8;\n"
               "\tld.b32 %r2, [%rd3];\n"
               "\tst.global.b32 [%rd1], %r2;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_global, 1,
               nir_intrinsic_store_global, 2);
   ralloc_free(ctx);
}

/* An address whose space is not known is refused, not guessed. */
static void
test_unknown_refused(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *s;

   /* a pointer that no cvta names is a plain pointer: the launch passes global pointers */
   s = accepted(ctx, "a generic ld of a register that no cvta names is global",
                HEAD "\tld.b32 %r1, [%rd4];\n\tst.b32 [%rd1], %r1;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 1,
         "a generic ld of a plain pointer is a global load", "");
   s = accepted(ctx, "a generic st of a register that no cvta names is global",
                HEAD "\tst.b32 [%rd4], %r1;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_store_global) == 1,
         "a generic st of a plain pointer is a global store", "");
   s = accepted(ctx, "an address computed from a register that no cvta names is global",
                HEAD "\tadd.s64 %rd5, %rd4, 4;\n\tld.b32 %r1, [%rd5];\n\tst.b32 [%rd1], %r1;\n\tret;\n}\n", "k");
   check(s && count_intr(s, nir_intrinsic_load_global) == 1,
         "an address computed from a plain pointer is a global access", "");
   ralloc_free(ctx);
}

/* The number of one ALU operation in the lowered NIR. */
static unsigned
count_alu(nir_shader *s, nir_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == op)
               n++;
         }
      }
   }
   return n;
}

/*
 * A load may name a type smaller than the register it writes: the ISA
 * extends the value to the register, with sign extension for a signed type
 * and zero extension for an unsigned one.
 */
static void
test_load_extends(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s;

   s = lower_full(ctx, HEAD
      "\t.local .align 4 .b8 depot[8];\n"
      "\tmov.b64 %rd2, depot;\n\tcvta.local.u64 %rd3, %rd2;\n"
      "\tld.s32 %rd4, [%rd3];\n"
      "\tst.global.b64 [%rd1], %rd4;\n\tret;\n}\n", "k", NULL, &diag);
   check(s != NULL, "a ld.s32 into a .b64 register builds", "%s", diag.msg);
   if (s)
      check(count_alu(s, nir_op_i2i64) == 1,
            "a ld.s32 into a .b64 register is sign-extended", "i2i64 %u",
            count_alu(s, nir_op_i2i64));
   ralloc_free(ctx);

   ctx = ralloc_context(NULL);
   s = lower_full(ctx, HEAD
      "\t.local .align 4 .b8 depot[8];\n"
      "\tmov.b64 %rd2, depot;\n\tcvta.local.u64 %rd3, %rd2;\n"
      "\tld.u32 %rd4, [%rd3];\n"
      "\tst.global.b64 [%rd1], %rd4;\n\tret;\n}\n", "k", NULL, &diag);
   check(s != NULL, "a ld.u32 into a .b64 register builds", "%s", diag.msg);
   if (s)
      check(count_alu(s, nir_op_u2u64) == 1,
            "a ld.u32 into a .b64 register is zero-extended", "u2u64 %u",
            count_alu(s, nir_op_u2u64));
   ralloc_free(ctx);

   refused("a ld.b64 into a .b32 register is refused",
           HEAD "\tld.b64 %r1, [%rd1];\n\tret;\n}\n", "k",
           "the register %r1 holds 32 bits: the instruction ld loads 64 bits");
}

/*
 * A store may write a type smaller than the source register: the low bits are
 * written.  A register narrower than the type is refused.
 */
static void
test_store_truncates(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *s;

   s = lower_full(ctx,
      ".visible .entry k(.param .u64 p)\n{\n"
      "\t.reg .b64 %rd<4>;\n\t.reg .b16 %rs<2>;\n"
      "\tld.param.u64 %rd1, [p];\n"
      "\tmov.b16 %rs1, 0x1234;\n"
      "\tst.b8 [%rd1], %rs1;\n"
      "\tret;\n}\n", "k", NULL, &diag);
   check(s != NULL, "a st.b8 from a .b16 register builds", "%s", diag.msg);
   if (s)
      check(count_alu(s, nir_op_u2u8) == 1,
            "a st.b8 from a .b16 register keeps the low bits", "u2u8 %u",
            count_alu(s, nir_op_u2u8));
   ralloc_free(ctx);

   refused("a st.b64 from a .b32 register is refused",
           HEAD "\tst.b64 [%rd1], %r1;\n\tret;\n}\n", "k",
           "the register %r1 holds 32 bits: the instruction st writes 64 bits");

   refused("a st.f32 from a .b64 register names the register and its type",
           HEAD "\tst.f32 [%rd1], %rd2;\n\tret;\n}\n", "k",
           "the instruction st writes f32 from the register %rd2 of type b64");
}

/*
 * CloudBSD fork: an access through the selp of a local and a global address
 * is built twice, behind the predicate (splitaddr.c).  The kernels: a local
 * depot and the global parameter p, chosen by %p1 (set by a compare of %r3).
 */
#define SPLIT_HEAD ".visible .entry k(.param .u64 p)\n{\n"                          \
   "\t.reg .b64 %%rd<8>;\n\t.reg .b32 %%r<4>;\n\t.reg .pred %%p<3>;\n"            \
   "\tld.param.u64 %%rd1, [p];\n"                                              \
   "\t.local .align 4 .b8 pad[64];\n\t.local .align 4 .b8 depot[8];\n"           \
   "\tmov.b64 %%rd2, depot;\n\tcvta.local.u64 %%rd3, %%rd2;\n"                   \
   "\tmov.b32 %%r1, 7;\n\tst.b32 [%%rd3], %%r1;\n"                               \
   "\tmov.b32 %%r1, 9;\n\tst.global.b32 [%%rd1], %%r1;\n"                        \
   "\tmov.b32 %%r3, %d;\n\tsetp.eq.u32 %%p1, %%r3, 0;\n"                         \
   "\tselp.b64 %%rd4, %%rd3, %%rd1, %%p1;\n"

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

void
run_mem(void)
{
   test_split_guarded();
   test_split_atomic_local();
   test_split_refused();
   test_split_address();
   test_generic_local();
   test_generic_shared();
   test_generic_global();
   test_param_pointer();
   test_spilled_pointer();
   test_spill_across_bases();
   test_pointer_chase();
   test_func_param_space();
   test_address_arithmetic();
   test_load_extends();
   test_store_truncates();
   test_unknown_refused();
}
