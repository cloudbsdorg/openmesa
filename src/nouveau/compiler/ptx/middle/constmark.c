/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constmark.c: the NIR builder of libnvptx (CloudBSD fork): the kind
 * of the registers (ptx_nir_kinds.h).
 *
 * The carry list, the only instructions that give a value its kind:
 *   mov, cvta        the kind of the source (cvta.param gives PARAM; cvta of a
 *                    table to global or const keeps TABLE; to any other space
 *                    a TABLE or PARAM gives MIXED)
 *   add, sub         pointer plus offset: the kind of the one operand that has
 *                    one, the other is an offset (data); the difference of two
 *                    addresses of the same kind is data
 *   selp, min, max   the kind of the data operands if all agree
 *   ld               what a local slot named directly holds (slots below),
 *                    data from anything else the builder does not follow
 * and the definitions join: two definitions of a register with different kinds
 * give MIXED, and so does a guarded definition of a register that has no
 * unguarded one (the old value is whatever was there).  Every other
 * instruction that takes a TABLE, PARAM or MIXED input gives MIXED.
 *
 * A value of kind TABLE, PARAM or MIXED may be stored only to a local slot
 * named directly (an object of the function and a constant offset: the -O0
 * spill).  A slot holds the join of what is stored in it; a load from it gives
 * that.  A load through any other address of the local memory gives MIXED when
 * the function stores such a value in a slot anywhere.  Nothing is followed
 * through calls: a function is built at its call with its own registers, and
 * a TABLE, PARAM or MIXED value stored to a parameter of a call, to a return
 * value or through a pointer is refused (constaddr.c).
 */

#include "ptx_nir_private.h"

/* Does a modifier of the instruction name the state space? */
bool
ptx_nir_insn_names_space(const struct ptx_insn *insn, enum ptx_nir_space want)
{
   enum ptx_nir_space space;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_space_of_modifier(insn->modifiers[i], &space) && space == want)
         return true;
   }

   return false;
}

/* The state space the last space modifier of the instruction names, or PTX_NIR_NSPACES. */
enum ptx_nir_space
ptx_nir_named_space(const struct ptx_insn *insn)
{
   enum ptx_nir_space space = PTX_NIR_NSPACES, sp;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_space_of_modifier(insn->modifiers[i], &sp))
         space = sp;
   }
   return space;
}

bool
ptx_nir_is_op(const struct ptx_insn *insn, const char *name)
{
   return !strcmp(insn->opcode, name);
}

/* Does the name belong to a parameter of the function? */
static bool
names_parameter(struct ptx_nir_ctx *ctx, const char *name)
{
   unsigned i;

   for (i = 0; ctx->root && i < ctx->root->nparams; i++) {
      if (ctx->root->params[i].name && !strcmp(ctx->root->params[i].name, name))
         return true;
   }

   return false;
}

struct ptx_nir_kval
ptx_nir_kv(enum ptx_nir_kind kind, const struct ptx_nir_symbol *obj)
{
   struct ptx_nir_kval v = { kind, obj };

   return v;
}

/* Is the kind one of a value that must not be lost (TABLE, PARAM, MIXED)? */
bool
ptx_nir_kind_is_constdata(enum ptx_nir_kind kind)
{
   return kind == PTX_KIND_TABLE || kind == PTX_KIND_PARAM ||
          kind == PTX_KIND_MIXED;
}

/* The join of two kinds: what a register that two ways define holds. */
struct ptx_nir_kval
ptx_nir_kjoin(struct ptx_nir_kval a, struct ptx_nir_kval b)
{
   bool a_local = a.kind == PTX_KIND_LOCAL || a.kind == PTX_KIND_LOCALX;
   bool b_local = b.kind == PTX_KIND_LOCAL || b.kind == PTX_KIND_LOCALX;

   if (a.kind == PTX_KIND_UNSET)
      return b;
   if (b.kind == PTX_KIND_UNSET)
      return a;
   if (a.kind == b.kind && a.obj == b.obj)
      return a;
   /* two addresses of local objects: some local object; of a local object and of anything else: MIXED */
   if (a_local && b_local)
      return ptx_nir_kv(PTX_KIND_LOCALX, a.obj == b.obj ? a.obj : NULL);
   return ptx_nir_kv(PTX_KIND_MIXED, NULL);
}

