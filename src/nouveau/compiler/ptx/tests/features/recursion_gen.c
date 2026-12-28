/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * features/recursion_gen.c: the feature test of libnvptx: random recursive functions against an interpreter of the same program.
 *
 * A function f(x) of a recursion has three objects of a call of its own (o0, o1, o2) and four registers.  It returns 77 for
 * x <= 0; otherwise it runs a random list of operations: store a constant or a register in an object, load an object (whole, or
 * its low half, which makes the object memory), add, read its argument again, store its result (at any place, any number of
 * times, the last store is the result), and call f(x - 1) with an argument object and a result object (the result object is
 * stored by the copy that was called, and read later or not).  The interpreter runs the same list with a frame of its own for
 * every call, as a real call does.  The kernel calls f(1) and f(2): the depth is decided by the constant, three copies at most.
 * Whatever the copies share would show as a value that is not the host's, which is how the three known cases of sharing
 * (a read after a call, a store after the result, a store to the object that received the result) were found by hand.
 */

#include "features_test.h"

#define PROGRAMS 1200
#define MAX_OPS 10
#define OBJECTS 3
#define REGS 4
#define BASE_VALUE 77
#define MAX_CALLS 2

enum op_kind { OP_ST_IMM, OP_ST_REG, OP_LD, OP_LD_HALF, OP_ADD_IMM, OP_ADD_REG, OP_LD_ARG, OP_CALL, OP_RESULT, OP_KINDS };

struct op {
   enum op_kind kind;
   unsigned obj, reg, other, imm;
};

struct program {
   struct op ops[MAX_OPS];
   unsigned nops;
};

static uint32_t
next_word(uint64_t *state)
{
   *state ^= *state << 13;
   *state ^= *state >> 7;
   *state ^= *state << 17;
   return (uint32_t)(*state >> 16);
}

/* The kinds of operation by weight: loads and calls, which read and write the objects the copies could share, come often. */
static enum op_kind
kind_of(uint32_t word)
{
   static const enum op_kind weighted[] = {
      OP_ST_IMM, OP_ST_IMM, OP_ST_REG, OP_ST_REG, OP_LD, OP_LD, OP_LD, OP_LD_HALF, OP_ADD_IMM, OP_ADD_REG, OP_LD_ARG,
      OP_CALL, OP_CALL, OP_CALL, OP_RESULT,
   };

   return weighted[word % ARRAY_SIZE(weighted)];
}

static struct program
make_program(uint64_t *state)
{
   struct program p = { .nops = 3 + next_word(state) % (MAX_OPS - 2) };
   unsigned calls = 0;

   for (unsigned i = 0; i < p.nops; i++) {
      struct op *o = &p.ops[i];

      o->kind = kind_of(next_word(state));
      o->obj = next_word(state) % OBJECTS;
      o->reg = next_word(state) % REGS;
      o->other = next_word(state) % REGS;
      o->imm = 1 + next_word(state) % 250;
      if (o->kind == OP_CALL && calls++ >= MAX_CALLS)
         o->kind = OP_ADD_IMM;
   }
   return p;
}

/* The result object of a call: another object than the argument's. */
static unsigned
result_obj(const struct op *o)
{
   return (o->obj + 1 + o->other % 2) % OBJECTS;
}

/* The interpreter: one frame for every call. */
static uint32_t
run(const struct program *p, uint32_t x)
{
   uint32_t obj[OBJECTS] = { 11, 22, 33 }, r[REGS] = { 1, 2, 3, 4 }, result = 0;
   bool stored = false;

   if ((int32_t)x <= 0)
      return BASE_VALUE;
   for (unsigned i = 0; i < p->nops; i++) {
      const struct op *o = &p->ops[i];

      switch (o->kind) {
      case OP_ST_IMM: obj[o->obj] = o->imm; break;
      case OP_ST_REG: obj[o->obj] = r[o->reg]; break;
      case OP_LD: r[o->reg] = obj[o->obj]; break;
      case OP_LD_HALF: r[o->reg] = obj[o->obj] & 0xffff; break;
      case OP_ADD_IMM: r[o->reg] += o->imm; break;
      case OP_ADD_REG: r[o->reg] += r[o->other]; break;
      case OP_LD_ARG: r[o->reg] = x; break;
      case OP_CALL:
         obj[o->obj] = x - 1;
         obj[result_obj(o)] = run(p, x - 1);
         break;
      case OP_RESULT: result = r[o->reg]; stored = true; break;
      default: break;
      }
   }
   return stored ? result : r[0];
}

