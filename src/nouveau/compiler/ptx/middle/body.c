/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/body.c: the NIR builder of libnvptx (CloudBSD fork): the body of a
 * function: declarations, labels and statements.
 */

#include "ptx_nir_private.h"

/* The variables of the registers a declaration names. */
static bool
declare_regs(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
             unsigned line)
{
   struct ptx_nir_ty ty;
   unsigned count, i;

   if (!ptx_nir_ty_of_ptx_type(decl->type, &ty)) {
      ptx_nir_fail(ctx, line, "the type of the register %s is not supported yet",
                   decl->name);
      return false;
   }

   count = decl->param_count ? decl->param_count : 1;
   for (i = 0; i < count; i++) {
      const struct glsl_type *type = ptx_nir_glsl_type_of_access(&ty);
      struct ptx_nir_reg *reg;
      nir_variable *var;
      char *name;

      if (decl->param_count)
         name = ralloc_asprintf(ctx->mem_ctx, "%s%u", decl->name, i);
      else
         name = ralloc_strdup(ctx->mem_ctx, decl->name);

      var = nir_local_variable_create(ctx->impl, type, name);

      reg = ralloc(ctx->mem_ctx, struct ptx_nir_reg);
      reg->var = var;
      reg->ty = ty;
      reg->type = decl->type;
      reg->space = PTX_NIR_NSPACES;
      reg->space_conflict = false;
      reg->maybe_const = false;
      _mesa_hash_table_insert(ctx->regs, name, reg);
   }

   return true;
}

/* The declarations of a body, in the scopes they live in. */
static bool
declare_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
             unsigned nstmts)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      switch (stmt->kind) {
      case PTX_STMT_DECL:
         if (stmt->u.decl.space == PTX_SPACE_REG &&
             !declare_regs(ctx, &stmt->u.decl, stmt->line))
            return false;
         break;

      case PTX_STMT_SCOPE:
         if (!declare_body(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts))
            return false;
         break;

      default:
         break;
      }
   }

   return true;
}

/*
 * The statements of a body, in the order they are lowered: the labels and
 * the instructions, with the scopes opened.  The declarations are not in
 * the list: they have been read already, and a statement that follows one
 * is the statement that follows the one before it.
 */
struct ptx_nir_flat {
   const struct ptx_stmt **stmts;
   const struct ptx_nir_scope **scopes; /* the scope of each statement */
   unsigned nstmts;
};

/* How many statements of the list the body holds, scopes included. */
static unsigned
count_flat(const struct ptx_stmt *stmts, unsigned nstmts)
{
   unsigned i, n = 0;

   for (i = 0; i < nstmts; i++) {
      if (stmts[i].kind == PTX_STMT_SCOPE)
         n += count_flat(stmts[i].u.scope.stmts, stmts[i].u.scope.nstmts);
      else if (stmts[i].kind != PTX_STMT_DECL)
         n++;
   }

   return n;
}

static bool
flatten_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
             unsigned nstmts, const struct ptx_nir_scope *scope,
             struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      if (stmt->kind == PTX_STMT_SCOPE) {
         struct hash_entry *entry = _mesa_hash_table_search(ctx->scope_of,
                                                            stmt);

         /*
          * CloudBSD fork: the scope of a block is known when the body is
          * laid out.  A block whose scope is not known is a defect of the
          * builder, and it must be a diagnostic and not a crash.
          */
         if (!entry || !entry->data) {
            ptx_nir_fail(ctx, stmt->line, "the scope of the block at line %u is not "
                  "known", stmt->line);
            return false;
         }

         if (!flatten_body(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts,
                           entry->data, flat))
            return false;
         continue;
      }

      if (stmt->kind != PTX_STMT_DECL) {
         flat->scopes[flat->nstmts] = scope;
         flat->stmts[flat->nstmts++] = stmt;
      }
   }

   return true;
}

/*
 * CloudBSD fork: the registers that may hold the address of an initialized
 * object.  The data of such an object is in the constant buffer of the launch
 * and its address is an offset into it, which no global access can read; the
 * builder follows the address while it can (mem.c, arith.c) and refuses an
 * access through a register it can no longer follow.  This pass finds the
 * registers that need the refusal: a register that is written from the
 * address of an object, or from a register that is, by anything but a load.
 * It looks at the whole function, not at the order the code is reached in, so
 * a loop, a select and a join cannot hide an address from it.
 */
