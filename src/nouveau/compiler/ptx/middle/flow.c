/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/flow.c: the NIR builder of libnvptx (CloudBSD fork): blocks,
 * branches, returns and the guard of an instruction.
 */

#include "ptx_nir_insns.h"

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

   if (!ptx_nir_note_jump(ctx, insn->operands[0].name, insn->line))
      return false;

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
   if (ctx->ret_block) {
      /* The slots at this ret join with the ones at the other rets. */
      ptx_nir_spills_join(ctx, &ctx->ret_spills);
      nir_goto(&ctx->b, ctx->ret_block);
   }
   else
      nir_jump(&ctx->b, nir_jump_return);
   ctx->block = NULL;
   return true;
}

/*
 * trap and brkpt: the BPT instruction with the TRAP mode.  The trap ends the
 * program, so the block ends and a branch to itself follows it (the tail that
 * keeps a thread at the trap); the code after it in the PTX is unreachable
 * and is lowered into a block nothing enters.  brkpt raises the breakpoint
 * and the code after it continues, with no tail.
 */
static bool
lower_trap(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool is_brkpt = !strcmp(insn->opcode, "brkpt");
   nir_block *loop;
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 0, false))
      return false;

   /*
    * A conditional brkpt that continues needs the threads that did not take
    * the breakpoint to come together again around it, which this builder does
    * not build, so the form is refused rather than emitted in a shape the
    * hardware does not run as written.  The guard is the guard of the
    * instruction whatever the way the instruction is reached.
    */
   if (is_brkpt && insn->guard) {
      ptx_nir_fail(ctx, insn->line, "the conditional brkpt is not "
                    "supported yet: the threads that skip it must come "
                    "together again around it, and this compiler does not "
                    "build that; write the brkpt without a guard, or branch "
                    "around it");
      return false;
   }

   /* trap and brkpt take no modifier (PTX ISA: trap; and brkpt;). */
   for (i = 0; i < insn->nmodifiers; i++) {
      ptx_nir_fail(ctx, insn->line,
                   "the modifier %s of the instruction %s is not supported yet",
                   insn->modifiers[i], insn->opcode);
      return false;
   }

   if (is_brkpt) {
      nir_trap_nv(&ctx->b);
      return true;
   }

   /*
    * The trap and the tail are one block that branches to itself: the BPT
    * followed by a branch to the BPT.  The block is entered from the code
    * before it and nothing leaves it.
    */
   loop = ptx_nir_new_block(ctx);
   nir_goto(&ctx->b, loop);
   ctx->block = loop;
   ctx->b.cursor = nir_after_block(loop);
   nir_trap_nv(&ctx->b);
   nir_goto(&ctx->b, loop);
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
   { { "clz", "popc", "bfind" }, ptx_nir_lower_count },
   { { "prmt" }, ptx_nir_lower_prmt },
   { { "setp" }, ptx_nir_lower_setp },
   { { "cvt" }, ptx_nir_lower_cvt },
   { { "ld", "st" }, ptx_nir_lower_mem },
   { { "cp" }, ptx_nir_lower_cp },
   { { "bra" }, lower_branch },
   { { "bar", "barrier" }, ptx_nir_lower_bar },
   { { "membar", "fence" }, ptx_nir_lower_fence },
   { { "atom", "red" }, ptx_nir_lower_atom },
   { { "shfl" }, ptx_nir_lower_shfl },
   { { "brx" }, ptx_nir_lower_brx_idx },
   { { "ldmatrix" }, ptx_nir_lower_ldmatrix },
   { { "mma" }, ptx_nir_lower_mma },
   { { "vsub4" }, ptx_nir_lower_vsub4 },
   { { "vset4" }, ptx_nir_lower_vset4 },
   { { "vote" }, ptx_nir_lower_vote },
   { { "redux" }, ptx_nir_lower_redux },
   { { "call" }, ptx_nir_lower_call },
   { { "neg" }, ptx_nir_lower_neg },
   { { "abs" }, ptx_nir_lower_abs },
   { { "selp" }, ptx_nir_lower_selp },
   { { "bfe" }, ptx_nir_lower_bfe },
   { { "dp4a" }, ptx_nir_lower_dot },
   { { "rcp" }, ptx_nir_lower_rcp },
   { { "sqrt" }, ptx_nir_lower_sqrt },
   { { "ex2", "lg2", "rsqrt" }, ptx_nir_lower_exp_log },
   { { "sin", "cos" }, ptx_nir_lower_sincos },
   { { "tanh" }, ptx_nir_lower_tanh },
   { { "copysign" }, ptx_nir_lower_copysign },
   { { "trap", "brkpt" }, lower_trap },
   { { "mapa" }, ptx_nir_lower_mapa },
   { { "getctarank" }, ptx_nir_lower_getctarank },
   { { "match" }, ptx_nir_lower_match },
   { { "nanosleep" }, ptx_nir_lower_nanosleep },
   { { "griddepcontrol" }, ptx_nir_lower_griddepcontrol },
};