static void
emit_op(char **text, void *ctx, const struct op *o)
{
   switch (o->kind) {
   case OP_ST_IMM: ralloc_asprintf_append(text, "\tst.param.b32 [o%u], %u;\n", o->obj, o->imm); break;
   case OP_ST_REG: ralloc_asprintf_append(text, "\tst.param.b32 [o%u], %%r%u;\n", o->obj, o->reg); break;
   case OP_LD: ralloc_asprintf_append(text, "\tld.param.b32 %%r%u, [o%u];\n", o->reg, o->obj); break;
   case OP_LD_HALF:
      ralloc_asprintf_append(text, "\tld.param.b16 %%h1, [o%u];\n\tcvt.u32.u16 %%r%u, %%h1;\n", o->obj, o->reg);
      break;
   case OP_ADD_IMM: ralloc_asprintf_append(text, "\tadd.u32 %%r%u, %%r%u, %u;\n", o->reg, o->reg, o->imm); break;
   case OP_ADD_REG: ralloc_asprintf_append(text, "\tadd.u32 %%r%u, %%r%u, %%r%u;\n", o->reg, o->reg, o->other); break;
   case OP_LD_ARG: ralloc_asprintf_append(text, "\tld.param.b32 %%r%u, [a];\n", o->reg); break;
   case OP_CALL:
      ralloc_asprintf_append(text, "\tst.param.b32 [o%u], %%r5;\n\tcall.uni (o%u), f, (o%u);\n", o->obj, result_obj(o), o->obj);
      break;
   case OP_RESULT: ralloc_asprintf_append(text, "\tst.param.b32 [rv], %%r%u;\n", o->reg); break;
   default: break;
   }
   (void)ctx;
}

/* The function of the program and the kernel that calls it with n. */
static char *
module_of(void *ctx, const struct program *p, unsigned n)
{
   char *text = ralloc_strdup(ctx, ".func (.param .b32 rv) f(.param .b32 a)\n{\n\t.reg .pred %p<2>;\n\t.reg .b32 %r<8>;\n"
                                   "\t.reg .b16 %h<2>;\n\tld.param.b32 %r4, [a];\n\tsetp.le.s32 %p1, %r4, 0;\n\t@%p1 bra BASE;\n"
                                   "\t{\n\t.param .b32 o0;\n\t.param .b32 o1;\n\t.param .b32 o2;\n"
                                   "\tmov.b32 %r0, 1;\n\tmov.b32 %r1, 2;\n\tmov.b32 %r2, 3;\n\tmov.b32 %r3, 4;\n"
                                   "\tst.param.b32 [o0], 11;\n\tst.param.b32 [o1], 22;\n\tst.param.b32 [o2], 33;\n"
                                   "\tsub.s32 %r5, %r4, 1;\n");
   bool stored = false;

   for (unsigned i = 0; i < p->nops; i++) {
      emit_op(&text, ctx, &p->ops[i]);
      stored |= p->ops[i].kind == OP_RESULT;
   }
   if (!stored)
      ralloc_asprintf_append(&text, "\tst.param.b32 [rv], %%r0;\n");
   ralloc_asprintf_append(&text, "\tret;\n\t}\nBASE:\n\tmov.b32 %%r6, %u;\n\tst.param.b32 [rv], %%r6;\n\tret;\n}\n", BASE_VALUE);
   ralloc_asprintf_append(&text, ".visible .entry k(.param .u64 p)\n{\n\t.reg .b64 %%rd<2>;\n\t.reg .b32 %%r<4>;\n"
                                 "\tld.param.u64 %%rd1, [p];\n\tmov.b32 %%r1, %u;\n"
                                 "\t{\n\t.param .b32 param0;\n\t.param .b32 retval0;\n\tst.param.b32 [param0], %%r1;\n"
                                 "\tcall.uni (retval0), f, (param0);\n\tld.param.b32 %%r2, [retval0];\n\t}\n"
                                 "\tst.global.b32 [%%rd1], %%r2;\n\tret;\n}\n", n);
   return text;
}