static bool
operand_may_be_constdata(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   const struct ptx_nir_symbol *sym;
   struct ptx_nir_reg *reg;
   unsigned i;

   switch (op->kind) {
   case PTX_OPERAND_REG:
      reg = ptx_nir_find_reg(ctx, op->name);
      return reg && reg->maybe_const;
   case PTX_OPERAND_SYMBOL:
      sym = ptx_nir_find_symbol(ctx, op->name);
      return sym && sym->space == PTX_NIR_CONST;
   case PTX_OPERAND_VECTOR:
      for (i = 0; i < op->nelems; i++) {
         if (operand_may_be_constdata(ctx, &op->elems[i]))
            return true;
      }
      return false;
   default:
      return false;
   }
}

/* Mark the register or the registers of a destination operand; true if one is new. */
static bool
mark_constdata_dest(struct ptx_nir_ctx *ctx, const struct ptx_operand *op)
{
   struct ptx_nir_reg *reg;
   bool changed = false;
   unsigned i;

   if (op->kind == PTX_OPERAND_VECTOR) {
      for (i = 0; i < op->nelems; i++)
         changed |= mark_constdata_dest(ctx, &op->elems[i]);
      return changed;
   }

   if (op->kind != PTX_OPERAND_REG)
      return false;

   reg = ptx_nir_find_reg(ctx, op->name);
   /* A predicate is a truth value, never an address (and a compare of two addresses is not one). */
   if (!reg || reg->maybe_const || reg->type == PTX_TYPE_PRED)
      return false;

   reg->maybe_const = true;
   return true;
}

/* The instructions whose result is what memory holds, not a copy of an operand. */
static bool
result_is_loaded_data(const struct ptx_insn *insn)
{
   static const char *const loads[] = { "ld", "ldu", "atom", "ldmatrix" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(loads); i++) {
      if (!strcmp(insn->opcode, loads[i]))
         return true;
   }

   return false;
}

/* Does the access name a space that is not local memory (a spill)? */
static bool
names_other_space(const struct ptx_insn *insn)
{
   return ptx_nir_insn_names_space(insn, PTX_NIR_GLOBAL) ||
          ptx_nir_insn_names_space(insn, PTX_NIR_SHARED) ||
          ptx_nir_insn_names_space(insn, PTX_NIR_CONST);
}

static void
mark_constdata_regs(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat)
{
   const struct ptx_nir_scope *scope = ctx->scope;
   bool changed = true, local_holds = false;
   unsigned i, j;

   while (changed) {
      changed = false;

      for (i = 0; i < flat->nstmts; i++) {
         const struct ptx_insn *insn;
         bool from_source = false;

         if (flat->stmts[i]->kind != PTX_STMT_INSN)
            continue;

         insn = &flat->stmts[i]->u.insn;
         ctx->scope = flat->scopes[i];
         if (insn->noperands < 2)
            continue;

         /* A store of such an address to local memory: what is loaded from there may be one. */
         if (!strcmp(insn->opcode, "st")) {
            if (!local_holds && !names_other_space(insn) &&
                operand_may_be_constdata(ctx, &insn->operands[1])) {
               local_holds = changed = true;
            }
            continue;
         }

         if (!strcmp(insn->opcode, "ld"))
            from_source = local_holds && !names_other_space(insn);
         else if (!result_is_loaded_data(insn)) {
            for (j = 1; j < insn->noperands && !from_source; j++)
               from_source = operand_may_be_constdata(ctx, &insn->operands[j]);
         }

         if (from_source && mark_constdata_dest(ctx, &insn->operands[0]))
            changed = true;
      }
   }

   ctx->scope = scope;
}

