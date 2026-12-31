/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/callgraph.c: the NIR builder of libnvptx (CloudBSD fork): the walk of
 * the calls and the layout of a module.
 */

#include "ptx_nir_private.h"
#include "ptx_nir_insns.h"

/*
 * The index of the function of the name in the module, or -1.
 *
 * CloudBSD fork: the names of the functions are in a hash table, so that the
 * walk of the calls does not scan the functions of the module at every call:
 * a module of many functions with many calls made the walk quadratic.
 */
int
ptx_nir_find_func(struct ptx_nir_ctx *ctx, const char *name)
{
   void *data = ptx_nir_hash_find(ctx->funcs_by_name, name);

   return data ? (int)(uintptr_t)data - 1 : -1;
}

/*
 * The operands of a call: the return values, the function and the arguments
 * ("call.uni (retval0), f, (param0, param1);").  Only a call of a named
 * function is built: a call through a register has a prototype or a list of
 * targets, which the builder does not take.
 */

bool
ptx_nir_parse_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   struct ptx_nir_call *call)
{
   const struct ptx_operand *op;
   unsigned i = 0;

   memset(call, 0, sizeof(*call));

   if (insn->noperands && insn->operands[0].kind == PTX_OPERAND_LIST)
      call->rets = &insn->operands[i++];

   if (i >= insn->noperands) {
      ptx_nir_fail(ctx, insn->line, "the instruction call does not name a function");
      return false;
   }

   op = &insn->operands[i++];
   if (op->kind == PTX_OPERAND_REG) {
      ptx_nir_fail(ctx, insn->line, "a call through the register %s is not supported: "
                            "call the function by its name", op->name);
      return false;
   }
   if (op->kind != PTX_OPERAND_SYMBOL) {
      ptx_nir_fail(ctx, insn->line, "the instruction call does not name a function");
      return false;
   }
   call->callee = op->name;

   if (i < insn->noperands && insn->operands[i].kind == PTX_OPERAND_LIST)
      call->args = &insn->operands[i++];

   if (i != insn->noperands) {
      ptx_nir_fail(ctx, insn->line, "the call of %s has an operand after its "
                            "arguments: a prototype or a list of targets is "
                            "for a call through a register, which is not "
                            "supported", call->callee);
      return false;
   }

   return true;
}

/* How the walk of the call graph has seen a function. */
enum ptx_nir_visit {
   VISIT_NEW,
   VISIT_ACTIVE, /* its calls are being walked: a call to it is a cycle */
   VISIT_DONE,
};

/* The state of the walk of the call graph: the marks and the build order. */
struct ptx_nir_walk {
   enum ptx_nir_visit *visit;
   unsigned *order;
   unsigned *norder;
   unsigned path[PTX_NIR_MAX_CALL_DEPTH + 1]; /* the functions being walked, outermost first */
};

/*
 * A call that comes back to a function being walked: the functions of the cycle may be built as copies of one another
 * when each is safe to (recursion.c); the walk does not go into it again.
 */
static bool
recursion_allowed(struct ptx_nir_ctx *ctx, const struct ptx_module *module, const struct ptx_nir_walk *walk,
                  unsigned depth, unsigned target, unsigned line)
{
   unsigned from = depth;

   while (from > 0 && walk->path[from] != target)
      from--;
   for (unsigned i = from; i <= depth; i++) {
      const struct ptx_func *f = &module->funcs[walk->path[i]];
      const char *why = NULL;

      ctx->recursive[walk->path[i]] = true;
      if (!ptx_nir_recursion_safe(f, &why)) {
         ptx_nir_fail(ctx, line, "recursion is not supported: %s calls %s, which is already being called, and %s "
                      "%s, so its copies could share a value", module->funcs[walk->path[depth]].name,
                      module->funcs[target].name, f->name, why);
         return false;
      }
   }
   return true;
}

/*
 * Walk the calls of the statements of a function, depth first: the
 * functions it calls are marked in reach (the one that is called is placed
 * before the one that calls it in the order), and a call that comes back to
 * a function that is being walked is recursion, which is refused.  A call of
 * a function that does not exist, has no body or is a kernel is refused here
 * too, with the line of the call.
 *
 * CloudBSD fork: the walk is bounded in depth: the calls may not be nested
 * deeper than the inlining of the calls allows (PTX_NIR_MAX_CALL_DEPTH), so
 * that the walk is bounded by design and not only by the size of the module.
 */
