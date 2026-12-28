/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/constunit.c: the NIR builder of libnvptx (CloudBSD fork): the kinds of
 * the registers of a whole unit, which is an entry kernel and the calls it
 * inlines.  The unit is one analysis: every call is an instance of its callee
 * with registers of its own (the build makes the same instances in the same
 * order), the formals of the callee are the .param objects of the caller, and
 * what a caller or a callee stores in such an object is a slot that the other
 * reads (constslot.c), joined to a fixed point over all instances.
 */

#include "ptx_nir_private.h"

struct ptx_nir_kinst {
   struct hash_table *regs;
   struct hash_table *aliases;
   const struct ptx_nir_layout *layout;
   struct ptx_nir_flat flat;
};

struct ptx_nir_kunit {
   struct ptx_nir_kinst **inst;
   unsigned ninst, cap, next; /* next: the instance the build enters next */
};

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
      if (ptx_nir_is_op(insn, "cvta") &&
          (ptx_nir_insn_names_space(insn, PTX_NIR_PARAM) ||
           ptx_nir_insn_names_space(insn, PTX_NIR_SHARED) ||
           ptx_nir_insn_names_space(insn, PTX_NIR_LOCAL)))
         seeds |= SEED_CONSTDATA;
      for (j = 0; j < insn->noperands; j++) {
         const struct ptx_operand *op = &insn->operands[j];
         const struct ptx_operand *sym = op->kind == PTX_OPERAND_ADDRESS ? op->base : op;

         if (!sym || sym->kind != PTX_OPERAND_SYMBOL)
            continue;
         if (ptx_nir_operand_kval(ctx, sym).kind == PTX_KIND_TABLE ||
             ptx_nir_operand_kval(ctx, sym).kind == PTX_KIND_SHARED)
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


/* One pass over the statements of one instance. */
static void
instance_pass(struct ptx_nir_kstate *ks, const struct ptx_nir_kinst *inst)
{
   struct ptx_nir_ctx *ctx = ks->ctx;
   unsigned i;

   ctx->regs = inst->regs;
   ctx->aliases = inst->aliases;
   ctx->layout = inst->layout;
   for (i = 0; i < inst->flat.nstmts; i++) {
      const struct ptx_insn *insn;

      if (inst->flat.stmts[i]->kind != PTX_STMT_INSN)
         continue;
      insn = &inst->flat.stmts[i]->u.insn;
      ctx->scope = inst->flat.scopes[i];
      ptx_nir_note_local_escape(ks, insn);
      ptx_nir_note_atomic_escape(ks, insn);
      if (ptx_nir_is_op(insn, "st") && insn->noperands >= 2) {
         ks->changed |= ptx_nir_store_slot(ks, insn);
      } else if (ptx_nir_is_op(insn, "ld") && insn->noperands >= 2 &&
                 insn->operands[0].kind == PTX_OPERAND_VECTOR) {
         unsigned e;

         for (e = 0; e < insn->operands[0].nelems; e++) {
            struct ptx_nir_kval d = ptx_nir_load_elem_kval(ks, insn, e);

            if (d.kind != PTX_KIND_UNSET)
               ks->changed |= def_reg(ks, &insn->operands[0].elems[e], d, insn->guard != NULL);
         }
      } else if (insn->noperands >= 1 &&
                 (insn->operands[0].kind == PTX_OPERAND_REG ||
                  insn->operands[0].kind == PTX_OPERAND_VECTOR)) {
         struct ptx_nir_kval d = ptx_nir_def_kval(ks, insn);

         if (d.kind != PTX_KIND_UNSET)
            ks->changed |= def_reg(ks, &insn->operands[0], d, insn->guard != NULL);
      }
   }
}

/*
 * What the end of a pass settles: a register no instruction defines stays
 * unset only where a table, a parameter, a shared or a local address is used
 * (elsewhere it is data), and a kind from guarded definitions only is MIXED
 * (the register held something else before).  True when a register changed,
 * so that the kinds that depend on it are found again.
 */
static bool
settle(struct hash_table *regs, unsigned seeds)
{
   bool changed = false;

   hash_table_foreach(regs, e) {
      struct ptx_nir_reg *reg = e->data;

      /* a register nothing defines is data where no address of another space is used, and lost where one is */
      if (reg->kval.kind == PTX_KIND_UNSET && reg->type != PTX_TYPE_PRED) {
         bool wide = reg->ty.bits == 64;

         reg->kval = ptx_nir_kv((seeds & SEED_CONSTDATA) && wide ? PTX_KIND_MIXED : PTX_KIND_NONE, NULL);
         changed |= (seeds & SEED_CONSTDATA) && wide;
      }

      if (!reg->unguarded_def && reg->kval.kind != PTX_KIND_UNSET &&
          reg->kval.kind != PTX_KIND_NONE && reg->kval.kind != PTX_KIND_MIXED) {
         reg->kval = ptx_nir_kv(PTX_KIND_MIXED, NULL);
         changed = true;
      }
   }
   return changed;
}

static void
push_instance(struct ptx_nir_kunit *ku, struct ptx_nir_kinst *inst)
{
   if (ku->ninst == ku->cap) {
      ku->cap = ku->cap ? ku->cap * 2 : 8;
      ku->inst = reralloc(ku, ku->inst, struct ptx_nir_kinst *, ku->cap);
   }
   ku->inst[ku->ninst++] = inst;
}

/*
 * The instances of a unit, in the order the build makes them: an instance,
 * then the instances of its calls one after the other.  false when a call
 * cannot be bound: the build reports it.
 */
static bool
add_instances(struct ptx_nir_ctx *ctx, struct ptx_nir_kunit *ku,
              struct ptx_nir_kinst *inst, unsigned *seeds)
{
   unsigned i;

   push_instance(ku, inst);
   for (i = 0; i < inst->flat.nstmts; i++) {
      const struct ptx_insn *insn;
      struct ptx_nir_call call;
      const struct ptx_func *callee;
      struct ptx_nir_kinst *child;

      if (inst->flat.stmts[i]->kind != PTX_STMT_INSN)
         continue;
      insn = &inst->flat.stmts[i]->u.insn;
      if (!ptx_nir_is_op(insn, "call"))
         continue;

      ctx->regs = inst->regs;
      ctx->aliases = inst->aliases;
      ctx->layout = inst->layout;
      ctx->scope = inst->flat.scopes[i];
      child = rzalloc(ku, struct ptx_nir_kinst);
      if (!ptx_nir_bind_call(ctx, insn, &call, &callee, &child->layout, &child->aliases))
         return false;
      if (!child->layout)
         continue; /* the mark of a recursion: no copy of the callee is built */

      ctx->call_stack[ctx->call_depth++] = callee;
      child->regs = _mesa_string_hash_table_create(ctx->mem_ctx);
      ctx->regs = child->regs;
      ctx->aliases = child->aliases;
      ctx->layout = child->layout;
      ctx->scope = child->layout->scope;
      if (!ptx_nir_declare_light(ctx, callee, child->layout, &child->flat) ||
          !add_instances(ctx, ku, child, seeds)) {
         ctx->call_depth--;
         return false;
      }
      /* the context of the child again: the instances below it left theirs */
      ctx->regs = child->regs;
      ctx->aliases = child->aliases;
      ctx->layout = child->layout;
      *seeds |= find_seeds(ctx, child->flat.stmts, child->flat.scopes, child->flat.nstmts);
      ctx->call_depth--;
   }
   return true;
}

/*
 * The kinds of the unit of the entry kernel being built: every register of
 * every instance, to a fixed point.  The registers of the kernel are those of
 * the build; the registers of a call are kept for the build to take when it
 * enters the call (ptx_nir_install_kinds).  false (and nothing marked) when
 * the unit uses no table, no parameter, no shared and no local address, so
 * that such a unit is built as it always was.
 */
bool
ptx_nir_find_kinds(struct ptx_nir_ctx *ctx, const struct ptx_stmt *const *stmts,
                   const struct ptx_nir_scope *const *scopes, unsigned nstmts)
{
   const struct ptx_nir_scope *scope = ctx->scope;
   struct hash_table *regs = ctx->regs, *aliases = ctx->aliases;
   const struct ptx_nir_layout *layout = ctx->layout;
   struct ptx_nir_kstate ks = { .ctx = ctx };
   struct ptx_nir_kunit *ku = rzalloc(ctx->mem_ctx, struct ptx_nir_kunit);
   struct ptx_nir_kinst *root = rzalloc(ku, struct ptx_nir_kinst);
   unsigned seeds, i;

   root->regs = regs;
   root->aliases = aliases;
   root->layout = layout;
   root->flat = (struct ptx_nir_flat){ (const struct ptx_stmt **)stmts,
                                       (const struct ptx_nir_scope **)scopes, nstmts };
   ctx->kunit = ku;
   ctx->kunit_active = false;
   ctx->kinded_slot = false;
   ctx->escape_line = 0;

   seeds = find_seeds(ctx, stmts, scopes, nstmts);
   if (!add_instances(ctx, ku, root, &seeds))
      seeds = 0;
   ku->next = 1;

   if (seeds) {
      /* first with an empty slot waiting for a store, then as data: a slot nobody writes holds what the frame held */
      for (ks.empty_is_data = false;; ks.empty_is_data = true) {
         for (ks.changed = true; ks.changed;) {
            ks.changed = false;
            for (i = 0; i < ku->ninst; i++)
               instance_pass(&ks, ku->inst[i]);
         }
         if (ks.empty_is_data)
            break;
      }
      do {
         ks.changed = true;
         while (ks.changed) {
            ks.changed = false;
            for (i = 0; i < ku->ninst; i++)
               instance_pass(&ks, ku->inst[i]);
         }
         ks.changed = false;
         for (i = 0; i < ku->ninst; i++)
            ks.changed |= settle(ku->inst[i]->regs, seeds);
      } while (ks.changed);
      ctx->kinded_slot = ks.kinded_slot;
      ctx->escape_line = ptx_nir_frame_refusal(&ks);
   } else {
      for (i = 0; i < ku->ninst; i++)
         settle(ku->inst[i]->regs, seeds);
   }

   ctx->kunit_active = seeds != 0;
   if (getenv("PTX_NIR_KIND_DEBUG")) {
      for (i = 0; i < ks.nslots; i++)
         fprintf(stderr, "slot: %p +%d (%u bytes) = %d\n", (const void *)ks.slots[i].obj,
                 (int)ks.slots[i].offset, ks.slots[i].bytes, ks.slots[i].value.kind);
      for (i = 0; i < ku->ninst; i++) {
         hash_table_foreach(ku->inst[i]->regs, e) {
            fprintf(stderr, "kind: instance %u %s = %d (mem_escape %d)\n", i, (const char *)e->key,
                    ((struct ptx_nir_reg *)e->data)->kval.kind, ks.mem_escape);
         }
      }
   }
   ctx->regs = regs;
   ctx->aliases = aliases;
   ctx->layout = layout;
   ctx->scope = scope;
   return seeds != 0;
}

/* The build enters the next call: its registers take the kinds the analysis found. */
void
ptx_nir_install_kinds(struct ptx_nir_ctx *ctx)
{
   struct ptx_nir_kunit *ku = ctx->kunit;
   const struct ptx_nir_kinst *inst;

   if (!ku || ku->next >= ku->ninst)
      return;
   inst = ku->inst[ku->next++];
   hash_table_foreach(ctx->regs, e) {
      struct hash_entry *from = _mesa_hash_table_search(inst->regs, e->key);
      struct ptx_nir_reg *reg = e->data;

      if (from) {
         reg->kval = ((struct ptx_nir_reg *)from->data)->kval;
         reg->unguarded_def = ((struct ptx_nir_reg *)from->data)->unguarded_def;
      }
   }
}
