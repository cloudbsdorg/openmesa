/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/warp.c: the NIR builder of libnvptx (CloudBSD fork): the warp
 * instructions: shfl, vote and redux.
 */

#include "ptx_nir_insns.h"

/* The lane of the thread in its warp. */
static nir_def *
lane_id(struct ptx_nir_ctx *ctx)
{
   return nir_load_subgroup_invocation(&ctx->b);
}

/*
 * shfl.sync.{up,down,bfly,idx}.b32 d, a, b, c, membermask: d is the value of
 * a in another lane of the warp.  The ISA: c holds the clamp in bits 0 to 4
 * and the segment mask in bits 8 to 12; maxLane = (lane & segmask) | (clamp &
 * ~segmask) and minLane = lane & segmask; the source lane j is lane + b
 * (down), lane - b (up), lane ^ b (bfly) or (b & ~segmask) | minLane (idx),
 * and the source is used when it is in range (j <= maxLane, or j >= minLane
 * for up), otherwise the lane keeps its own value.  The member mask is
 * assumed to name the threads that run the instruction.
 */
bool
ptx_nir_lower_shfl(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const modes[] = { "up", "down", "bfly", "idx" };
   struct ptx_nir_ty ty32 = { 32, false, false };
   nir_builder *bld = &ctx->b;
   nir_def *a, *delta, *c, *lane, *clamp, *seg, *maxl, *minl, *j, *ok;
   unsigned mode = ARRAY_SIZE(modes), i, k;
   bool sync = false, have_b32 = false;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "sync")) {
         sync = true;
         continue;
      }
      if (!strcmp(m, "b32")) {
         have_b32 = true;
         continue;
      }
      for (k = 0; k < ARRAY_SIZE(modes); k++) {
         if (!strcmp(m, modes[k]) && mode == ARRAY_SIZE(modes))
            mode = k;
      }
      if (mode == ARRAY_SIZE(modes) || strcmp(m, modes[mode])) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction shfl is "
                               "not supported", m);
         return false;
      }
   }

   if (!sync || !have_b32 || mode == ARRAY_SIZE(modes)) {
      ptx_nir_fail(ctx, insn->line, "the instruction shfl needs .sync and a mode "
                            "(.up, .down, .bfly or .idx) and the type .b32");
      return false;
   }

   if (!ptx_nir_check_form(ctx, insn, 5, true))
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty32, insn);
   delta = ptx_nir_operand_value(ctx, &insn->operands[2], &ty32, insn);
   c = ptx_nir_operand_value(ctx, &insn->operands[3], &ty32, insn);
   /* The member mask is read and not used. */
   if (!a || !delta || !c ||
       !ptx_nir_operand_value(ctx, &insn->operands[4], &ty32, insn))
      return false;

   lane = lane_id(ctx);
   clamp = nir_iand_imm(bld, c, 31);
   seg = nir_iand_imm(bld, nir_ushr_imm(bld, c, 8), 31);
   maxl = nir_ior(bld, nir_iand(bld, lane, seg),
                  nir_iand(bld, clamp, nir_inot(bld, seg)));
   minl = nir_iand(bld, lane, seg);

   switch (mode) {
   case 0: /* up */
      j = nir_isub(bld, lane, nir_umin(bld, delta, nir_imm_int(bld, 32)));
      ok = nir_ige(bld, j, minl);
      break;
   case 1: /* down */
      j = nir_iadd(bld, lane, nir_umin(bld, delta, nir_imm_int(bld, 32)));
      ok = nir_uge(bld, maxl, j);
      break;
   case 2: /* bfly */
      j = nir_ixor(bld, lane, delta);
      ok = nir_uge(bld, maxl, j);
      break;
   default: /* idx */
      j = nir_ior(bld, nir_iand(bld, delta, nir_inot(bld, seg)), minl);
      ok = nir_uge(bld, maxl, j);
      break;
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_shuffle(bld, a, nir_bcsel(bld, ok, j, lane)),
                               insn->line);
}

/* The untyped 32-bit type of a member mask and of a ballot. */
static const struct ptx_nir_ty ptx_nir_ty_b32 = { 32, false, false,
                                                  PTX_TYPE_B32 };

/* The modes of vote.sync. */
enum ptx_nir_vote_mode { VOTE_ALL, VOTE_ANY, VOTE_UNI, VOTE_BALLOT };