static bool
scan_calls(struct ptx_nir_ctx *ctx, const struct ptx_module *module,
           unsigned fidx, struct ptx_nir_walk *walk,
           const struct ptx_stmt *stmts, unsigned nstmts, unsigned depth)
{
   enum ptx_nir_visit *visit = walk->visit;

   unsigned i;

   walk->path[depth] = fidx;
   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];
      struct ptx_nir_call call;
      int target;

      if (stmt->kind == PTX_STMT_SCOPE) {
         if (!scan_calls(ctx, module, fidx, walk,
                         stmt->u.scope.stmts, stmt->u.scope.nstmts, depth))
            return false;
         continue;
      }

      if (stmt->kind != PTX_STMT_INSN || strcmp(stmt->u.insn.opcode, "call"))
         continue;

      if (!ptx_nir_parse_call(ctx, &stmt->u.insn, &call))
         return false;

      target = ptx_nir_find_func(ctx, call.callee);
      if (target < 0) {
         ptx_nir_fail(ctx, stmt->line, "the function %s is not defined in the module",
                      call.callee);
         return false;
      }
      if (!module->funcs[target].has_body) {
         ptx_nir_fail(ctx, stmt->line, "the function %s has no body in the module: "
                               "linking another module is not supported",
                      call.callee);
         return false;
      }
      if (module->funcs[target].is_entry) {
         ptx_nir_fail(ctx, stmt->line, "%s is a kernel: a kernel cannot be called",
                      call.callee);
         return false;
      }
      if (visit[target] == VISIT_ACTIVE) {
         if (!recursion_allowed(ctx, module, walk, depth, target, stmt->line))
            return false;
         continue;
      }
      if (visit[target] == VISIT_NEW) {
         if (depth >= PTX_NIR_MAX_CALL_DEPTH) {
            ptx_nir_fail(ctx, stmt->line, "the call of %s is nested too deep: the "
                                  "limit is %u calls", call.callee,
                         PTX_NIR_MAX_CALL_DEPTH);
            return false;
         }

         visit[target] = VISIT_ACTIVE;
         if (!scan_calls(ctx, module, target, walk,
                         module->funcs[target].stmts,
                         module->funcs[target].nstmts, depth + 1))
            return false;
         visit[target] = VISIT_DONE;
         walk->order[(*walk->norder)++] = target;
      }
   }

   return true;
}

/* The layout of one function (or of one copy of it): its parameters and its objects. */
static bool
layout_into(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout, const struct ptx_func *func)
{
   layout->func = func;
   layout->params = _mesa_string_hash_table_create(ctx->mem_ctx);
   layout->scope = ptx_nir_scope_create(ctx, ctx->symbols);
   layout->formals = NULL;
   layout->scope_of = ctx->scope_of;
   layout->copies = NULL;
   layout->ncopies = 0;

   return ptx_nir_layout_params(ctx, layout) &&
          ptx_nir_layout_body(ctx, layout->scope_of, func->stmts, func->nstmts, layout->scope) &&
          ptx_nir_check_room(ctx, func, func->line);
}

/*
 * The copies of a function that is part of a recursion: a call nested in a call of the same function has objects of its own, as
 * a call frame has, so that what a copy stores in its objects is never what another copy reads.  The copies are laid out with
 * the function, one after the other, and the blocks of each copy have scopes of their own.
 */
static bool
layout_copies(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout, const struct ptx_func *func)
{
   layout->ncopies = PTX_NIR_RECURSION_INSTANCES - 1;
   layout->copies = ralloc_array(ctx->mem_ctx, struct ptx_nir_layout *, layout->ncopies);
   for (unsigned k = 0; k < layout->ncopies; k++) {
      struct ptx_nir_layout *copy = rzalloc(ctx->mem_ctx, struct ptx_nir_layout);

      layout->copies[k] = copy;
      ctx->scope_of = _mesa_pointer_hash_table_create(ctx->mem_ctx);
      if (!layout_into(ctx, copy, func))
         return false;
   }
   return true;
}

static bool
layout_func(struct ptx_nir_ctx *ctx, const struct ptx_module *module, const struct ptx_func *func)
{
   struct ptx_nir_layout *layout = &ctx->layouts[ctx->nlayouts++];
   struct hash_table *scope_of = ctx->scope_of;

   if (!layout_into(ctx, layout, func))
      return false;
   if (ctx->recursive[func - module->funcs] && !layout_copies(ctx, layout, func))
      return false;
   ctx->scope_of = scope_of;
   return true;
}

/*
 * The "extern .shared" arrays take the end of the static shared memory,
 * padded to their alignment, all at the same address.
 */
static void
layout_dynamic_shared(struct ptx_nir_ctx *ctx)
{
   struct ptx_nir_arena *arena = &ctx->arenas[PTX_NIR_SHARED];
   unsigned i;

   if (!ctx->ndyn)
      return;

   arena->used = align64(arena->used, ctx->dyn_align);
   for (i = 0; i < ctx->ndyn; i++)
      ctx->dyn[i]->offset = arena->used;
}

/*
 * The functions that are built, callees first (the walk finds recursion):
 * the kernel that is built and what it calls, or every function.
 */