/* The instruction of a statement, without its guard. */
static bool
lower_unguarded(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_lowering lowering;
   bool split;
   bool done = ptx_nir_split_access(ctx, insn, &split, lower_unguarded);

   /* CloudBSD fork: an access through the selp of two addresses is built twice (splitaddr.c). */
   if (split)
      return done;

   if (!ptx_nir_find_lowering(insn->opcode, &lowering)) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s is not supported yet",
                   insn->opcode);
      return false;
   }

   switch (lowering.kind) {
   case PTX_NIR_LOWERING_INSN:
      return lowering.insn(ctx, insn);
   case PTX_NIR_LOWERING_RET:
      return lower_return(ctx);
   case PTX_NIR_LOWERING_ARITH: {
      bool done;

      /* the packed f32 forms and min or max of three inputs have builders of their own (f32x2.c) */
      if (ptx_nir_lower_special_arith(ctx, insn, &done))
         return done;
      return ptx_nir_lower_arith(ctx, insn, lowering.arith);
   }
   }

   /* Every kind has a case above; a new kind without one is a bug of the table. */
   UNREACHABLE("a kind of lowering with no case");
}

/*
 * The one place that knows which opcode the builder lowers, and how.  The
 * build and the dry run both ask it, so the two cannot disagree.
 */
bool
ptx_nir_find_lowering(const char *opcode, struct ptx_nir_lowering *out)
{
   unsigned i, j;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_insns); i++) {
      for (j = 0; j < ARRAY_SIZE(ptx_nir_insns[i].names) &&
                  ptx_nir_insns[i].names[j]; j++) {
         if (!strcmp(opcode, ptx_nir_insns[i].names[j])) {
            out->kind = PTX_NIR_LOWERING_INSN;
            out->insn = ptx_nir_insns[i].lower;
            return true;
         }
      }
   }

   if (!strcmp(opcode, "ret")) {
      out->kind = PTX_NIR_LOWERING_RET;
      return true;
   }

   out->arith = ptx_nir_arith_of_name(opcode);
   if (out->arith) {
      out->kind = PTX_NIR_LOWERING_ARITH;
      return true;
   }

   return false;
}

/*
 * Does the builder have a lowering of this opcode?  The dry run of the
 * compiler asks it about every instruction form a module uses, so that the
 * forms the builder cannot lower are known without a build.
 *
 * The answer is about the opcode, not about the form: a form of an opcode
 * the builder lowers may still be refused (a state space a load does not
 * name, a type the builder has no value for).  The dry run does not find
 * those; a compiler run does.
 */
bool
ptx_nir_op_lowered(const char *opcode)
{
   struct ptx_nir_lowering lowering;

   return ptx_nir_find_lowering(opcode, &lowering);
}

/* The .branchtargets of a label, or NULL when it has none. */
const struct ptx_branchtargets *
ptx_nir_label_targets(struct ptx_nir_ctx *ctx, const char *name)
{
   return ptx_nir_hash_find(ctx->label_targets, name);
}

/*
 * brx.idx{.uni} index, tlist: a branch to the label that the index names in
 * the .branchtargets list of tlist.  The ISA: the branch is undefined when
 * the index is not below the length of the list, so the chain of tests ends
 * in a fall through (the code after the instruction) for such an index.
 */
