/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/call.c: the NIR builder of libnvptx (CloudBSD fork): the inlining of
 * a call.
 */

#include "ptx_nir_private.h"

/*
 * call: the function is built where the call stands.  The objects the call
 * names are the caller's .param objects: the parameters and the return
 * values of the function become those objects (the names of the function
 * stand for the objects of the call), so a store of the caller is what the
 * function reads, and what the function stores is what the caller reads
 * after the call.  A ret of the function goes to the block after the call.
 * A function that calls itself, or calls one that calls it, is refused
 * before the build (scan_calls, in callgraph.c), so the inlining ends.
 */
static bool
bind_formals(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_decl *formals, unsigned nformals,
             const struct ptx_operand *list, const char *what,
             const char *callee, struct hash_table *aliases)
{
   unsigned n = list ? list->nelems : 0, i;

   if (n != nformals) {
      ptx_nir_fail(ctx, insn->line, "the call of %s gives %u %s%s and the function "
                            "takes %u", callee, n, what, n == 1 ? "" : "s",
                   nformals);
      return false;
   }

   for (i = 0; i < n; i++) {
      const struct ptx_operand *arg = &list->elems[i];
      const struct ptx_nir_symbol *actual;
      uint64_t size;
      unsigned align;

      if (arg->kind != PTX_OPERAND_SYMBOL) {
         ptx_nir_fail(ctx, insn->line, "the %s %u of the call of %s is not a .param "
                               "object: a register or a constant is not "
                               "supported", what, i, callee);
         return false;
      }

      actual = ptx_nir_param_object(ctx, arg);
      if (!actual) {
         ptx_nir_fail(ctx, insn->line, "the %s %s of the call of %s is not a .param "
                               "object of the caller", what, arg->name, callee);
         return false;
      }

      if (!ptx_nir_decl_geometry(ctx, &formals[i], insn->line, "parameter", &size,
                                 &align))
         return false;

      if (size != actual->size) {
         ptx_nir_fail(ctx, insn->line, "the %s %s of the call of %s takes %llu bytes "
                               "and %s of the function takes %llu",
                      what, arg->name, callee, (unsigned long long)actual->size,
                      formals[i].name, (unsigned long long)size);
         return false;
      }

      /*
       * CloudBSD fork: the formal is the caller's object itself, so the
       * builder's record of the space of the value stored in it (the spill
       * map) is the same object for the caller and the callee.
       */
      _mesa_hash_table_insert(aliases, formals[i].name, (void *)actual);
   }

   return true;
}

/*
 * The call of a function of the module: its callee, its layout and the
 * aliases that make the callee's formals the caller's .param objects.  The
 * build and the analysis of the kinds (constunit.c) ask the same function, so
 * they take the same callee for the same call.
 */