static bool
scan_module(struct ptx_nir_ctx *ctx, const struct ptx_module *module,
            enum ptx_nir_visit *visit, unsigned *order, unsigned *norder)
{
   struct ptx_nir_walk walk = { visit, order, norder };
   unsigned i;

   for (i = 0; i < module->nfuncs; i++) {
      const struct ptx_func *func = &module->funcs[i];

      if (!func->is_entry ||
          (ctx->only_entry && strcmp(func->name, ctx->only_entry) != 0))
         continue;

      visit[i] = VISIT_ACTIVE;
      if (!scan_calls(ctx, module, i, &walk, func->stmts, func->nstmts, 0))
         return false;
      visit[i] = VISIT_DONE;
   }

   /* Every function is built: the callees come first all the same. */
   for (i = 0; !ctx->only_entry && i < module->nfuncs; i++) {
      if (module->funcs[i].is_entry || visit[i] != VISIT_NEW)
         continue;

      visit[i] = VISIT_ACTIVE;
      if (!scan_calls(ctx, module, i, &walk, module->funcs[i].stmts,
                      module->funcs[i].nstmts, 0))
         return false;
      visit[i] = VISIT_DONE;
      order[(*norder)++] = i;
   }

   return true;
}

/*
 * The kernels that are built each lay out from the end of the functions: the
 * spaces of two kernels overlap, and a space is as large as the largest.
 */
static bool
layout_entries(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   uint64_t base[PTX_NIR_NSPACES], high[PTX_NIR_NSPACES];
   unsigned i, s;

   for (s = 0; s < PTX_NIR_NSPACES; s++) {
      base[s] = ctx->arenas[s].used;
      high[s] = ctx->arenas[s].used;
   }

   for (i = 0; i < module->nfuncs; i++) {
      const struct ptx_func *func = &module->funcs[i];

      /* CloudBSD fork: one kernel alone, with its own room in the spaces. */
      if (!func->is_entry ||
          (ctx->only_entry && strcmp(func->name, ctx->only_entry) != 0))
         continue;

      for (s = 0; s < PTX_NIR_NSPACES; s++)
         ctx->arenas[s].used = base[s];

      if (!layout_func(ctx, module, func))
         return false;

      for (s = 0; s < PTX_NIR_NSPACES; s++)
         high[s] = MAX2(high[s], ctx->arenas[s].used);
   }

   for (s = 0; s < PTX_NIR_NSPACES; s++)
      ctx->arenas[s].used = high[s];

   return true;
}

/*
 * The layout of the module: where the objects and the parameters live.
 *
 * The objects of the module scope come first.  The plain functions that are
 * built (the ones a built kernel calls, found by walking the calls; every
 * one when the module is built whole) come next, one after the other: a call
 * is inlined, so a function and its callers live at the same time.  A kernel
 * then lays out its own parameters and objects from the end of those: the
 * spaces of two kernels overlap, because a launch runs one kernel, and a
 * space is as large as the largest of them.
 */
bool
ptx_nir_layout_module(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   enum ptx_nir_visit *visit;
   unsigned *order, norder = 0, i;

   ctx->nlayouts = 0;
   ctx->layouts = ralloc_array(ctx->mem_ctx, struct ptx_nir_layout,
                               module->nfuncs ? module->nfuncs : 1);
   ctx->recursive = rzalloc_array(ctx->mem_ctx, bool, module->nfuncs ? module->nfuncs : 1);
   visit = rzalloc_array(ctx->mem_ctx, enum ptx_nir_visit,
                         module->nfuncs ? module->nfuncs : 1);
   order = ralloc_array(ctx->mem_ctx, unsigned,
                        module->nfuncs ? module->nfuncs : 1);

   for (i = 0; i < module->ndecls; i++) {
      /* CloudBSD fork: the shared objects of the other kernels of the module take no room (shared_refs.c) */
      if (ptx_nir_decl_unused_by_kernel(ctx, module, &module->decls[i]))
         continue;
      if (!ptx_nir_layout_decl(ctx, &module->decls[i], module->decls[i].line,
                               ctx->symbols) ||
          !ptx_nir_check_room(ctx, NULL, module->decls[i].line))
         return false;
   }

   if (!scan_module(ctx, module, visit, order, &norder))
      return false;

   for (i = 0; i < norder; i++) {
      if (!layout_func(ctx, module, &module->funcs[order[i]]))
         return false;
   }

   if (!layout_entries(ctx, module))
      return false;

   if (ctx->only_entry && ctx->nlayouts == norder) {
      /*
       * CloudBSD fork: the diagnostic names the line of the module, which is
       * the line of its first function: the kernel that was asked for is not
       * in the module, so there is no line of its own to name.
       */
      ptx_nir_fail(ctx, module->nfuncs ? module->funcs[0].line : 0,
                   "the module has no kernel named %s", ctx->only_entry);
      return false;
   }

   layout_dynamic_shared(ctx);
   return ptx_nir_check_room(ctx, NULL, 0);
}