bool
ptx_nir_lower_brx_idx(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const struct ptx_branchtargets *targets;
   struct ptx_nir_ty ty32 = { 32, false, false, PTX_TYPE_U32 };
   nir_def *index;
   unsigned i;

   if (!ptx_nir_check_form(ctx, insn, 2, false))
      return false;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (strcmp(insn->modifiers[i], "idx") &&
          strcmp(insn->modifiers[i], "uni")) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction brx "
                               "is not supported: use brx.idx or brx.idx.uni",
                      insn->modifiers[i]);
         return false;
      }
   }

   if (insn->operands[1].kind != PTX_OPERAND_SYMBOL) {
      ptx_nir_fail(ctx, insn->line, "the target list of brx.idx is not a label: "
                            "use a label that declares a .branchtargets list");
      return false;
   }

   targets = ptx_nir_label_targets(ctx, insn->operands[1].name);
   if (!targets) {
      ptx_nir_fail(ctx, insn->line, "the label %s has no .branchtargets: add a "
                            ".branchtargets declaration to it",
                   insn->operands[1].name);
      return false;
   }

   index = ptx_nir_operand_value(ctx, &insn->operands[0], &ty32, insn);
   if (!index)
      return false;

   for (i = 0; i < targets->nnames; i++) {
      nir_block *target = ptx_nir_find_label(ctx, targets->names[i]);
      nir_block *next;

      if (!target) {
         ptx_nir_fail(ctx, insn->line, "the branch target %s is not defined: "
                               "define it or remove it from the .branchtargets "
                               "list", targets->names[i]);
         return false;
      }

      if (!ptx_nir_note_jump(ctx, targets->names[i], insn->line))
         return false;

      next = ptx_nir_new_block(ctx);
      nir_goto_if(&ctx->b, target,
                  nir_ieq_imm(&ctx->b, index, (int)i), next);
      ctx->block = next;
      ctx->b.cursor = nir_after_block(next);
   }

   return true;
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
   struct ptx_nir_reg *dst = NULL;
   struct ptx_nir_spill_set slots = { 0 };
   unsigned spill_gen;
   enum ptx_nir_space space_before = PTX_NIR_NSPACES;
   bool conflict_before = false, forgotten_before = false;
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

   /* The register the instruction writes: its space is the space of one way only. */
   if (insn->noperands > 0 && insn->operands[0].kind == PTX_OPERAND_REG)
      dst = ptx_nir_find_reg(ctx, insn->operands[0].name);
   if (dst) {
      space_before = dst->space;
      conflict_before = dst->space_conflict;
      forgotten_before = dst->forgotten;
   }

   ptx_nir_spills_save(ctx, &slots);
   spill_gen = ctx->spill_gen;

   ctx->block = body;
   ctx->b.cursor = nir_after_block(body);
   if (!lower_unguarded(ctx, insn))
      return false;

   /* A store under the guard joins with the slots as they were without it. */
   if (spill_gen != ctx->spill_gen) {
      ptx_nir_spills_join(ctx, &slots);
      ptx_nir_spills_restore(ctx, &slots);
   }
   ptx_nir_spills_free(&slots);

   /*
    * CloudBSD fork: when the guard is false the register keeps what it held,
    * so a write that changes the space of an address leaves it with two
    * spaces after the guard: it has none (joins.c).
    */
   if (dst && (dst->space != space_before ||
               dst->space_conflict != conflict_before)) {
      dst->space = PTX_NIR_NSPACES;
      dst->space_conflict = true;
   }

   /* A write under a guard does not give a forgotten register a value. */
   if (dst && forgotten_before)
      dst->forgotten = true;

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
   /* CloudBSD fork: a modifier that ld, st, mov and cvta give no meaning (.rzi, .rna, .sat) is refused, not dropped. */
   if ((ptx_nir_is_op(insn, "ld") || ptx_nir_is_op(insn, "st") || ptx_nir_is_op(insn, "mov") ||
        ptx_nir_is_op(insn, "cvta")) && !ptx_nir_refuse_modifiers(ctx, insn, false))
      return false;

   /*
    * CloudBSD fork: an instruction with a fixed set of modifiers refuses
    * another word, with the form and the line, instead of ignoring it: ret
    * takes .uni and no operand, cvta takes .to, a state space and a type.
    */
   if (ptx_nir_is_op(insn, "ret")) {
      if (!ptx_nir_refuse_foreign_modifiers(ctx, insn, (const char *const[]){ "uni" },
                                            1, false))
         return false;
      if (insn->noperands != 0) {
         ptx_nir_fail(ctx, insn->line, "the instruction ret takes no operand, not %u",
                      insn->noperands);
         return false;
      }
   }
   if (ptx_nir_is_op(insn, "cvta") &&
       !ptx_nir_refuse_foreign_modifiers(ctx, insn,
                                         (const char *const[]){ "to", "global", "shared", "shared::cta",
                                                                "local", "const", "param" },
                                         7, false))
      return false;

   /* An instruction that has no .ftz form is refused when it names one. */
   if (!ptx_nir_refuse_ftz(ctx, insn))
      return false;

   /*
    * CloudBSD fork: a register that no way reads at a label is forgotten
    * there (live.c).  Reading it before a write is what the analysis says
    * does not happen, and it is refused as the read of an unset register.
    */
   const char *gone = ptx_nir_forgotten_read(ctx, insn);
   if (gone) {
      ptx_nir_fail(ctx, insn->line, "the register %s is read by %s before it "
                            "is written, but the liveness of the registers "
                            "found that nothing reads it after the last label "
                            "where it was not live: its value is not known here",
                   gone, insn->opcode);
      return false;
   }

   if (insn->guard)
      return lower_guarded(ctx, insn);

   return lower_unguarded(ctx, insn);
}
