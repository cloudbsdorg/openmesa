/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nir/arith.c: the NIR builder test of libnvptx: arithmetic, exact floats, operand types and special registers.
 */

#include "nir_test.h"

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

/*
 * The float arithmetic of PTX is IEEE: every operation is rounded once, to
 * nearest even, and it is neither reassociated nor contracted.  NIR
 * reassociates the float arithmetic that is not marked exact, so the
 * builder must mark it: the algebraic pass of NIR, which NAK runs, must not
 * turn (a*b) + (a*c) into a*(b+c).
 */

/* The first fadd of the shader, or NULL when it has none. */
static nir_alu_instr *
find_fadd(nir_shader *shader)
{
   nir_foreach_function_impl(impl, shader) {
      nir_foreach_block_unstructured(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == nir_op_fadd)
               return nir_instr_as_alu(instr);
         }
      }
   }
   return NULL;
}

/* Is the value the product of two values? */
static bool
is_fmul(nir_def *d)
{
   nir_instr *instr = nir_def_instr(d);

   return instr && instr->type == nir_instr_type_alu &&
          nir_instr_as_alu(instr)->op == nir_op_fmul;
}

static void
test_float_exact(void)
{
   static const char text[] =
      ".version 9.0\n.target sm_120\n.address_size 64\n"
      ".visible .entry k(.param .u64 p, .param .f32 a, .param .f32 b,"
      " .param .f32 c)\n{\n"
      "\t.reg .f32 %f<8>;\n\t.reg .b64 %rd<3>;\n"
      "\tld.param.f32 %f1, [a];\n\tld.param.f32 %f2, [b];\n"
      "\tld.param.f32 %f3, [c];\n\tld.param.b64 %rd0, [p];\n"
      "\tcvta.to.global.u64 %rd1, %rd0;\n"
      "\tmul.f32 %f4, %f1, %f2;\n"
      "\tmul.f32 %f5, %f1, %f3;\n"
      "\tadd.f32 %f6, %f4, %f5;\n"
      "\tst.global.f32 [%rd1], %f6;\n\tret;\n}\n";
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   nir_shader *shader = lower_text(ctx, text, "k", &diag);
   nir_alu_instr *fadd;

   check(shader != NULL, "float: the arithmetic builds", "%s at %u", diag.msg,
         diag.line);
   if (!shader) {
      ralloc_free(ctx);
      return;
   }

   fadd = find_fadd(shader);
   check(fadd && nir_alu_instr_is_exact(fadd),
         "float: the addition is exact", "%p", (void *)fadd);

   /* The pass of NIR that NAK runs must leave the arithmetic alone. */
   nir_opt_algebraic(shader);
   fadd = find_fadd(shader);
   check(fadd && is_fmul(fadd->src[0].src.ssa) &&
         is_fmul(fadd->src[1].src.ssa),
         "float: the addition is not reassociated", "%p", (void *)fadd);

   ralloc_free(ctx);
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
   { "ld.u32 %r1, [%rd1];", "the instruction ld does not name the state space it reads, and the address %rd1 does not name one: write .global, .shared or .local, or take the address from a cvta, an object or a 64-bit ld.param" },
   { "st.u32 [%rd1], %r1;", "the instruction st does not name the state space it writes, and the address %rd1 does not name one: write .global, .shared or .local, or take the address from a cvta, an object or a 64-bit ld.param" },
   { "ld.global.u32 %r1, %rd1;", "the instruction ld does not read an address" },
   { "st.global.u32 %rd1, %r1;", "the instruction st does not write an address" },
   { "setp.lo.f32 %p1, %f1, %f2;", "the comparison lo does not exist for floats" },
   { "setp.equ.s32 %p1, %r1, %r2;", "the comparison equ is for floats only: an integer has no NaN" },
   { "setp.nan.u32 %p1, %r1, %r2;", "the comparison nan is for floats only: an integer has no NaN" },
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

/*
 * The type of a source register must be the type of the instruction: NIR
 * checks the size of a value but not whether it is a float or an integer,
 * so a float operation on an integer register would add the bit patterns
 * as if they were floats.  A register of an untyped bit vector (the .b
 * types) holds a value of any kind of that width: the PTX of the NVPTX
 * back-end declares the float values of a kernel that way.
 */
static void
test_operand_types(void)
{
   static const char head[] =
      ".visible .entry k()\n{\n\t.reg .s32 %r<4>;\n\t.reg .u32 %u<4>;\n"
      "\t.reg .f32 %f<4>;\n\t.reg .f64 %fd<4>;\n\t.reg .b64 %rd<4>;\n"
      "\t.reg .b32 %b<4>;\n";
   void *ctx = ralloc_context(NULL);

   check_error("a float register in an integer operation is refused",
               ralloc_asprintf(ctx, "%s\tadd.s32 %%r1, %%f1, %%f2;\n"
                               "\tret;\n}\n", head),
               "the register %f1 is a f32: the instruction add needs the "
               "type s32");
   check_error("an integer register in a float operation is refused",
               ralloc_asprintf(ctx, "%s\tadd.f32 %%f1, %%r1, %%r2;\n"
                               "\tret;\n}\n", head),
               "the register %r1 is a s32: the instruction add needs the "
               "type f32");
   check_error("a register of another width is refused",
               ralloc_asprintf(ctx, "%s\tadd.f32 %%f1, %%rd1, %%rd2;\n"
                               "\tret;\n}\n", head),
               "the register %rd1 is a b64: the instruction add needs the "
               "type f32");

   /* A bit vector holds a value of any kind of that width. */
   build_sane(ctx, "a bit vector holds a float",
              ralloc_asprintf(ctx, "%s\tadd.f32 %%f1, %%b1, %%b2;\n"
                              "\tret;\n}\n", head));

   ralloc_free(ctx);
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

void
run_arith(void)
{
   test_arith_semantics();
   test_float_exact();
   test_arith_errors();
   test_operand_types();
   test_sreg_defects();
}
