/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/shared_refs.c: the shared memory of a kernel is what the kernel uses (CloudBSD fork).  clang writes the .shared object of a kernel at
 * module scope (a static of the function, named after it), so a module of many kernels declares the shared objects of all of them, and a kernel
 * that is built alone must not be given room for the others: ptxas gives a kernel the shared objects that it and what it calls name.  This
 * file finds the names that the kernel being built mentions (its statements, and those of the plain functions it names, as a call or as an
 * address), and the layout of the module leaves out a shared object that is not among them.
 *
 * Time: O(statements of the kernel and of its callees) once for a kernel; the initializers are read once, and every later question is a hash lookup.  Space: one entry for
 * each name mentioned.
 */

#include "ptx_nir_insns.h"

/* A name enters once with the value 1; a plain function that has been followed has the value 2. */
static void
mention_name(struct ptx_nir_ctx *ctx, const char *name)
{
   if (!_mesa_hash_table_search(ctx->used_names, name))
      _mesa_hash_table_insert(ctx->used_names, name, (void *)1);
}

static void
mention_operand(struct ptx_nir_ctx *ctx, const struct ptx_operand *o)
{
   unsigned i;

   if (o->name)
      mention_name(ctx, o->name);
   if (o->name2)
      mention_name(ctx, o->name2);
   if (o->base)
      mention_operand(ctx, o->base);
   for (i = 0; i < o->nelems; i++)
      mention_operand(ctx, &o->elems[i]);
}

static void mention_function(struct ptx_nir_ctx *ctx, const struct ptx_module *module, const struct ptx_func *func);

static void
mention_stmts(struct ptx_nir_ctx *ctx, const struct ptx_module *module, const struct ptx_stmt *stmts, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      if (stmt->kind == PTX_STMT_SCOPE) {
         mention_stmts(ctx, module, stmt->u.scope.stmts, stmt->u.scope.nstmts);
      } else if (stmt->kind == PTX_STMT_INSN) {
         for (unsigned k = 0; k < stmt->u.insn.noperands; k++) {
            const struct ptx_operand *o = &stmt->u.insn.operands[k];
            const char *name = o->name ? o->name : (o->base ? o->base->name : NULL);
            int callee = name ? ptx_nir_find_func(ctx, name) : -1;

            mention_operand(ctx, o);
            if (callee >= 0 && !module->funcs[callee].is_entry && module->funcs[callee].has_body) {
               struct hash_entry *e = _mesa_hash_table_search(ctx->used_names, module->funcs[callee].name);

               /* a function is followed once: it is marked before its statements are read, so that a recursion ends */
               if (e->data != (void *)2) {
                  e->data = (void *)2;
                  mention_function(ctx, module, &module->funcs[callee]);
               }
            }
         }
      }
   }
}

static void
mention_function(struct ptx_nir_ctx *ctx, const struct ptx_module *module, const struct ptx_func *func)
{
   mention_stmts(ctx, module, func->stmts, func->nstmts);
}

/*
 * Can the names a kernel mentions be known?  An initializer that holds a name (the address of a function or of an object in a table) can carry
 * a function the kernel reaches through that table, and the shared objects of that function are not found by reading the statements of the
 * kernel: where an initializer names anything the set is not determined, and the layout counts every object as it always did (too much is
 * safe, too little is not).
 */
static bool
names_are_determined(const struct ptx_module *module)
{
   for (unsigned i = 0; i < module->ndecls; i++) {
      for (unsigned k = 0; k < module->decls[i].ninit; k++) {
         const struct ptx_operand *o = &module->decls[i].init[k];

         if (o->name || o->name2 || o->base)
            return false;
      }
   }
   return true;
}

/* The names the kernel being built mentions, made once. */
static void
build_used_names(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   ctx->used_names = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->names_open = !names_are_determined(module);
   for (unsigned i = 0; i < module->nfuncs; i++) {
      if (module->funcs[i].is_entry && !strcmp(module->funcs[i].name, ctx->only_entry))
         mention_function(ctx, module, &module->funcs[i]);
   }
}

/*
 * Is this module-scope object left out of the layout?  A shared object (not the dynamic .extern one) that the kernel being built does
 * not mention.  A module built whole keeps every object.
 */
bool
ptx_nir_decl_unused_by_kernel(struct ptx_nir_ctx *ctx, const struct ptx_module *module, const struct ptx_decl *decl)
{
   if (!ctx->only_entry || decl->space != PTX_SPACE_SHARED || decl->linkage == PTX_LINKAGE_EXTERN || decl->unsized)
      return false;
   if (!ctx->used_names)
      build_used_names(ctx, module);
   if (ctx->names_open)
      return false;
   return !_mesa_hash_table_search(ctx->used_names, decl->name);
}
