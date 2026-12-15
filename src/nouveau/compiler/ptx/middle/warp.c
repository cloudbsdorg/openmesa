/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/warp.c: the NIR builder of libnvptx (CloudBSD fork): the warp
 * forms bar.warp.sync, activemask and match.sync, and exit and prefetch.
 *
 * NAK's model of the warp is maximal convergence: the threads of a warp that
 * are active at a point stay together, and reconverge at the end of the
 * construct that split them.  What the ISA asks of these instructions is
 * what that model gives, except where the text says otherwise:
 *
 *   bar.warp.sync  a NIR barrier of the subgroup.  NAK drops the execution
 *                  part of a subgroup barrier (the threads are converged
 *                  already) and keeps its memory part, a CTA membar, which is
 *                  the ordering the ISA asks.  NAK has no barrier among a
 *                  subset of a warp: a member mask is taken as the threads
 *                  that run the instruction, as shfl.sync does.
 *   activemask     the ballot of true: the threads that run the instruction
 *   match.sync     NAK's match over the active threads, with the member mask
 *                  applied; the threads of the mask that have exited are not
 *                  active, so they take no part, as the ISA says
 *   exit           the end of the thread: a return from the kernel
 *   prefetch       a hint with no effect on the program: NAK has no
 *                  instruction for it and it lowers to nothing, after its
 *                  address is checked
 */

#include "ptx_nir_private.h"

/* The type of a member mask and of the 32-bit match value. */
static const struct ptx_nir_ty ty_b32 = { 32, false, false, PTX_TYPE_B32 };
static const struct ptx_nir_ty ty_b64 = { 64, false, false, PTX_TYPE_B64 };

/* The lanes of a warp, and the bits of the mask that hold them. */
#define WARP_LANES 32

/* The destination of an instruction is a register, or a sink to skip. */
static bool
store_dest(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           const struct ptx_operand *op, nir_def *value)
{
   if (op->kind == PTX_OPERAND_SINK)
      return true;
   return ptx_nir_store_to_reg(ctx, op->name, value, insn->line);
}

/* The register of a destination holds 32 bits and is not a float. */
static bool
check_mask_dest(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_operand *op)
{
   struct ptx_nir_reg *reg;

   if (op->kind == PTX_OPERAND_SINK)
      return true;
   if (op->kind != PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line, "the destination of %s is not a register",
                   insn->opcode);
      return false;
   }
   reg = ptx_nir_find_reg(ctx, op->name);
   if (!reg || !ptx_nir_reg_is_int32(reg)) {
      ptx_nir_fail(ctx, insn->line, "the destination %s of %s needs a 32-bit "
                            "integer register", op->name, insn->opcode);
      return false;
   }
   return true;
}

/*
 * bar.warp.sync membermask.  The ISA also says the threads of the mask see
 * each other's stores after the barrier: that is the memory part of the
 * barrier, over shared and global memory.
 */
bool
ptx_nir_lower_bar_warp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned i, nwarp = 0, nsync = 0;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "warp")) {
         nwarp++;
      } else if (!strcmp(m, "sync")) {
         nsync++;
      } else {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of bar.warp.sync is not "
                               "supported: the form is bar.warp.sync "
                               "membermask", m);
         return false;
      }
   }
   if (nsync == 0) {
      ptx_nir_fail(ctx, insn->line, "bar.warp needs .sync: the form is "
                            "bar.warp.sync membermask");
      return false;
   }
   if (nwarp != 1 || nsync != 1) {
      ptx_nir_fail(ctx, insn->line, "bar.warp.sync names each of .warp and "
                            ".sync once");
      return false;
   }
   if (!ptx_nir_check_form(ctx, insn, 1, false))
      return false;

   /* The mask is read to check it: NAK takes it as the running threads. */
   if (!ptx_nir_operand_value(ctx, &insn->operands[0], &ty_b32, insn))
      return false;

   nir_barrier(&ctx->b, .execution_scope = SCOPE_SUBGROUP,
               .memory_scope = SCOPE_SUBGROUP,
               .memory_semantics = NIR_MEMORY_ACQ_REL,
               .memory_modes = nir_var_mem_shared | nir_var_mem_global);
   return true;
}

