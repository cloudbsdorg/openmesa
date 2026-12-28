/* SPDX-License-Identifier: MIT
 *
 * CloudBSD fork: virtual register liveness before lowering. PTX ISA sections
 * 9.3 (Predicated Execution) and 9.7 (Control Flow Instructions).
 */
#include "ptx_nir_private.h"
#include "ptx_nir_insns.h"
#include "util/bitset.h"

struct edge {
   struct block *from;
   struct edge *next;
};

struct block {
   const struct ptx_stmt *label;
   const struct ptx_insn *end;
   struct edge *pred;
   BITSET_WORD *use, *def, *in;
   bool pending;
};

struct graph {
   struct hash_table *labels;
   struct block *blocks;
   unsigned count, words;
   bool unknown;
};

static bool
leaves(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, bool *unknown)
{
   if (ptx_nir_is_op(insn, "call")) {
      unsigned i = insn->noperands && insn->operands[0].kind == PTX_OPERAND_LIST;
      int f = -1;
      if (i < insn->noperands && insn->operands[i].kind == PTX_OPERAND_SYMBOL)
         f = ptx_nir_find_func(ctx, insn->operands[i].name);
      *unknown |= f < 0;
      return f < 0 || ctx->module->funcs[f].noreturn;
   }

   return ptx_nir_is_op(insn, "ret") || ptx_nir_is_op(insn, "exit") ||
          ptx_nir_is_op(insn, "trap") || ptx_nir_is_op(insn, "bra") ||
          ptx_nir_is_op(insn, "brx");
}

/* The lowerings whose first operand is a full result written whole. */
static bool (*const writes_first[])(struct ptx_nir_ctx *, const struct ptx_insn *) = {
   ptx_nir_lower_mov, ptx_nir_lower_bitwise, ptx_nir_lower_cvt,
   ptx_nir_lower_setp, ptx_nir_lower_selp, ptx_nir_lower_count,
   ptx_nir_lower_prmt, ptx_nir_lower_neg, ptx_nir_lower_abs,
   ptx_nir_lower_bfe, ptx_nir_lower_sqrt, ptx_nir_lower_rcp, ptx_nir_lower_exp_log,
   ptx_nir_lower_copysign,
};

/* Only lowering families with a known full result can kill operand zero.
 * In particular brx, stores, calls and unknown forms read all registers.
 */
static bool
has_result(const struct ptx_insn *insn)
{
   struct ptx_nir_lowering op;

   if (!ptx_nir_find_lowering(insn->opcode, &op))
      return false;
   if (op.kind != PTX_NIR_LOWERING_INSN)
      return op.kind == PTX_NIR_LOWERING_ARITH;

   for (unsigned i = 0; i < ARRAY_SIZE(writes_first); i++) {
      if (op.insn == writes_first[i])
         return true;
   }
   return ptx_nir_is_op(insn, "ld") || ptx_nir_is_op(insn, "atom");
}

static unsigned
result_bits(const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   bool wide = false;

   if (!has_result(insn))
      return 0;
   if (ptx_nir_is_op(insn, "setp"))
      return 32; /* predicates occupy a full 32-bit register */
   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      const char *mod = insn->modifiers[i];
      if (!strcmp(mod, "wide"))
         wide = true;
      if (ptx_nir_ty_of_modifier(mod, &ty))
         return wide ? 2 * ty.bits : ty.bits;
   }
   return 0;
}

/* What the walk of the operands of an instruction does with a register it meets. */
struct walk {
   struct ptx_nir_ctx *ctx;
   struct block *block;           /* the block whose sets are filled, or NULL */
   const struct ptx_nir_reg *gone; /* the first forgotten register that is read */
   const char *gone_name;
};

/* The register is read (bits is 0 or less than its width) or written whole under a guard or not. */
static void
touch(struct walk *w, const char *name, unsigned bits, bool guarded)
{
   const struct ptx_nir_reg *r = ptx_nir_find_reg(w->ctx, name);
   struct block *b = w->block;
   bool whole;

   if (!r)
      return;
   whole = bits >= r->ty.bits;
   if (!whole && r->forgotten && !w->gone) {
      w->gone = r;
      w->gone_name = name;
   }
   if (!b)
      return;
   if (whole) {
      if (!guarded)
         BITSET_SET(b->def, r->live_index);
   } else if (!BITSET_TEST(b->def, r->live_index))
      BITSET_SET(b->use, r->live_index);
}

static void
operand(struct walk *w, const struct ptx_operand *op, unsigned bits, bool guarded)
{
   if (op->kind == PTX_OPERAND_REG) {
      touch(w, op->name, bits, guarded);
      if (op->name2)
         touch(w, op->name2, bits, guarded);
   }
   if (op->base)
      operand(w, op->base, 0, false);
   for (unsigned i = 0; i < op->nelems; i++)
      operand(w, &op->elems[i], bits, guarded);
}

static void
instruction(struct walk *w, const struct ptx_insn *insn)
{
   if (insn->guard)
      touch(w, insn->guard, 0, false);

   /* Read sources first, including an aliased destination. A guarded full
    * write neither kills the old value nor reads it on its own.
    */
   for (unsigned i = 1; i < insn->noperands; i++)
      operand(w, &insn->operands[i], 0, false);
   if (insn->noperands) {
      unsigned bits = result_bits(insn);
      operand(w, insn->operands, bits, insn->guard != NULL);
   }
}