/* The destination of an instruction is a predicate register. */
static bool
dest_pred(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          const char *op, const char *name)
{
   struct ptx_nir_reg *reg = ptx_nir_dest_reg(ctx, insn);

   if (!reg)
      return false;
   if (reg->type != PTX_TYPE_PRED) {
      ptx_nir_fail(ctx, insn->line, "the destination %s is a %s: %s.%s needs a "
                            ".pred destination", insn->operands[0].name,
                   ptx_type_name(reg->type), op, name);
      return false;
   }
   return true;
}

/*
 * The destination of an instruction is a 32-bit register that is neither a
 * predicate nor a float: the ballot and the reductions are 32-bit values.
 */
static bool
dest_32(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
        const char *op, const char *name)
{
   struct ptx_nir_reg *reg = ptx_nir_dest_reg(ctx, insn);

   if (!reg)
      return false;
   if (!ptx_nir_reg_is_int32(reg)) {
      ptx_nir_fail(ctx, insn->line, "the destination %s is a %s: %s.%s needs a "
                            "32-bit integer destination",
                   insn->operands[0].name, ptx_type_name(reg->type), op, name);
      return false;
   }
   return true;
}

/* What a vote or a redux names in its modifiers. */
struct ptx_nir_form {
   bool sync;
   const char *name; /* the mode of a vote, the operation of a redux */
   unsigned index;   /* the index of name in the names it was given */
   struct ptx_nir_ty ty;
   bool have_type;
};

/*
 * The modifiers of a vote or a redux: the .sync flag, the mode or the
 * operation, and the type.  Both instructions take the same shape of
 * modifiers, so the walk is here once: the caller gives the names it takes,
 * the word for one of them ("mode" or "operation") and the list it names in
 * a diagnostic.  A modifier that is neither .sync, a type nor one of the
 * names is refused; a second name or a second type is refused too.
 */
static bool
form_walk(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          const char *what, const char *const *names, unsigned nnames,
          const char *choices, struct ptx_nir_form *form)
{
   unsigned i, k;

   memset(form, 0, sizeof(*form));
   form->ty = ptx_nir_ty_b32;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];
      struct ptx_nir_ty ty;

      if (!strcmp(m, "sync")) {
         form->sync = true;
         continue;
      }
      if (ptx_nir_ty_of_modifier(m, &ty)) {
         if (form->have_type) {
            ptx_nir_fail(ctx, insn->line, "the instruction %s takes one type: "
                                  ".%s is given, then .%s; remove one",
                       insn->opcode, ptx_type_name(form->ty.type),
                       ptx_type_name(ty.type));
            return false;
         }
         form->ty = ty;
         form->have_type = true;
         continue;
      }
      for (k = 0; k < nnames; k++) {
         if (!strcmp(m, names[k]))
            break;
      }
      if (k == nnames) {
         ptx_nir_fail(ctx, insn->line, "the modifier %s of the instruction %s is "
                               "not supported: %s", m, insn->opcode, choices);
         return false;
      }
      if (form->name) {
         ptx_nir_fail(ctx, insn->line, "the %s .%s of the instruction %s is "
                               "already given", what, m, insn->opcode);
         return false;
      }
      form->name = names[k];
      form->index = k;
   }
   return true;
}

/* The modes of vote.sync. */
static const char *const ptx_nir_vote_modes[] = { "all", "any", "uni", "ballot" };

/* The mode of a vote, from its modifiers. */
static bool
vote_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
          unsigned *mode_out)
{
   struct ptx_nir_form form;

   if (!form_walk(ctx, insn, "mode", ptx_nir_vote_modes,
                  ARRAY_SIZE(ptx_nir_vote_modes),
                  "the modes are .all, .any, .uni and .ballot", &form))
      return false;

   if (!form.sync) {
      ptx_nir_fail(ctx, insn->line, "the instruction vote needs .sync");
      return false;
   }
   if (!form.name) {
      ptx_nir_fail(ctx, insn->line, "the instruction vote needs a mode (.all, "
                            ".any, .uni or .ballot)");
      return false;
   }
   if (!form.have_type) {
      if (form.index == VOTE_BALLOT)
         ptx_nir_fail(ctx, insn->line, "the instruction vote.sync.ballot needs "
                               "the type .b32");
      else
         ptx_nir_fail(ctx, insn->line, "the instruction vote.sync.%s needs the "
                               "type .pred", form.name);
      return false;
   }
   if (form.index == VOTE_BALLOT ? form.ty.type != PTX_TYPE_B32
                                 : form.ty.type != PTX_TYPE_PRED) {
      ptx_nir_fail(ctx, insn->line, "the type .%s of the instruction vote is not "
                            "the type of vote.sync.%s: .ballot takes .b32 and "
                            "the others .pred", ptx_type_name(form.ty.type),
                            form.name);
      return false;
   }

   *mode_out = form.index;
   return true;
}