/* activemask.b32 d: the threads of the warp that run the instruction. */
bool
ptx_nir_lower_activemask(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (insn->nmodifiers != 1 || strcmp(insn->modifiers[0], "b32")) {
      ptx_nir_fail(ctx, insn->line, "the instruction activemask takes the type "
                            ".b32 and no other modifier");
      return false;
   }
   if (!ptx_nir_check_form(ctx, insn, 1, true) ||
       !check_mask_dest(ctx, insn, &insn->operands[0]))
      return false;

   return store_dest(ctx, insn, &insn->operands[0],
                     nir_ballot(&ctx->b, 1, WARP_LANES,
                                nir_imm_true(&ctx->b)));
}

/* What the modifiers of match.sync say. */
struct match_form {
   bool all, sync;
   const struct ptx_nir_ty *ty;
};

/* How many times a modifier is named. */
static unsigned
count_modifier(const struct ptx_insn *insn, const char *mod)
{
   unsigned i, n = 0;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (!strcmp(insn->modifiers[i], mod))
         n++;
   }
   return n;
}

static bool
match_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           struct match_form *f)
{
   bool any = false;
   unsigned i;

   memset(f, 0, sizeof(*f));
   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "any")) {
         any = true;
      } else if (!strcmp(m, "all")) {
         f->all = true;
      } else if (!strcmp(m, "sync")) {
         f->sync = true;
      } else if (!strcmp(m, "b32") && !f->ty) {
         f->ty = &ty_b32;
      } else if (!strcmp(m, "b64") && !f->ty) {
         f->ty = &ty_b64;
      } else {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of match is not "
                               "supported: the form is match.{any,all}.sync."
                               "{b32,b64}", m);
         return false;
      }
   }

   if (count_modifier(insn, "any") + count_modifier(insn, "all") > 1 ||
       count_modifier(insn, "sync") > 1) {
      ptx_nir_fail(ctx, insn->line, "match names one mode (.any or .all) and "
                            ".sync once");
      return false;
   }
   if (any == f->all || !f->sync || !f->ty) {
      ptx_nir_fail(ctx, insn->line, "the instruction match needs one mode (.any "
                            "or .all), .sync and a type (.b32 or .b64)");
      return false;
   }
   return true;
}

/*
 * match.any.sync.type d, a, membermask: the threads of the mask whose value
 * of a is the same as this thread's.  match.all.sync.type d[|p], a,
 * membermask: the whole mask when every thread of it has the same value (and
 * p is true), 0 otherwise.  The threads that took part are those of the
 * mask that run the instruction: one that has exited has no value to
 * compare.
 */
