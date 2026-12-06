/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/flow.c: the NIR builder of libnvptx (CloudBSD fork): blocks,
 * branches, returns and the guard of an instruction.
 */

#include "ptx_nir_private.h"

/* A new block at the end of the body of the function. */
nir_block *
ptx_nir_new_block(struct ptx_nir_ctx *ctx)
{
   nir_block *block = nir_block_create(ctx->impl);

   block->cf_node.parent = &ctx->impl->cf_node;
   exec_list_push_tail(&ctx->impl->body, &block->cf_node.node);
   return block;
}

/* The block a label names. */
nir_block *
ptx_nir_find_label(struct ptx_nir_ctx *ctx, const char *name)
{
   return ptx_nir_hash_find(ctx->labels, name);
}

/* bra: the jump to a label. */
static bool
lower_branch(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_block *target;

   if (!ptx_nir_check_form(ctx, insn, 1, false))
      return false;

   target = ptx_nir_find_label(ctx, insn->operands[0].name);
   if (!target) {
      ptx_nir_fail(ctx, insn->line, "the label %s is not defined",
                   insn->operands[0].name);
      return false;
   }

   nir_goto(&ctx->b, target);
   ctx->block = NULL;
   return true;
}

/*
 * ret: the end of a function.  In a function that a call inlined, the end of
 * the function is the block that goes on after the call.
 */
static bool
lower_return(struct ptx_nir_ctx *ctx)
{
   if (ctx->ret_block)
      nir_goto(&ctx->b, ctx->ret_block);
   else
      nir_jump(&ctx->b, nir_jump_return);
   ctx->block = NULL;
   return true;
}

/* The instructions that have a lowering of their own, by name. */
static const struct {
   const char *names[6]; /* the opcodes the lowering takes, NULL ends them */
   bool (*lower)(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);
} ptx_nir_insns[] = {
   { { "mov", "cvta" }, ptx_nir_lower_mov },
   { { "and", "or", "xor", "not", "shl", "shr" }, ptx_nir_lower_bitwise },
   { { "setp" }, ptx_nir_lower_setp },
   { { "cvt" }, ptx_nir_lower_cvt },
   { { "ld", "st" }, ptx_nir_lower_mem },
   { { "bra" }, lower_branch },
   { { "bar", "barrier" }, ptx_nir_lower_bar },
   { { "membar", "fence" }, ptx_nir_lower_fence },
   { { "atom", "red" }, ptx_nir_lower_atom },
   { { "shfl" }, ptx_nir_lower_shfl },
   { { "call" }, ptx_nir_lower_call },
};

/* The instruction of a statement, without its guard. */
static bool
lower_unguarded(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *op = insn->opcode;
   const struct ptx_nir_op *arith;
   unsigned i, j;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_insns); i++) {
      for (j = 0; j < ARRAY_SIZE(ptx_nir_insns[i].names) &&
                  ptx_nir_insns[i].names[j]; j++) {
         if (!strcmp(op, ptx_nir_insns[i].names[j]))
            return ptx_nir_insns[i].lower(ctx, insn);
      }
   }

   arith = ptx_nir_arith_of_name(op);
   if (arith)
      return ptx_nir_lower_arith(ctx, insn, arith);

   if (!strcmp(op, "ret"))
      return lower_return(ctx);

   ptx_nir_fail(ctx, insn->line, "the instruction %s is not supported yet", op);
   return false;
}

/*
 * A guarded instruction runs only when its predicate holds: a jump on the
 * predicate goes to a block that holds the instruction, or past it to the
 * block that goes on.  This is the same for every instruction, a bra and a
 * ret included: they jump or leave inside the block of the guard.
 */
static bool
lower_guarded(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_reg *reg = ptx_nir_find_reg(ctx, insn->guard);
   nir_def *value, *cond;
   nir_block *body, *cont;

   if (!reg) {
      ptx_nir_fail(ctx, insn->line, "the register %s is not declared", insn->guard);
      return false;
   }

   value = nir_load_var(&ctx->b, reg->var);
   if (insn->guard_neg)
      cond = nir_ieq(&ctx->b, value, nir_imm_int(&ctx->b, 0));
   else
      cond = nir_ine(&ctx->b, value, nir_imm_int(&ctx->b, 0));

   body = ptx_nir_new_block(ctx);
   cont = ptx_nir_new_block(ctx);
   nir_goto_if(&ctx->b, body, cond, cont);

   ctx->block = body;
   ctx->b.cursor = nir_after_block(body);
   if (!lower_unguarded(ctx, insn))
      return false;

   /* The instruction may have jumped or left: then nothing falls through. */
   if (ctx->block)
      nir_goto(&ctx->b, cont);

   ctx->block = cont;
   ctx->b.cursor = nir_after_block(cont);
   return true;
}

/* The instruction of a statement. */
bool
ptx_nir_lower_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (insn->guard)
      return lower_guarded(ctx, insn);

   return lower_unguarded(ctx, insn);
}