/*
 * vote.sync.{all,any,uni}.pred d, a, membermask and
 * vote.sync.ballot.b32 d, a, membermask: the vote of a predicate over the
 * lanes of the member mask.
 *
 * The ISA: every thread in the member mask takes part, and the result is
 * defined for those threads.  The ballot holds the predicate of every lane
 * in the mask and a zero bit for every lane outside it; .all is true when
 * every lane in the mask votes true, .any when one does, and .uni when the
 * masked lanes all vote the same.  NIR's ballot is the ballot of the warp,
 * so the mask is applied to it: the bit of a lane outside the mask is
 * cleared, and the reductions are the reductions of the masked ballot.
 */
bool
ptx_nir_lower_vote(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_builder *b = &ctx->b;
   unsigned mode;
   nir_def *mask, *pred, *masked, *r;

   if (!vote_form(ctx, insn, &mode))
      return false;

   if (!ptx_nir_check_form(ctx, insn, 3, true))
      return false;

   if (mode == VOTE_BALLOT) {
      if (!dest_32(ctx, insn, "vote.sync", ptx_nir_vote_modes[mode]))
         return false;
   } else {
      if (!dest_pred(ctx, insn, "vote.sync", ptx_nir_vote_modes[mode]))
         return false;
   }

   /*
    * The predicate operand is a .pred register, and it may carry the ISA's
    * '!' (a negated predicate), as the predicate of selp does.
    */
   pred = ptx_nir_predicate_value(ctx, &insn->operands[1], insn);
   if (!pred)
      return false;

   mask = ptx_nir_operand_value(ctx, &insn->operands[2], &ptx_nir_ty_b32, insn);
   if (!mask)
      return false;

   masked = nir_iand(b, nir_ballot(b, 1, 32, pred), mask);

   switch (mode) {
   case VOTE_ALL:
      r = nir_b2i32(b, nir_ieq(b, masked, mask));
      break;
   case VOTE_ANY:
      r = nir_b2i32(b, nir_ine(b, masked, nir_imm_int(b, 0)));
      break;
   case VOTE_UNI:
      r = nir_b2i32(b, nir_ior(b, nir_ieq(b, masked, mask),
                               nir_ieq_imm(b, masked, 0)));
      break;
   default: /* ballot */
      r = masked;
      break;
   }

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* The operations of redux.sync, the NIR operation of each and its identity. */
static const struct {
   bool bitwise; /* the type must be .b32 */
   nir_op signed_op, unsigned_op;
   uint32_t signed_identity, unsigned_identity;
} ptx_nir_redux_ops[] = {
   { false, nir_op_iadd, nir_op_iadd, 0, 0 },
   { false, nir_op_imin, nir_op_umin, (uint32_t)INT32_MAX, UINT32_MAX },
   { false, nir_op_imax, nir_op_umax, (uint32_t)INT32_MIN, 0 },
   { true, nir_op_iand, nir_op_iand, UINT32_MAX, UINT32_MAX },
   { true, nir_op_ior, nir_op_ior, 0, 0 },
   { true, nir_op_ixor, nir_op_ixor, 0, 0 },
};

/* The names of the operations of redux.sync, in the order of the table. */
static const char *const ptx_nir_redux_names[] = {
   "add", "min", "max", "and", "or", "xor",
};
static_assert(ARRAY_SIZE(ptx_nir_redux_names) == ARRAY_SIZE(ptx_nir_redux_ops),
              "the names and the operations of redux.sync must match");

/*
 * The operation and the type of a redux, from its modifiers: .sync, one of
 * .add/.min/.max/.and/.or/.xor and a 32-bit type.  The operation must match
 * the type: .and, .or and .xor take .b32, .add, .min and .max .s32 or .u32.
 */
static bool
redux_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           const char **op_out, nir_op *alu_out, uint32_t *identity_out,
           struct ptx_nir_ty *ty)
{
   struct ptx_nir_form form;
   const char *op;
   bool bitwise;

   if (!form_walk(ctx, insn, "operation", ptx_nir_redux_names,
                  ARRAY_SIZE(ptx_nir_redux_names),
                  "the operations are .add, .min, .max, .and, .or and .xor",
                  &form))
      return false;

