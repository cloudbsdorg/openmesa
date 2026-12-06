/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * parse/samples.c: the parser test of libnvptx: the sample modules vector_add and reduce_sum.
 */

#include "parse_test.h"

/* The two fixtures that our clang 23 produced. */
static void
test_vector_add_module(const struct ptx_module *m)
{
   check(m->version_major == 9 && m->version_minor == 0,
         "vector_add: the version is 9.0", "got %u.%u",
         m->version_major, m->version_minor);

   check(m->ntargets == 1 && m->targets[0].sm == 120 &&
         m->targets[0].suffix == 0 &&
         strcmp(m->targets[0].name, "sm_120") == 0,
         "vector_add: the target is sm_120", "got %u targets", m->ntargets);

   check(m->address_size == 64, "vector_add: the address size is 64",
         "got %u", m->address_size);

   check(m->nfuncs == 1, "vector_add: one function", "got %u", m->nfuncs);
}

/* The parameters of the vector_add entry. */
static void
test_vector_add_params(const struct ptx_decl *p)
{
   check(p[0].type == PTX_TYPE_U64 && p[0].is_ptr && p[0].align == 1 &&
         p[1].type == PTX_TYPE_U64 && p[1].is_ptr && p[1].align == 1 &&
         p[2].type == PTX_TYPE_U64 && p[2].is_ptr && p[2].align == 1 &&
         p[3].type == PTX_TYPE_U32 && !p[3].is_ptr,
         "vector_add: three .u64 .ptr .align 1 and one .u32 parameter",
         "got %u %u %u %u", p[0].type, p[1].type, p[2].type, p[3].type);
}

/* The .reg declarations of the vector_add entry. */
static void
test_vector_add_regs(const struct ptx_func *f)
{
   unsigned counts[3] = {0, 0, 0};
   unsigned n = 0, i;

   /* Time: O(n) Space: O(1) */
   for (i = 0; i < f->nstmts && n < 3; i++) {
      const struct ptx_stmt *s = &f->stmts[i];

      if (s->kind == PTX_STMT_DECL && s->u.decl.space == PTX_SPACE_REG)
         counts[n++] = s->u.decl.param_count;
   }
   check(n == 3 && counts[0] == 2 && counts[1] == 9 && counts[2] == 11,
         "vector_add: the three .reg declarations count 2, 9 and 11",
         "got %u declarations: %u %u %u", n, counts[0], counts[1], counts[2]);
}

/* The function of the vector_add module. */
static void
test_vector_add_func(const struct ptx_func *f)
{
   check(f->is_entry, "vector_add: it is an entry", "");
   check(strcmp(f->name, "_Z4vaddPKfS0_Pfi") == 0,
         "vector_add: the name is _Z4vaddPKfS0_Pfi", "got %s", f->name);
   check(f->nparams == 4, "vector_add: four parameters", "got %u",
         f->nparams);

   if (f->nparams == 4)
      test_vector_add_params(f->params);

   test_vector_add_regs(f);
}

/* The instructions of the vector_add module. */
static void
test_vector_add_insns(const struct ptx_module *m)
{
   const struct ptx_insn *insn;

   insn = find_insn_opcode(m, "bra", "%p1");
   check(insn != NULL && !insn->guard_neg,
         "vector_add: the guarded bra is guarded by %p1", "");

   check(has_label(m, "$L__BB0_2"), "vector_add: the label $L__BB0_2 is there",
         "");

   /* ld.global.b32 %r6, [%rd3]; */
   insn = find_ld_global_b32(m);
   check(insn != NULL, "vector_add: there is an ld.global.b32", "");
   if (insn) {
      check(insn->noperands == 2 &&
            insn->operands[1].kind == PTX_OPERAND_ADDRESS &&
            insn->operands[1].base != NULL &&
            insn->operands[1].base->kind == PTX_OPERAND_REG &&
            strcmp(insn->operands[1].base->name, "%rd3") == 0 &&
            insn->operands[1].offset == 0,
            "vector_add: ld.global.b32 reads [%rd3]", "got %u operands",
            insn->noperands);
   }
}

static void
test_vector_add(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_file(ctx, "vector_add.ptx", &diag);

   if (!m) {
      check(false, "vector_add.ptx parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }
   check(true, "vector_add.ptx parses", "");

   test_vector_add_module(m);

   if (m->nfuncs == 1)
      test_vector_add_func(&m->funcs[0]);

   test_vector_add_insns(m);

   ralloc_free(ctx);
}

/* The functions of the reduce_sum module. */
static void
test_reduce_sum_funcs(const struct ptx_module *m)
{
   const struct ptx_decl *shared;

   check(m->nfuncs == 2, "reduce_sum: two entries", "got %u", m->nfuncs);

   shared = find_shared_decl(m);
   check(shared != NULL && shared->align == 4 &&
         shared->type == PTX_TYPE_B8 && shared->count == 1024,
         "reduce_sum: the .shared .align 4 .b8 array holds 1024 elements", "");
}

/* The instructions of the reduce_sum module. */
static void
test_reduce_sum_insns(const struct ptx_module *m)
{
   const struct ptx_insn *insn;

   insn = find_insn_opcode(m, "bra", "%p2");
   check(insn != NULL && insn->guard_neg,
         "reduce_sum: @!%p2 is a negated guard", "");

   insn = find_insn_opcode(m, "shfl", NULL);
   check(insn != NULL && insn->nmodifiers == 3 &&
         strcmp(insn->modifiers[0], "sync") == 0 &&
         strcmp(insn->modifiers[1], "down") == 0 &&
         strcmp(insn->modifiers[2], "b32") == 0,
         "reduce_sum: there is a shfl.sync.down.b32", "");
   if (insn) {
      /* shfl.sync.down.b32 %r11, %r10, 16, 31, -1; */
      check(insn->noperands == 5 &&
            insn->operands[4].kind == PTX_OPERAND_IMM_INT &&
            insn->operands[4].imm == -1,
            "reduce_sum: shfl.sync.down.b32 has four source operands and -1",
            "got %u operands", insn->noperands);
   }

   insn = find_insn_kind(m, "mov", NULL, PTX_OPERAND_IMM_FLOAT);
   check(insn != NULL && insn->operands[1].fwidth == 32 &&
         insn->operands[1].fbits == 0,
         "reduce_sum: 0f00000000 is a 32-bit float with the bits 0", "");

   insn = find_insn_kind(m, "mov", "b64", PTX_OPERAND_SYMBOL);
   check(insn != NULL &&
         strcmp(insn->operands[1].name, "_ZZ10reduce_sumPKfPfiE4part") == 0,
         "reduce_sum: mov.b64 takes the symbol _ZZ10reduce_sumPKfPfiE4part",
         "");
}

static void
test_reduce_sum(void)
{
   void *ctx = ralloc_context(NULL);
   struct ptx_diag diag;
   struct ptx_module *m = parse_file(ctx, "reduce_sum.ptx", &diag);

   if (!m) {
      check(false, "reduce_sum.ptx parses",
            "%s at %u:%u", diag.msg, diag.line, diag.col);
      ralloc_free(ctx);
      return;
   }
   check(true, "reduce_sum.ptx parses", "");

   test_reduce_sum_funcs(m);
   test_reduce_sum_insns(m);

   ralloc_free(ctx);
}

void
run_samples(void)
{
   test_vector_add();
   test_reduce_sum();
}