/* The kind an operand has as a value. */
struct ptx_nir_kval
ptx_nir_operand_kval(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   const struct ptx_nir_symbol *sym;
   const struct ptx_nir_reg *reg;
   struct ptx_nir_kval r = ptx_nir_kv(PTX_KIND_NONE, NULL);
   unsigned i;

   switch (op->kind) {
   case PTX_OPERAND_REG:
      reg = ptx_nir_find_reg(ctx, op->name);
      if (!reg || reg->type == PTX_TYPE_PRED)
         return ptx_nir_kv(PTX_KIND_NONE, NULL); /* a truth value is data */
      return reg->kval;
   case PTX_OPERAND_SYMBOL:
      sym = ptx_nir_find_symbol(ctx, op->name);
      if (sym && sym->space == PTX_NIR_CONST)
         return ptx_nir_kv(PTX_KIND_TABLE, NULL);
      if (sym && (sym->space == PTX_NIR_LOCAL || sym->is_param))
         return ptx_nir_kv(PTX_KIND_LOCAL, sym);
      return names_parameter(ctx, op->name) ? ptx_nir_kv(PTX_KIND_PARAM, NULL) : r;
   case PTX_OPERAND_VECTOR:
      for (i = 0; i < op->nelems; i++) {
         struct ptx_nir_kval e = ptx_nir_operand_kval(ctx, &op->elems[i]);

         if (e.kind == PTX_KIND_UNSET)
            return e;
         if (ptx_nir_kind_is_constdata(e.kind))
            r = ptx_nir_kv(PTX_KIND_MIXED, NULL);
      }
      return r;
   default:
      return r;
   }
}

/* A local object named directly, or an address that is the start of one: its slot. */
bool
ptx_nir_direct_slot(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr,
                    int64_t *offset, const struct ptx_nir_symbol **obj)
{
   struct ptx_nir_kval b;

   if (!addr || addr->kind != PTX_OPERAND_ADDRESS || !addr->base)
      return false;
   b = ptx_nir_operand_kval(ctx, addr->base);
   if (b.kind != PTX_KIND_LOCAL || !b.obj)
      return false;

   *obj = b.obj;
   *offset = addr->offset;
   return true;
}

/* Join a kind into a register; true when it changed. */
static bool
def_reg(struct ptx_nir_kstate *ks, const struct ptx_operand *op, struct ptx_nir_kval v,
        bool guarded)
{
   struct ptx_nir_reg *reg;
   struct ptx_nir_kval j;
   bool changed = false;
   unsigned i;

   if (op->kind == PTX_OPERAND_VECTOR) {
      for (i = 0; i < op->nelems; i++)
         changed |= def_reg(ks, &op->elems[i], v, guarded);
      return changed;
   }
   if (op->kind != PTX_OPERAND_REG)
      return false;

   reg = ptx_nir_find_reg(ks->ctx, op->name);
   if (!reg || reg->type == PTX_TYPE_PRED)
      return false;
   if (!guarded)
      reg->unguarded_def = true;

   j = ptx_nir_kjoin(reg->kval, v);
   if (j.kind != reg->kval.kind || j.obj != reg->kval.obj) {
      reg->kval = j;
      changed = true;
   }
   return changed;
}

/* Is an operand, or an element of a vector operand, the address of a local object (or inside one)? */
static bool
holds_local_address(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   struct ptx_nir_kval k;
   unsigned i;

   if (op->kind == PTX_OPERAND_VECTOR) {
      for (i = 0; i < op->nelems; i++) {
         if (holds_local_address(ctx, &op->elems[i]))
            return true;
      }
      return false;
   }
   k = ptx_nir_operand_kval(ctx, op);
   return k.kind == PTX_KIND_LOCAL || k.kind == PTX_KIND_LOCALX;
}

/* The first use of the address of a local object (the escape of the frame rule). */
static void
note_escape(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   if (!ks->escaped) {
      ks->escaped = true;
      ks->escape_line = insn->line;
   }
}

/*
 * The frame rule: the address of a local object may be used only as the base
 * of a ld or a st, or copied by a plain mov or cvta into a register that holds
 * nothing else (and so is the same base).  This is the whole list; every
 * operand of every instruction, a vector element and the base of an address
 * included, is looked at, and any other occurrence of such an address is the
 * escape that note_escape records.  The register a mov or cvta writes must be
 * the same kind of base: a register that two definitions give different
 * objects is not.
 */
static void
note_local_escape(struct ptx_nir_kstate *ks, const struct ptx_insn *insn)
{
   bool base_use = ptx_nir_is_op(insn, "ld") || ptx_nir_is_op(insn, "st");
   bool copy = (ptx_nir_is_op(insn, "mov") || ptx_nir_is_op(insn, "cvta")) &&
               insn->noperands >= 2 && insn->operands[0].kind == PTX_OPERAND_REG &&
               insn->operands[1].kind != PTX_OPERAND_VECTOR;
   unsigned i;

   if (copy) {
      const struct ptx_nir_reg *dst = ptx_nir_find_reg(ks->ctx, insn->operands[0].name);

      if (dst && dst->kval.kind == PTX_KIND_LOCALX)
         note_escape(ks, insn);
      return;
   }
   for (i = 0; i < insn->noperands; i++) {
      const struct ptx_operand *op = &insn->operands[i];

      if (op->kind == PTX_OPERAND_SINK)
         continue;
      if (op->kind == PTX_OPERAND_ADDRESS) {
         if (base_use || !op->base)
            continue;
         op = op->base;
      }
      if (holds_local_address(ks->ctx, op))
         note_escape(ks, insn);
   }
}

/* What a function uses as an address value: tables and parameters, local objects. */
enum { SEED_CONSTDATA = 1, SEED_LOCAL = 2 };