   if (!form.sync) {
      ptx_nir_fail(ctx, insn->line, "the instruction redux needs .sync");
      return false;
   }
   if (!form.name) {
      ptx_nir_fail(ctx, insn->line, "the instruction redux needs an operation "
                            "(.add, .min, .max, .and, .or or .xor)");
      return false;
   }

   op = form.name;
   bitwise = ptx_nir_redux_ops[form.index].bitwise;

   if (!form.have_type) {
      if (bitwise)
         ptx_nir_fail(ctx, insn->line, "the instruction redux.sync.%s needs the "
                               "type .b32", op);
      else
         ptx_nir_fail(ctx, insn->line, "the instruction redux.sync.%s needs the "
                               "type .s32 or .u32", op);
      return false;
   }
   if (form.ty.is_float) {
      ptx_nir_fail(ctx, insn->line, "the instruction redux does not take a float "
                            "type: .add, .min and .max take .s32 or .u32; .and, "
                            ".or and .xor take .b32");
      return false;
   }
   if (form.ty.bits != 32) {
      ptx_nir_fail(ctx, insn->line, "the instruction redux takes a 32-bit type, "
                            "not .%s", ptx_type_name(form.ty.type));
      return false;
   }
   if (bitwise && form.ty.type != PTX_TYPE_B32) {
      ptx_nir_fail(ctx, insn->line, "the type .%s of the instruction redux is "
                            "not the type of %s: .and, .or and .xor take .b32",
                   ptx_type_name(form.ty.type), op);
      return false;
   }
   if (!bitwise && form.ty.type != PTX_TYPE_S32 && form.ty.type != PTX_TYPE_U32) {
      ptx_nir_fail(ctx, insn->line, "the type .%s of the instruction redux is "
                            "not the type of %s: .add, .min and .max take .s32 "
                            "or .u32", ptx_type_name(form.ty.type), op);
      return false;
   }

   *op_out = op;
   *alu_out = form.ty.is_signed ? ptx_nir_redux_ops[form.index].signed_op
                                : ptx_nir_redux_ops[form.index].unsigned_op;
   *identity_out = form.ty.is_signed
                      ? ptx_nir_redux_ops[form.index].signed_identity
                      : ptx_nir_redux_ops[form.index].unsigned_identity;
   *ty = form.ty;
   return true;
}

/*
 * redux.sync.{add,min,max}.{s32,u32} d, a, membermask and
 * redux.sync.{and,or,xor}.b32 d, a, membermask: the reduction of a over the
 * lanes of the member mask.
 *
 * The ISA: the result is the sum, the least, the greatest or the bitwise
 * combination of a over the lanes in the mask.  NIR's reduce is the
 * reduction of the warp, so a lane outside the mask gives the identity of
 * the operation and the reduction is the reduction of the masked lanes.
 */
bool
ptx_nir_lower_redux(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_builder *b = &ctx->b;
   struct ptx_nir_ty ty = ptx_nir_ty_b32;
   const char *op;
   nir_op alu_op;
   uint32_t identity;
   nir_def *a, *mask, *lane, *bit, *in_mask, *val;

   if (!ptx_nir_require_isa_form(ctx, insn->line, PTX_NIR_ISA_FORM_REDUX_SYNC))
      return false;

   if (!redux_form(ctx, insn, &op, &alu_op, &identity, &ty))
      return false;

   if (!ptx_nir_check_form(ctx, insn, 3, true))
      return false;

   if (!dest_32(ctx, insn, "redux.sync", op))
      return false;

   a = ptx_nir_operand_value(ctx, &insn->operands[1], &ty, insn);
   mask = ptx_nir_operand_value(ctx, &insn->operands[2], &ptx_nir_ty_b32, insn);
   if (!a || !mask)
      return false;

   /* The lane is in the mask when its bit of the mask is set. */
   lane = lane_id(ctx);
   bit = nir_iand(b, nir_ushr(b, mask, nir_iand_imm(b, lane, 31)),
                  nir_imm_int(b, 1));
   in_mask = nir_ine(b, bit, nir_imm_int(b, 0));
   val = nir_bcsel(b, in_mask, a, nir_imm_intN_t(b, identity, 32));

   return ptx_nir_store_to_reg(ctx, insn->operands[0].name,
                               nir_reduce(b, val, .reduction_op = alu_op),
                               insn->line);
}