bool
ptx_nir_bind_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                  struct ptx_nir_call *call, const struct ptx_func **callee_out,
                  const struct ptx_nir_layout **layout_out, struct hash_table **aliases_out)
{
   const struct ptx_func *callee;
   const struct ptx_nir_layout *layout = NULL;
   struct hash_table *aliases;
   unsigned i;
   int target;

   if (!ptx_nir_parse_call(ctx, insn, call))
      return false;

   target = ptx_nir_find_func(ctx, call->callee);
   if (target < 0 || !ctx->module->funcs[target].has_body) {
      ptx_nir_fail(ctx, insn->line, "the function %s is not defined in the module",
                   call->callee);
      return false;
   }
   callee = &ctx->module->funcs[target];

   /* CloudBSD fork: a call that would be one copy of a recursion too many has no layout: it is built as the mark of the recursion */
   if (ptx_nir_active_instances(ctx, callee) >= PTX_NIR_RECURSION_INSTANCES) {
      *callee_out = callee;
      *layout_out = NULL;
      *aliases_out = NULL;
      return true;
   }

   for (i = 0; i < ctx->nlayouts; i++) {
      if (ctx->layouts[i].func == callee)
         layout = &ctx->layouts[i];
   }
   if (!layout) {
      ptx_nir_fail_internal(ctx, insn->line, "internal error: the function %s has no layout",
                   call->callee);
      return false;
   }
   /* CloudBSD fork: a call nested in a call of the same function has the objects of a copy of its own (callgraph.c) */
   if (ptx_nir_active_instances(ctx, callee) > 0) {
      unsigned k = ptx_nir_active_instances(ctx, callee) - 1;

      if (k >= layout->ncopies) {
         ptx_nir_fail_internal(ctx, insn->line, "internal error: the function %s has no layout for a copy of its own", call->callee);
         return false;
      }
      layout = layout->copies[k];
   }
   if (ctx->call_depth >= PTX_NIR_MAX_CALL_DEPTH) {
      ptx_nir_fail(ctx, insn->line, "the call of %s is nested too deep: the limit is "
                            "%u calls", call->callee, PTX_NIR_MAX_CALL_DEPTH);
      return false;
   }

   aliases = _mesa_string_hash_table_create(ctx->mem_ctx);
   if (!bind_formals(ctx, insn, callee->ret_params, callee->nret_params,
                     call->rets, "return value", call->callee, aliases) ||
       !bind_formals(ctx, insn, callee->params, callee->nparams, call->args,
                     "argument", call->callee, aliases))
      return false;

   *callee_out = callee;
   *layout_out = layout;
   *aliases_out = aliases;
   return true;
}

bool
ptx_nir_lower_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_call call;
   const struct ptx_func *callee;
   const struct ptx_nir_layout *layout = NULL, *saved_layout = ctx->layout;
   const struct ptx_nir_scope *saved_scope = ctx->scope;
   struct hash_table *saved_regs = ctx->regs, *saved_labels = ctx->labels, *saved_targets = ctx->label_targets;
   struct hash_table *saved_spaces = ctx->label_spaces, *saved_live = ctx->live;
   struct hash_table *saved_aliases = ctx->aliases, *aliases;
   nir_block *saved_ret = ctx->ret_block, *cont;
   struct ptx_nir_spill_set saved_ret_spills = ctx->ret_spills;

   if (!ptx_nir_bind_call(ctx, insn, &call, &callee, &layout, &aliases))
      return false;

   if (!layout)
      return ptx_nir_lower_recursion_mark(ctx, insn);

   cont = nir_block_create(ctx->impl);
   ctx->aliases = aliases;
   ctx->ret_block = cont;
   ctx->ret_spills = (struct ptx_nir_spill_set){ 0 };
   ctx->call_stack[ctx->call_depth++] = callee;

   if (!ptx_nir_lower_function_body(ctx, layout))
      return false;

   /* The end of the body falls into the block after the call. */
   if (ctx->block) {
      ptx_nir_spills_join(ctx, &ctx->ret_spills);
      nir_goto(&ctx->b, cont);
   }

   /* After the call the slots are the join of the ways out of the function. */
   if (ctx->ret_spills.set)
      ptx_nir_spills_restore(ctx, &ctx->ret_spills);
   ptx_nir_spills_free(&ctx->ret_spills);
   ctx->ret_spills = saved_ret_spills;

   ctx->call_depth--;
   ctx->layout = saved_layout;
   ctx->scope = saved_scope;
   ctx->regs = saved_regs;
   ctx->labels = saved_labels;
   ctx->label_targets = saved_targets; /* the .branchtargets of the caller: a brx after a call reads them */
   ctx->label_spaces = saved_spaces;
   ctx->live = saved_live;
   ctx->aliases = saved_aliases;
   ctx->ret_block = saved_ret;

   cont->cf_node.parent = &ctx->impl->cf_node;
   exec_list_push_tail(&ctx->impl->body, &cont->cf_node.node);
   ctx->b.cursor = nir_after_block(cont);
   ctx->block = cont;
   return true;
}
