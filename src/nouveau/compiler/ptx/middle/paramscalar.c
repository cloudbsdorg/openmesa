/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/paramscalar.c: the NIR builder of libnvptx (CloudBSD fork): which .param objects of a call are scalars.
 *
 * A .param object that every access loads or stores whole (one scalar of 1, 2, 4 or 8 bytes, at offset 0, with the type of
 * its own width) is a NIR variable: the argument of a call is then a value the constants follow.  Any other access (another
 * width, another offset, a vector, the address of the object as a value, a name in any other instruction) makes it memory,
 * as it was before.  The decision is taken before the build, from every access of the object: the accesses of the function
 * that declares it, and the accesses of every function it is passed to (as its formal, down the calls).  A decision taken
 * at the first access would leave the other accesses to memory that nobody wrote.
 */

#include "ptx_nir_private.h"

/* The longest chain of calls the decision follows: the limit of the inlining. */
#define PARAM_WALK_DEPTH PTX_NIR_MAX_CALL_DEPTH

struct param_frame {
   const struct ptx_func *func;
   const char *name;
};

struct param_walk {
   struct ptx_nir_ctx *ctx;
   uint64_t size;
   struct param_frame stack[PARAM_WALK_DEPTH + 1];
   unsigned depth;
};

static bool
whole_in_function(struct param_walk *w, const struct ptx_func *f, const char *name);

/* Does the operand name the object, anywhere in it? */
static bool
mentions(const struct ptx_operand *op, const char *name)
{
   if (op->kind == PTX_OPERAND_SYMBOL)
      return op->name && !strcmp(op->name, name);
   if (op->kind == PTX_OPERAND_ADDRESS)
      return op->base && mentions(op->base, name);
   for (unsigned i = 0; op->elems && i < op->nelems; i++) {
      if (mentions(&op->elems[i], name))
         return true;
   }
   return false;
}

static bool
is_vector_modifier(const char *m)
{
   return !strcmp(m, "v2") || !strcmp(m, "v4") || !strcmp(m, "v8");
}

/* The type of a ld.param or st.param without a vector: false for a vector or when no type is named. */
static bool
param_access_type(const struct ptx_insn *insn, struct ptx_nir_ty *ty)
{
   bool typed = false, param = false;

   for (unsigned i = 0; i < insn->nmodifiers; i++) {
      param |= !strcmp(insn->modifiers[i], "param");
      if (is_vector_modifier(insn->modifiers[i]))
         return false;
      if (!typed && ptx_nir_ty_of_modifier(insn->modifiers[i], ty))
         typed = true;
   }
   return typed && param;
}

/* ld.param or st.param of the object whole: its address is the object at offset 0 and the type is its width. */
static bool
access_whole(const struct param_walk *w, const struct ptx_insn *insn, const char *name)
{
   bool is_ld = !strcmp(insn->opcode, "ld");
   const struct ptx_operand *addr, *value;
   struct ptx_nir_ty ty;

   if ((!is_ld && strcmp(insn->opcode, "st")) || insn->noperands != 2 || !param_access_type(insn, &ty))
      return false;
   addr = &insn->operands[is_ld ? 1 : 0];
   value = &insn->operands[is_ld ? 0 : 1];
   if (addr->kind != PTX_OPERAND_ADDRESS || addr->offset != 0 || !addr->base || addr->base->kind != PTX_OPERAND_SYMBOL ||
       !mentions(addr, name) || mentions(value, name))
      return false;
   return ty.bits == w->size * 8 && (ty.bits == 8 || ty.bits == 16 || ty.bits == 32 || ty.bits == 64);
}

/* The formal of the callee that an element of the call's list is: the list of the results or of the arguments. */
static bool
formal_whole(struct param_walk *w, const struct ptx_insn *insn, const char *name)
{
   unsigned i = 0;
   const struct ptx_operand *rets = NULL, *args = NULL;
   int target;
   const struct ptx_func *callee;

   if (insn->noperands && insn->operands[0].kind == PTX_OPERAND_LIST)
      rets = &insn->operands[i++];
   if (i >= insn->noperands || insn->operands[i].kind != PTX_OPERAND_SYMBOL)
      return false;
   target = ptx_nir_find_func(w->ctx, insn->operands[i++].name);
   if (i < insn->noperands && insn->operands[i].kind == PTX_OPERAND_LIST)
      args = &insn->operands[i++];
   if (target < 0 || i != insn->noperands || !w->ctx->module->funcs[target].has_body)
      return false;
   callee = &w->ctx->module->funcs[target];

   for (unsigned pass = 0; pass < 2; pass++) {
      const struct ptx_operand *list = pass ? args : rets;
      const struct ptx_decl *formals = pass ? callee->params : callee->ret_params;
      unsigned nformals = pass ? callee->nparams : callee->nret_params;

      for (unsigned k = 0; list && k < list->nelems; k++) {
         if (!mentions(&list->elems[k], name))
            continue;
         if (list->elems[k].kind != PTX_OPERAND_SYMBOL || k >= nformals || !whole_in_function(w, callee, formals[k].name))
            return false;
      }
   }
   return true;
}

static bool
insn_whole(struct param_walk *w, const struct ptx_insn *insn, const char *name)
{
   bool found = false;

   for (unsigned i = 0; i < insn->noperands; i++)
      found |= mentions(&insn->operands[i], name);
   if (!found)
      return true;
   return !strcmp(insn->opcode, "call") ? formal_whole(w, insn, name) : access_whole(w, insn, name);
}

static bool
stmts_whole(struct param_walk *w, const struct ptx_stmt *stmts, unsigned n, const char *name)
{
   for (unsigned i = 0; i < n; i++) {
      if (stmts[i].kind == PTX_STMT_INSN && !insn_whole(w, &stmts[i].u.insn, name))
         return false;
      if (stmts[i].kind == PTX_STMT_SCOPE && !stmts_whole(w, stmts[i].u.scope.stmts, stmts[i].u.scope.nstmts, name))
         return false;
   }
   return true;
}

/* Every access of the name in the function, which is a formal of it (or the object itself in its declaring scope). */
static bool
whole_in_function(struct param_walk *w, const struct ptx_func *f, const char *name)
{
   bool whole;

   /* the chain of calls is a recursion or too long: the accesses on the stack are being decided by the frames above */
   for (unsigned i = 0; i < w->depth; i++) {
      if (w->stack[i].func == f && !strcmp(w->stack[i].name, name))
         return true;
   }
   if (w->depth >= PARAM_WALK_DEPTH)
      return false;
   w->stack[w->depth++] = (struct param_frame){ f, name };
   whole = stmts_whole(w, f->stmts, f->nstmts, name);
   w->depth--;
   return whole;
}

/*
 * Is the object, declared in the statements given (the rest of its own block), only loaded and stored whole by them and
 * by every function it is passed to?
 */
bool
ptx_nir_param_object_is_scalar(struct ptx_nir_ctx *ctx, const struct ptx_func *owner, const char *name, uint64_t size,
                               const struct ptx_stmt *stmts, unsigned nstmts)
{
   struct param_walk *w = rzalloc(ctx->mem_ctx, struct param_walk);
   bool whole;

   w->ctx = ctx;
   w->size = size;
   w->stack[w->depth++] = (struct param_frame){ owner, name };
   whole = stmts_whole(w, stmts, nstmts, name);
   ralloc_free(w);
   return whole;
}