const char *
ptx_nir_forgotten_read(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct walk w = { .ctx = ctx };

   instruction(&w, insn);
   return w.gone ? w.gone_name : NULL;
}

static struct block *
new_block(struct graph *g)
{
   struct block *b = &g->blocks[g->count++];

   b->use = rzalloc_array(g, BITSET_WORD, 3 * g->words);
   b->def = b->use + g->words;
   b->in = b->def + g->words;
   b->pending = true;
   return b;
}

static void
split(struct ptx_nir_ctx *ctx, struct graph *g, const struct ptx_nir_flat *flat)
{
   struct block *b = NULL;

   g->blocks = rzalloc_array(g, struct block, MAX2(1, flat->nstmts));
   for (unsigned i = 0; i < flat->nstmts; i++) {
      const struct ptx_stmt *s = flat->stmts[i];

      if (!b || s->kind == PTX_STMT_LABEL)
         b = new_block(g);
      if (s->kind == PTX_STMT_LABEL) {
         b->label = s;
         _mesa_hash_table_insert(g->labels, s->u.label.name, b);
         continue;
      }
      instruction(&(struct walk){ .ctx = ctx, .block = b }, &s->u.insn);
      if (leaves(ctx, &s->u.insn, &g->unknown)) {
         b->end = &s->u.insn;
         b = NULL;
      }
   }
}

static void
connect(struct graph *g, struct block *from, struct block *to)
{
   struct edge *e = ralloc(g, struct edge);
   e->from = from;
   e->next = to->pred;
   to->pred = e;
}

static bool
branch(struct graph *g, struct block *b, unsigned index)
{
   const struct ptx_insn *insn = b->end;
   if (index >= insn->noperands || insn->operands[index].kind != PTX_OPERAND_SYMBOL)
      return false;

   struct block *to = ptx_nir_hash_find(g->labels, insn->operands[index].name);
   if (!to)
      return false;
   if (!index) {
      connect(g, b, to);
      return true;
   }

   const struct ptx_branchtargets *t = to->label->u.label.targets;
   if (!t || !t->nnames)
      return false;
   for (unsigned i = 0; i < t->nnames; i++) {
      to = ptx_nir_hash_find(g->labels, t->names[i]);
      if (!to)
         return false;
      connect(g, b, to);
   }
   return true;
}

static bool
link_blocks(struct graph *g)
{
   for (unsigned i = 0; i < g->count; i++) {
      struct block *b = &g->blocks[i];
      if (i + 1 < g->count && (!b->end || b->end->guard))
         connect(g, b, b + 1);
      if (!b->end)
         continue;
      if (ptx_nir_is_op(b->end, "bra") && !branch(g, b, 0))
         return false;
      if (ptx_nir_is_op(b->end, "brx") && !branch(g, b, 1))
         return false;
   }
   return true;
}

/* Union what is live into a successor into its predecessor, less what the
 * predecessor surely writes.  A bit that is live at a block has a simple path
 * to a read, and each round takes it at least one step along the path, so
 * the solution takes no more rounds than there are blocks, or one when there
 * are none (the last round finds nothing changed).
 */
static bool
propagate(struct block *b, const struct block *to, unsigned words)
{
   bool changed = false;

   for (unsigned i = 0; i < words; i++) {
      BITSET_WORD in = b->in[i] | (to->in[i] & ~b->def[i]);
      changed |= b->in[i] != in;
      b->in[i] = in;
   }
   b->pending |= changed;
   return changed;
}

static unsigned
solve(struct graph *g)
{
   unsigned rounds = 0;
   bool again;

   for (unsigned i = 0; i < g->count; i++)
      memcpy(g->blocks[i].in, g->blocks[i].use, g->words * sizeof(BITSET_WORD));
   do {
      rounds++;
      again = false;
      for (unsigned i = g->count; i-- > 0;) {
         struct block *b = &g->blocks[i];
         if (!b->pending)
            continue;
         b->pending = false;
         for (struct edge *e = b->pred; e; e = e->next)
            again |= propagate(e->from, b, g->words);
      }
   } while (again);
   return rounds;
}

unsigned
ptx_nir_live(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat,
             unsigned *blocks)
{
   unsigned n = 0;
   struct graph *g = rzalloc(ctx->mem_ctx, struct graph);

   ctx->live = NULL;
   hash_table_foreach(ctx->regs, e) {
      struct ptx_nir_reg *r = e->data;
      r->live_index = n++;
   }
   ptx_nir_mark_address_use(ctx, flat, n);
   g->words = MAX2(1, BITSET_WORDS(n));
   g->labels = _mesa_string_hash_table_create(g);
   split(ctx, g, flat);
   if (g->unknown || !link_blocks(g)) {
      ralloc_free(g);
      return 0;
   }
   ctx->live = g->labels;
   if (blocks)
      *blocks = g->count;
   return solve(g);
}

bool
ptx_nir_live_at(struct ptx_nir_ctx *ctx, const char *label,
                const struct ptx_nir_reg *reg)
{
   const struct block *b = ctx->live ? ptx_nir_hash_find(ctx->live, label) : NULL;

   return !b || BITSET_TEST(b->in, reg->live_index);
}
