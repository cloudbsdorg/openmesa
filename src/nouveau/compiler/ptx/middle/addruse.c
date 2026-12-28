/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/addruse.c: the NIR builder of libnvptx (CloudBSD fork): which
 * registers are ever used as an address.
 *
 * The state space of a register matters only where an access goes through it.
 * A register that holds data (a double loaded from memory, a count) has no
 * space to keep at a loop, and a rule that two spaces on the ways of a loop
 * refuse the module (joins.c) must not fire for it.  A register is an
 * address when it is the base of an access, a value that is stored or sent in
 * a call or an atomic (it may be a pointer that is read back later), or a
 * register a value of the kind flows into: a result that is an address makes
 * every register it was computed from one (the flow is followed through every
 * instruction, whatever it does to the value, so that it is never missed).
 *
 * One pass over the instructions makes the edges from a result to the
 * registers it reads, and a walk over the edges from the seeds marks the
 * rest: work is the number of operands, not their product.
 */

#include "ptx_nir_private.h"

/* The operand of a selp that holds the predicate. */
#define SELP_PREDICATE 3

/* The width of an address in a register. */
#define ADDRESS_BITS 64


/* An edge from a result to a register that its instruction reads. */
struct use_edge {
   const struct ptx_nir_reg *from;
   struct ptx_nir_reg *to;
   unsigned next; /* the next edge of the same result, 1-based, 0 for none */
};

struct use_graph {
   struct ptx_nir_ctx *ctx;
   struct use_edge *edges;
   unsigned nedges, capacity;
   unsigned *head; /* by live_index: the first edge of a result, 1-based */
   struct ptx_nir_reg **stack;
   unsigned top;
};

static void
mark(struct use_graph *g, struct ptx_nir_reg *r)
{
   if (!r || r->address_used)
      return;
   r->address_used = true;
   g->stack[g->top++] = r;
}

static void
mark_name(struct use_graph *g, const char *name)
{
   mark(g, ptx_nir_find_reg(g->ctx, name));
}

/* Every register of an operand, the base of an address and the elements of a vector included. */
static void
each_register(const struct ptx_operand *op, void (*fn)(void *, const char *), void *data)
{
   if (op->kind == PTX_OPERAND_REG) {
      fn(data, op->name);
      if (op->name2)
         fn(data, op->name2);
   }
   if (op->base)
      each_register(op->base, fn, data);
   for (unsigned i = 0; i < op->nelems; i++)
      each_register(&op->elems[i], fn, data);
}

static void
seed_name(void *data, const char *name)
{
   mark_name(data, name);
}

/* The instruction reads the register: an edge from every result of the instruction. */
struct edge_ctx {
   struct use_graph *g;
   struct ptx_nir_reg *results[PTX_MAX_VECTOR];
   unsigned nresults;
};

static void
add_edges(void *data, const char *name)
{
   struct edge_ctx *e = data;
   struct ptx_nir_reg *to = ptx_nir_find_reg(e->g->ctx, name);
   struct use_graph *g = e->g;

   for (unsigned i = 0; to && i < e->nresults; i++) {
      if (g->nedges == g->capacity) {
         g->capacity = g->capacity ? 2 * g->capacity : 64;
         g->edges = reralloc(g, g->edges, struct use_edge, g->capacity);
      }
      g->edges[g->nedges] = (struct use_edge){ e->results[i], to, g->head[e->results[i]->live_index] };
      g->head[e->results[i]->live_index] = ++g->nedges;
   }
}

static void
note_names(void *data, const char *name)
{
   struct edge_ctx *e = data;
   struct ptx_nir_reg *r = ptx_nir_find_reg(e->g->ctx, name);

   /* an address is 64 bits wide: what is narrower is a number */
   if (r && r->ty.bits == ADDRESS_BITS && e->nresults < ARRAY_SIZE(e->results))
      e->results[e->nresults++] = r;
}

/* An instruction whose first operand is not a register stores or sends what it reads. */
static bool
sends_values(const struct ptx_insn *insn)
{
   return !insn->noperands ||
          (insn->operands[0].kind != PTX_OPERAND_REG &&
           insn->operands[0].kind != PTX_OPERAND_VECTOR) ||
          ptx_nir_is_op(insn, "atom") || ptx_nir_is_op(insn, "red") ||
          ptx_nir_is_op(insn, "call");
}

/*
 * Does the result of the instruction carry the pointers it reads?  A move, a
 * select, the sum or the difference of a pointer and an integer, a mask, a
 * minimum, and a conversion of an integer to an integer do.  A product, a
 * shift, a comparison, an operation on floats and a conversion from or to a
 * float make a number, which is not a pointer, so the registers it reads
 * are not addresses because of it.
 */
static bool
carries_pointers(const struct ptx_insn *insn)
{
   static const char *const carriers[] = {
      "mov", "cvta", "add", "sub", "mad", "selp", "and", "or", "xor", "min", "max", "cvt",
   };
   struct ptx_nir_ty ty;
   bool known = false;

   for (unsigned i = 0; i < ARRAY_SIZE(carriers); i++)
      known = known || ptx_nir_is_op(insn, carriers[i]);
   for (unsigned i = 0; known && i < insn->nmodifiers; i++) {
      if (ptx_nir_ty_of_modifier(insn->modifiers[i], &ty) && ty.is_float)
         return false;
   }
   return known;
}

static void
read_instruction(struct use_graph *g, const struct ptx_insn *insn)
{
   struct edge_ctx e = { .g = g };

   for (unsigned i = 0; i < insn->noperands; i++) {
      const struct ptx_operand *op = &insn->operands[i];

      if (op->kind == PTX_OPERAND_ADDRESS && op->base)
         each_register(op->base, seed_name, g);
      if (op->kind == PTX_OPERAND_LIST)
         each_register(op, seed_name, g);
   }
   if (sends_values(insn)) {
      /* the first operand of an atom is the register that gets the old value: no address goes to it */
      for (unsigned i = ptx_nir_is_op(insn, "atom") ? 1 : 0; i < insn->noperands; i++)
         each_register(&insn->operands[i], seed_name, g);
      return;
   }
   if (!carries_pointers(insn))
      return;
   each_register(&insn->operands[0], note_names, &e);
   for (unsigned i = 1; i < insn->noperands; i++) {
      /* the predicate of a selp chooses an address, it is not one */
      if (ptx_nir_is_op(insn, "selp") && i == SELP_PREDICATE)
         continue;
      each_register(&insn->operands[i], add_edges, &e);
   }
}

static void
follow(struct use_graph *g)
{
   while (g->top) {
      const struct ptx_nir_reg *from = g->stack[--g->top];

      for (unsigned i = g->head[from->live_index]; i; i = g->edges[i - 1].next)
         mark(g, g->edges[i - 1].to);
   }
}

void
ptx_nir_mark_address_use(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat, unsigned nregs)
{
   struct use_graph *g = rzalloc(ctx->mem_ctx, struct use_graph);

   g->ctx = ctx;
   g->head = rzalloc_array(g, unsigned, MAX2(1, nregs));
   g->stack = rzalloc_array(g, struct ptx_nir_reg *, MAX2(1, nregs));
   hash_table_foreach(ctx->regs, e) {
      ((struct ptx_nir_reg *)e->data)->address_used = false;
   }
   for (unsigned i = 0; i < flat->nstmts; i++) {
      if (flat->stmts[i]->kind == PTX_STMT_INSN)
         read_instruction(g, &flat->stmts[i]->u.insn);
   }
   follow(g);
   ralloc_free(g);
}