/* The labels of a body get a block each. */
static bool
make_labels(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < flat->nstmts; i++) {
      const struct ptx_stmt *stmt = flat->stmts[i];

      if (stmt->kind != PTX_STMT_LABEL)
         continue;

      if (ptx_nir_find_label(ctx, stmt->u.label.name)) {
         ptx_nir_fail(ctx, stmt->line, "the label %s is defined twice", stmt->u.label.name);
         return false;
      }

      _mesa_hash_table_insert(ctx->labels, stmt->u.label.name,
                              nir_block_create(ctx->impl));
      if (stmt->u.label.targets)
         _mesa_hash_table_insert(ctx->label_targets, stmt->u.label.name,
                                 stmt->u.label.targets);
   }

   return true;
}

/* The body of a function. */
static bool
lower_body(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < flat->nstmts; i++) {
      const struct ptx_stmt *stmt = flat->stmts[i];

      if (stmt->kind == PTX_STMT_LABEL) {
         nir_block *label = ptx_nir_find_label(ctx, stmt->u.label.name);

         ptx_nir_enter_label(ctx, stmt->u.label.name, ctx->block != NULL);
         if (ctx->block) {
            /* The block that ends here falls into the label. */
            nir_goto(&ctx->b, label);
         }

         label->cf_node.parent = &ctx->impl->cf_node;
         exec_list_push_tail(&ctx->impl->body, &label->cf_node.node);
         ctx->b.cursor = nir_after_block(label);
         ctx->block = label;
         continue;
      }

      if (!ctx->block) {
         /* The code after a jump: a block of its own that nothing enters. */
         ctx->block = ptx_nir_new_block(ctx);
         ctx->b.cursor = nir_after_block(ctx->block);
      }

      ctx->scope = flat->scopes[i];
      if (!ptx_nir_lower_insn(ctx, &stmt->u.insn))
         return false;

      if (ctx->failed)
         return false;
   }

   return true;
}

/* Every block of the function ends with a jump. */
static void
end_blocks(struct ptx_nir_ctx *ctx)
{
   nir_foreach_block_unstructured(block, ctx->impl) {
      if (nir_block_ends_in_jump(block))
         continue;

      ctx->b.cursor = nir_after_block(block);
      nir_jump(&ctx->b, nir_jump_return);
   }
}

/*
 * The body of a function with the layout: its registers, its labels and its
 * statements, written at the cursor.  The function that a call inlines is
 * built the same way, with the state of its caller put aside.
 */
bool
ptx_nir_lower_function_body(struct ptx_nir_ctx *ctx,
                            const struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   struct ptx_nir_flat flat;
   unsigned n;

   ctx->layout = layout;
   ctx->scope = layout->scope;
   ctx->regs = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->labels = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->label_targets = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->label_spaces = _mesa_string_hash_table_create(ctx->mem_ctx);

   if (!declare_body(ctx, func->stmts, func->nstmts) ||
       !ptx_nir_init_locals(ctx, func->stmts, func->nstmts))
      return false;

   n = count_flat(func->stmts, func->nstmts);
   flat.stmts = ralloc_array(ctx->mem_ctx, const struct ptx_stmt *, n ? n : 1);
   flat.scopes = ralloc_array(ctx->mem_ctx, const struct ptx_nir_scope *,
                              n ? n : 1);
   flat.nstmts = 0;
   flatten_body(ctx, func->stmts, func->nstmts, layout->scope, &flat);
   if (ctx->failed)
      return false;

   mark_constdata_regs(ctx, &flat);

   return make_labels(ctx, &flat) && lower_body(ctx, &flat);
}

/* The function of the module. */
bool
ptx_nir_lower_func(struct ptx_nir_ctx *ctx, const struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   nir_function *function = nir_function_create(ctx->shader, func->name);
   nir_block *start;

   ctx->root = func;
   ctx->aliases = layout->formals;
   ctx->ret_block = NULL;
   function->is_entrypoint = func->is_entry;
   ctx->impl = nir_function_impl_create(function);
   ctx->impl->structured = false;
   ctx->b = nir_builder_create(ctx->impl);

   /*
    * The implementation starts with a link from the start block to the end
    * block.  The body of the function replaces it.
    */
   start = nir_start_block(ctx->impl);
   nir_block_remove_pred(ctx->impl->end_block, start);
   start->successors[0] = NULL;
   ctx->block = start;
   ctx->b.cursor = nir_after_block(start);

   if (!ptx_nir_lower_function_body(ctx, layout))
      return false;

   end_blocks(ctx);

   return true;
}