enum outcome { RIGHT, REFUSED_FOR_MEMORY, WRONG };

/*
 * An argument object that is also read as a half is memory, and the evaluator (and the folding) does not follow what memory
 * holds: the depth of the recursion is then not decided by constants and the kernel is refused, by name.  That is the only
 * refusal a random program may have, and only when it has such an object.
 */
static bool
argument_is_memory(const struct program *p)
{
   for (unsigned i = 0; i < p->nops; i++) {
      for (unsigned k = 0; k < p->nops; k++) {
         if (p->ops[i].kind == OP_CALL && p->ops[k].kind == OP_LD_HALF && p->ops[k].obj == p->ops[i].obj)
            return true;
      }
   }
   return false;
}

/* The value the kernel stores, after the folding of the constants (the evaluator has no phi): compared with the interpreter's. */
static enum outcome
eval_folded(void *ctx, const struct program *p, unsigned depth, unsigned *shown, unsigned program)
{
   uint32_t want = run(p, depth), got = 0;
   struct ptx_diag diag = { 0 };
   nir_shader *s = lower_full(ctx, module_of(ctx, p, depth), "k", NULL, &diag);
   nir_intrinsic_instr *st;
   struct ev e = { 0 };
   bool ok = false;

   if (!s && argument_is_memory(p) && strstr(diag.msg, "the depth is not decided by constants"))
      return REFUSED_FOR_MEMORY;
   if (s) {
      fold_all(s);
      st = find_intr(s, nir_intrinsic_store_global, 0);
      e.shader = s;
      if (st) {
         got = (uint32_t)ev_def(&e, st->src[0].ssa);
         ok = !e.bad && got == want;
      }
   }
   if (!ok && (*shown)++ < PTX_TEST_MAX_FAILURES)
      printf("# random recursion %u of depth %u: got %#x want %#x (%s)\n", program, depth, got, want, s ? "wrong value" : diag.msg);
   return ok ? RIGHT : WRONG;
}

static void
test_random_recursions(void)
{
   uint64_t state = 0x9e3779b97f4a7c15ull;
   unsigned counts[3] = { 0 }, shown = 0, total = 0, with_calls = 0;

   for (unsigned i = 0; i < PROGRAMS; i++) {
      struct program p = make_program(&state);

      for (unsigned k = 0; k < p.nops; k++)
         with_calls += p.ops[k].kind == OP_CALL;
      for (unsigned n = 1; n <= 2; n++) {
         void *ctx = ralloc_context(NULL);

         counts[eval_folded(ctx, &p, n, &shown, i)]++;
         total++;
         ralloc_free(ctx);
      }
   }
   check(counts[WRONG] == 0, "random recursive functions with objects of a call of their own give the value of the interpreter",
         "%u of %u are wrong", counts[WRONG], total);
   check(counts[RIGHT] > total / 2, "most random recursive functions are built and right",
         "%u built and right, %u refused for a memory argument, of %u", counts[RIGHT], counts[REFUSED_FOR_MEMORY], total);
   check(with_calls > PROGRAMS / 2, "the random programs call themselves", "%u calls in %u programs", with_calls, PROGRAMS);
   printf("# random recursions: %u built and right, %u refused for a memory argument, %u wrong, of %u\n", counts[RIGHT],
          counts[REFUSED_FOR_MEMORY], counts[WRONG], total);
}

void
run_recursion_gen(void)
{
   test_random_recursions();
}
