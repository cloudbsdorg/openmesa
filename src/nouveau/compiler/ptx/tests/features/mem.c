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
 * A load through its own destination keeps the space the destination was
 * stored with: the builder reads the space before the destination is written.
 */
static void
test_pointer_chase(void)
{
   void *ctx = ralloc_context(NULL);

   check_space(ctx, "a load through its own destination keeps the space it "
               "was stored with",
               HEAD
               "\t.local .align 8 .b8 depot[8];\n"
               "\tmov.b64 %rd2, depot;\n"
               "\tcvta.local.u64 %rd3, %rd2;\n"
               "\tst.b64 [%rd3], %rd1;\n"
               "\tld.b64 %rd3, [%rd3];\n"
               "\tst.b32 [%rd3], %r1;\n"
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
   refused("a generic ld of a register that no cvta names is refused",
           HEAD "\tld.b32 %r1, [%rd4];\n\tret;\n}\n", "k",
           "the address %rd4 does not name one: write .global, .shared or "
           ".local");

   refused("a generic st of a register that no cvta names is refused",
           HEAD "\tst.b32 [%rd4], %r1;\n\tret;\n}\n", "k",
           "the address %rd4 does not name one: write .global, .shared or "
           ".local");

   refused("an address computed from a register that no cvta names is refused",
           HEAD "\tadd.s64 %rd5, %rd4, 4;\n\tld.b32 %r1, [%rd5];\n\tret;\n}\n",
           "k", "the address %rd5 does not name one: write .global, .shared or "
           ".local");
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
 * The prologue of the cases of the joins: a predicate, a shared object, and a
 * global address in %rd2 for the paths to take or to change.
 */
#define JHEAD HEAD                                                           \
              "\t.reg .pred %p<2>;\n\t.shared .align 4 .b32 sm[4];\n"        \
              "\tmov.u32 %r1, %tid.x;\n\tsetp.eq.u32 %p1, %r1, 0;\n"

/*
 * The tracking of the space of an address is in the order of the text: a
 * register that two paths give two spaces to, or a loop that gives it another
 * one than the read before it saw, must not be read as the last one lowered.
 */
static void
test_space_joins(void)
{
   void *ctx = ralloc_context(NULL);

   refused("a register given two spaces on two paths names no space",
           JHEAD
           "\t@%p1 bra $Lshared;\n\tcvta.to.global.u64 %rd2, %rd1;\n"
           "\tbra $Ljoin;\n$Lshared:\n\tmov.u64 %rd3, sm;\n"
           "\tcvta.shared.u64 %rd2, %rd3;\n$Ljoin:\n"
           "\tld.b32 %r2, [%rd2];\n\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n",
           "k", "holds addresses of different state spaces on the paths that "
           "join here");
   refused("a guarded write of another space names no space",
           JHEAD
           "\tcvta.to.global.u64 %rd2, %rd1;\n\tmov.u64 %rd3, sm;\n"
           "\t@%p1 cvta.shared.u64 %rd2, %rd3;\n"
           "\tld.b32 %r2, [%rd2];\n\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n",
           "k", "holds addresses of different state spaces on the paths that "
           "join here");
   refused("a loop that writes another space than the read before it saw",
           JHEAD
           "\tcvta.to.global.u64 %rd2, %rd1;\n$Lloop:\n"
           "\tld.b32 %r2, [%rd2];\n\tmov.u64 %rd3, sm;\n"
           "\tcvta.shared.u64 %rd2, %rd3;\n\t@%p1 bra $Lloop;\n"
           "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n",
           "k", "is read as an address of one state space and written here "
           "with another");
   refused("a loop that stores another space into the slot it read back",
           JHEAD
           "\t.local .align 8 .b8 stk[16];\n\tcvta.to.global.u64 %rd2, %rd1;\n"
           "\tst.local.u64 [stk], %rd2;\n$Lloop:\n"
           "\tld.local.u64 %rd5, [stk];\n\tld.b32 %r2, [%rd5];\n"
           "\tmov.u64 %rd3, sm;\n\tcvta.shared.u64 %rd6, %rd3;\n"
           "\tst.local.u64 [stk], %rd6;\n\t@%p1 bra $Lloop;\n"
           "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n",
           "k", "was read back from a spill slot in a loop");
   refused("a loop that changes the base of a spilled pointer it read back",
           JHEAD
           "\t.local .align 8 .b8 stk[32];\n\tmov.u64 %rd7, stk;\n"
           "\tcvta.local.u64 %rd4, %rd7;\n\tcvta.to.global.u64 %rd2, %rd1;\n"
           "\tst.local.u64 [%rd4], %rd2;\n$Lloop:\n"
           "\tld.local.u64 %rd5, [%rd4];\n\tld.b32 %r2, [%rd5];\n"
           "\tadd.u64 %rd4, %rd4, 8;\n\t@%p1 bra $Lloop;\n"
           "\tst.global.b32 [%rd1], %r2;\n\tret;\n}\n",
           "k", "is read back in a loop, and the base of that address changes");

   /* What the tracking keeps: the straight line, and a loop that agrees. */
   check_space(ctx, "one register may hold two spaces one after the other "
               "without a label",
               JHEAD
               "\tcvta.to.global.u64 %rd2, %rd1;\n\tld.b32 %r2, [%rd2];\n"
               "\tmov.u64 %rd3, sm;\n\tcvta.shared.u64 %rd2, %rd3;\n"
               "\tst.b32 [%rd2], %r2;\n\tst.global.b32 [%rd1], %r2;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_global, 1, nir_intrinsic_store_shared, 1);
   check_space(ctx, "a loop that writes the space it read keeps the space",
               JHEAD
               "\tcvta.to.global.u64 %rd2, %rd1;\n$Lloop:\n"
               "\tld.b32 %r2, [%rd2];\n\tadd.u64 %rd2, %rd2, 4;\n"
               "\t@%p1 bra $Lloop;\n\tst.global.b32 [%rd1], %r2;\n"
               "\tret;\n}\n",
               nir_intrinsic_load_global, 1, nir_intrinsic_store_global, 1);
   ralloc_free(ctx);
}

void
run_mem(void)
{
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
   test_space_joins();
}