static unsigned
find_seeds(struct ptx_nir_ctx *ctx, const struct ptx_stmt *const *stmts,
           const struct ptx_nir_scope *const *scopes, unsigned nstmts)
{
   unsigned i, j, seeds = 0;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_insn *insn;

      if (stmts[i]->kind != PTX_STMT_INSN)
         continue;
      insn = &stmts[i]->u.insn;
      ctx->scope = scopes[i];
      if (ptx_nir_is_op(insn, "cvta") && ptx_nir_insn_names_space(insn, PTX_NIR_PARAM))
         seeds |= SEED_CONSTDATA;
      for (j = 0; j < insn->noperands; j++) {
         const struct ptx_operand *op = &insn->operands[j];
         const struct ptx_operand *sym = op->kind == PTX_OPERAND_ADDRESS ? op->base : op;

         if (!sym || sym->kind != PTX_OPERAND_SYMBOL)
            continue;
         if (ptx_nir_operand_kval(ctx, sym).kind == PTX_KIND_TABLE)
            seeds |= SEED_CONSTDATA;
         if (ptx_nir_operand_kval(ctx, sym).kind == PTX_KIND_LOCAL)
            seeds |= SEED_LOCAL;
         if (ptx_nir_operand_kval(ctx, sym).kind == PTX_KIND_PARAM &&
             (op->kind != PTX_OPERAND_ADDRESS ||
              !ptx_nir_insn_names_space(insn, PTX_NIR_PARAM)))
            seeds |= SEED_CONSTDATA;
      }
   }
   return seeds;
}

/* One pass over the function: the kinds of every register, to a fixed point. */
static void
propagate(struct ptx_nir_kstate *ks, const struct ptx_stmt *const *stmts,
          const struct ptx_nir_scope *const *scopes, unsigned nstmts)
{
   struct ptx_nir_ctx *ctx = ks->ctx;
   unsigned i;

   ks->changed = true;
   while (ks->changed) {
      ks->changed = false;
      for (i = 0; i < nstmts; i++) {
         const struct ptx_insn *insn;

         if (stmts[i]->kind != PTX_STMT_INSN)
            continue;
         insn = &stmts[i]->u.insn;
         ctx->scope = scopes[i];
         note_local_escape(ks, insn);
         if (ptx_nir_is_op(insn, "st") && insn->noperands >= 2) {
            ks->changed |= ptx_nir_store_slot(ks, insn);
         } else if (insn->noperands >= 1 &&
                    (insn->operands[0].kind == PTX_OPERAND_REG ||
                     insn->operands[0].kind == PTX_OPERAND_VECTOR)) {
            struct ptx_nir_kval d = ptx_nir_def_kval(ks, insn);

            if (d.kind != PTX_KIND_UNSET)
               ks->changed |= def_reg(ks, &insn->operands[0], d, insn->guard != NULL);
         }
      }
   }
}

/*
 * What the end of a pass settles: a register no instruction defines stays
 * unset only where a table or a parameter is used (elsewhere it is data), and
 * a kind from guarded definitions only is MIXED (the register held something
 * else before).  True when a register changed, so that the kinds that depend
 * on it are found again.
 */
static bool
settle(struct ptx_nir_ctx *ctx, unsigned seeds)
{
   bool changed = false;

   hash_table_foreach(ctx->regs, e) {
      struct ptx_nir_reg *reg = e->data;

      if (!(seeds & SEED_CONSTDATA) && reg->kval.kind == PTX_KIND_UNSET)
         reg->kval = ptx_nir_kv(PTX_KIND_NONE, NULL);

      if (!reg->unguarded_def && reg->kval.kind != PTX_KIND_UNSET &&
          reg->kval.kind != PTX_KIND_NONE && reg->kval.kind != PTX_KIND_MIXED) {
         reg->kval = ptx_nir_kv(PTX_KIND_MIXED, NULL);
         changed = true;
      }
   }
   return changed;
}

/*
 * Find the kind of every register of the function, to a fixed point; false
 * (and nothing marked) when the function uses no table, no parameter and no
 * local object as an address, so that such a function is built as it always was.
 */
bool
ptx_nir_find_kinds(struct ptx_nir_ctx *ctx, const struct ptx_stmt *const *stmts,
                   const struct ptx_nir_scope *const *scopes, unsigned nstmts)
{
   const struct ptx_nir_scope *scope = ctx->scope;
   struct ptx_nir_kstate ks = { .ctx = ctx };
   unsigned seeds = find_seeds(ctx, stmts, scopes, nstmts);

   ctx->kinded_slot = false;
   ctx->escape_line = 0;
   if (seeds) {
      do {
         propagate(&ks, stmts, scopes, nstmts);
      } while (settle(ctx, seeds));
      ctx->kinded_slot = ks.kinded_slot;
      ctx->escape_line = ks.escaped ? ks.escape_line : 0;
   }

   ctx->scope = scope;
   return seeds != 0;
}