bool
ptx_nir_lower_match(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_builder *b = &ctx->b;
   struct match_form f;
   unsigned first, nsrc;
   nir_def *val, *mask, *same, *take, *ok;

   if (!match_form(ctx, insn, &f))
      return false;

   if (insn->dest_pair && !f.all) {
      ptx_nir_fail(ctx, insn->line, "match.any.sync has no predicate result: "
                            "only match.all.sync takes d|p");
      return false;
   }

   first = insn->dest_pair ? 2 : 1;
   nsrc = first + 2;
   if (!ptx_nir_check_form(ctx, insn, nsrc, false) ||
       !check_mask_dest(ctx, insn, &insn->operands[0]))
      return false;

   if (insn->dest_pair) {
      const struct ptx_operand *p = &insn->operands[1];

      if (p->kind != PTX_OPERAND_SINK &&
          (p->kind != PTX_OPERAND_REG ||
           !ptx_nir_find_reg(ctx, p->name) ||
           ptx_nir_find_reg(ctx, p->name)->type != PTX_TYPE_PRED)) {
         ptx_nir_fail(ctx, insn->line, "the second destination of match.all.sync "
                               "is a .pred register or the sink");
         return false;
      }
   }

   val = ptx_nir_operand_value(ctx, &insn->operands[first], f.ty, insn);
   mask = ptx_nir_operand_value(ctx, &insn->operands[first + 1], &ty_b32, insn);
   if (!val || !mask)
      return false;

   /* The threads of the mask that run the instruction. */
   take = nir_iand(b, mask, nir_ballot(b, 1, WARP_LANES, nir_imm_true(b)));
   same = nir_iand(b, nir_match_any_nv(b, WARP_LANES, val), take);

   if (!f.all)
      return store_dest(ctx, insn, &insn->operands[0], same);

   ok = nir_ieq(b, same, take);
   if (!store_dest(ctx, insn, &insn->operands[0],
                   nir_bcsel(b, ok, take, nir_imm_int(b, 0))))
      return false;
   return !insn->dest_pair ||
          store_dest(ctx, insn, &insn->operands[1], nir_b2i32(b, ok));
}

/* exit: the end of the thread, wherever it is: a return from the kernel. */
bool
ptx_nir_lower_exit(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (insn->nmodifiers) {
      ptx_nir_fail(ctx, insn->line, "the modifier %s of exit is not supported",
                   insn->modifiers[0]);
      return false;
   }
   if (!ptx_nir_check_form(ctx, insn, 0, false))
      return false;

   nir_jump(&ctx->b, nir_jump_return);
   ctx->block = NULL;
   return true;
}

/* The kinds of modifier of prefetch: a form takes at most one of each. */
enum prefetch_kind {
   PREFETCH_SPACE,
   PREFETCH_LEVEL,
   PREFETCH_PRIORITY,
   PREFETCH_KINDS,
};

/* The modifiers of prefetch and prefetchu that are hints of the cache. */
static const struct {
   const char *name;
   enum prefetch_kind kind;
} prefetch_hints[] = {
   { "global", PREFETCH_SPACE },
   { "local", PREFETCH_SPACE },
   { "L1", PREFETCH_LEVEL },
   { "L2", PREFETCH_LEVEL },
   { "L2::evict_last", PREFETCH_PRIORITY },
   { "L2::evict_normal", PREFETCH_PRIORITY },
   { "L2::evict_first", PREFETCH_PRIORITY },
};

/*
 * prefetch and prefetchu [a]: the cache line of the address is brought in.
 * The ISA gives it no effect on the program, so it is not an instruction of
 * the NIR: the address is checked and the instruction goes.
 */
bool
ptx_nir_lower_prefetch(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned i, k, seen[PREFETCH_KINDS] = { 0 };

   for (i = 0; i < insn->nmodifiers; i++) {
      for (k = 0; k < ARRAY_SIZE(prefetch_hints); k++) {
         if (!strcmp(insn->modifiers[i], prefetch_hints[k].name))
            break;
      }
      if (k == ARRAY_SIZE(prefetch_hints)) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of %s is not supported: "
                               "the hints are the spaces .global and .local, "
                               "the levels .L1 and .L2 and the priorities "
                               ".L2::evict_first, .L2::evict_normal and "
                               ".L2::evict_last", insn->modifiers[i],
                      insn->opcode);
         return false;
      }
      if (seen[prefetch_hints[k].kind]++) {
         ptx_nir_fail(ctx, insn->line, "%s names two hints of one kind (%s "
                               "and another): a form takes one space, one "
                               "level and one priority", insn->opcode,
                      insn->modifiers[i]);
         return false;
      }
   }

   if (!ptx_nir_check_form(ctx, insn, 1, false))
      return false;
   if (insn->operands[0].kind != PTX_OPERAND_ADDRESS) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s does not name an "
                            "address", insn->opcode);
      return false;
   }

   return ptx_nir_address_value(ctx, &insn->operands[0], insn) != NULL;
}
