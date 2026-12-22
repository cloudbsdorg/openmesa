/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/link.c: the NIR builder of libnvptx (CloudBSD fork): the linking of
 * a module against our libdevice.
 *
 * A module calls the libdevice as `.extern .func` and the builder has no
 * body for it.  Our libdevice is the source tree lib/cuda-native/libdevice of
 * nvidia-gb10-freebsd, compiled by the SDK's clang into
 * nvvm/libdevice/libdevice.10.bc for clang's -mlink-builtin-bitcode; for this
 * builder the same source is compiled to a PTX module and passed beside the
 * kernel (nvptx-compile --libdevice).  The functions the kernel's calls
 * reach are copied into the module, so the callgraph inlines them as it
 * inlines a function of the module.
 *
 * What the copy carries: the function's body, its parameters (in the
 * function), and the declarations the body names (the .const tables of the
 * libdevice among them).  A declaration with an initializer is constant data
 * of the module (constdata.c), so a function that reads one of the tables is
 * linked and compiled with its values.
 */

#include "ptx_nir_private.h"

/* The function of a module that a name names, or NULL. */
static const struct ptx_func *
find_func(const struct ptx_module *m, const char *name)
{
   const struct ptx_func *found = NULL;
   unsigned i;

   /* A definition wins over a prototype of the name, wherever it is. */
   for (i = 0; i < m->nfuncs; i++) {
      if (strcmp(m->funcs[i].name, name))
         continue;
      if (m->funcs[i].has_body)
         return &m->funcs[i];
      if (!found)
         found = &m->funcs[i];
   }

   return found;
}

/* The declaration of a module that a name names, or NULL. */
static const struct ptx_decl *
find_decl(const struct ptx_module *m, const char *name)
{
   unsigned i;

   for (i = 0; i < m->ndecls; i++) {
      if (!strcmp(m->decls[i].name, name))
         return &m->decls[i];
   }

   return NULL;
}

/* The callee of a call instruction, or NULL when it does not name one. */
static const char *
call_callee(const struct ptx_insn *insn)
{
   unsigned i;

   for (i = 0; i < insn->noperands; i++) {
      if (insn->operands[i].kind == PTX_OPERAND_SYMBOL)
         return insn->operands[i].name;
   }

   return NULL;
}

/* The module being linked, and the libdevice it is linked against. */
struct ptx_nir_link {
   void *mem_ctx;
   struct ptx_module *m;
   const struct ptx_module *lib;
   struct ptx_diag *diag;
   unsigned depth; /* how deep the calls of the copied functions are nested */
};

/* The alignment of a parameter: the one written, or the size of its type. */
static unsigned
effective_align(const struct ptx_decl *d)
{
   unsigned natural = (ptx_type_bits(d->type) + 7) / 8;

   return d->align > natural ? d->align : natural;
}

/* Do two lists of parameters have the same count, widths and array sizes? */
static bool
same_params(const struct ptx_decl *a, unsigned na, const struct ptx_decl *b,
            unsigned nb, unsigned *at)
{
   unsigned i;

   *at = 0;
   if (na != nb)
      return false;
   for (i = 0; i < na; i++) {
      if (ptx_type_bits(a[i].type) != ptx_type_bits(b[i].type) ||
          a[i].count != b[i].count || a[i].vec != b[i].vec ||
          effective_align(&a[i]) != effective_align(&b[i])) {
         *at = i + 1;
         return false;
      }
   }
   return true;
}

/*
 * The prototype of a module that a libdevice function replaces must be the
 * function's own signature: the returns and the parameters, in count, widths
 * and array sizes.  A call built against a prototype with another shape would
 * pass its arguments in the wrong room of the caller's memory.
 */
static bool
signature_matches(struct ptx_nir_link *l, const struct ptx_func *proto,
                  const struct ptx_func *def)
{
   unsigned at;

   if (!same_params(proto->ret_params, proto->nret_params, def->ret_params,
                    def->nret_params, &at)) {
      snprintf(l->diag->msg, sizeof(l->diag->msg),
               "the prototype of %s in the module returns %u value%s and the "
               "libdevice's definition %u%s: declare it as the libdevice "
               "does", proto->name, proto->nret_params,
               proto->nret_params == 1 ? "" : "s", def->nret_params,
               at ? ", with another width or size" : "");
      return false;
   }
   if (!same_params(proto->params, proto->nparams, def->params, def->nparams,
                    &at)) {
      snprintf(l->diag->msg, sizeof(l->diag->msg),
               "the prototype of %s in the module takes %u parameter%s and "
               "the libdevice's definition %u%s: declare it as the "
               "libdevice does", proto->name, proto->nparams,
               proto->nparams == 1 ? "" : "s", def->nparams,
               at ? ", with another width or size at the parameter " : "");
      if (at) {
         size_t n = strlen(l->diag->msg);

         snprintf(l->diag->msg + n, sizeof(l->diag->msg) - n, "%u", at);
      }
      return false;
   }
   return true;
}

/* Are two initializers the same values? */
static bool
same_init(const struct ptx_decl *a, const struct ptx_decl *b)
{
   unsigned i;

   if (a->has_init != b->has_init || a->ninit != b->ninit)
      return false;
   for (i = 0; i < a->ninit; i++) {
      const struct ptx_operand *x = &a->init[i], *y = &b->init[i];

      if (x->kind != y->kind || x->imm_bits != y->imm_bits ||
          x->fbits != y->fbits || x->fwidth != y->fwidth ||
          (x->name && y->name ? strcmp(x->name, y->name) : x->name != y->name))
         return false;
   }
   return true;
}

/*
 * One more element in an array: the old elements and the new one in a fresh
 * array of the caller's context.  NULL when the allocation fails.
 */
static void *
append_one(void *mem_ctx, const void *array, unsigned n, const void *elem,
           size_t size)
{
   char *grown = ralloc_size(mem_ctx, (n + 1) * size);

   if (!grown)
      return NULL;
   memcpy(grown, array, n * size);
   memcpy(grown + n * size, elem, size);
   return grown;
}

/* Add a function of the libdevice to the module. */
static bool
add_func(struct ptx_nir_link *l, const struct ptx_func *f)
{
   struct ptx_func *funcs = append_one(l->mem_ctx, l->m->funcs, l->m->nfuncs,
                                       f, sizeof(*f));

   if (!funcs) {
      snprintf(l->diag->msg, sizeof(l->diag->msg),
               "out of memory while copying %s from the libdevice", f->name);
      return false;
   }
   l->m->funcs = funcs;
   l->m->nfuncs++;
   return true;
}

/* Add a declaration of the libdevice to the module. */
static bool
add_decl(struct ptx_nir_link *l, const struct ptx_decl *d)
{
   struct ptx_decl *decls = append_one(l->mem_ctx, l->m->decls, l->m->ndecls,
                                       d, sizeof(*d));

   if (!decls) {
      snprintf(l->diag->msg, sizeof(l->diag->msg),
               "out of memory while copying %s from the libdevice", d->name);
      return false;
   }
   l->m->decls = decls;
   l->m->ndecls++;
   return true;
}

static bool
link_decls_stmts(struct ptx_nir_link *l, const struct ptx_stmt *stmts,
                 unsigned nstmts);

/* One call, as the walker hands it to a callback. */
typedef bool (*ptx_nir_call_fn)(void *ctx, const char *callee);

/* Walk the calls of the statements, scopes and all, depth first. */
static bool
walk_calls(void *ctx, ptx_nir_call_fn fn, const struct ptx_stmt *stmts,
           unsigned nstmts)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];
      const char *callee;

      if (stmt->kind == PTX_STMT_SCOPE) {
         if (!walk_calls(ctx, fn, stmt->u.scope.stmts, stmt->u.scope.nstmts))
            return false;
         continue;
      }
      if (stmt->kind != PTX_STMT_INSN || strcmp(stmt->u.insn.opcode, "call"))
         continue;

      callee = call_callee(&stmt->u.insn);
      if (callee && !fn(ctx, callee))
         return false;
   }

   return true;
}

/* Copy the function a call names, replacing the module's prototype of it. */
static bool
link_one_call(void *ctx, const char *callee)
{
   struct ptx_nir_link *l = ctx;
   const struct ptx_func *f, *libf;
   bool ok;

   /*
    * A prototype of the module (the .extern .func of the call) is replaced
    * by the libdevice's definition; a name the module does not know at all
    * is added.
    */
   f = find_func(l->m, callee);
   if (f && f->has_body)
      return true;

   libf = find_func(l->lib, callee);
   if (!libf || !libf->has_body)
      return true;

   if (f) {
      unsigned idx = (unsigned)(f - l->m->funcs);

      if (!signature_matches(l, f, libf))
         return false;
      l->m->funcs[idx] = *libf;
   } else if (!add_func(l, libf)) {
      return false;
   }

   if (!link_decls_stmts(l, libf->stmts, libf->nstmts))
      return false;

   /*
    * The calls of the copied function are walked in turn: a chain of them in
    * a libdevice file is as deep as the file makes it, so the walk is bounded
    * as the inlining of the calls is (PTX_NIR_MAX_CALL_DEPTH).
    */
   if (l->depth >= PTX_NIR_MAX_CALL_DEPTH) {
      snprintf(l->diag->msg, sizeof(l->diag->msg),
               "the calls of %s in the libdevice are nested deeper than %u "
               "functions: flatten the chain", callee, PTX_NIR_MAX_CALL_DEPTH);
      return false;
   }
   l->depth++;
   ok = walk_calls(l, link_one_call, libf->stmts, libf->nstmts);
   l->depth--;
   return ok;
}

/* The name a symbol or the base of an address names, or NULL. */
static const char *
operand_symbol(const struct ptx_operand *op)
{
   unsigned i;

   if (op->kind == PTX_OPERAND_SYMBOL)
      return op->name;
   if (op->kind == PTX_OPERAND_ADDRESS && op->base)
      return operand_symbol(op->base);
   if (op->kind == PTX_OPERAND_VECTOR || op->kind == PTX_OPERAND_LIST) {
      for (i = 0; i < op->nelems; i++) {
         const char *name = operand_symbol(&op->elems[i]);

         if (name)
            return name;
      }
   }

   return NULL;
}

static bool
link_decls_stmts(struct ptx_nir_link *l, const struct ptx_stmt *stmts,
                 unsigned nstmts)
{
   unsigned i, j;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      if (stmt->kind == PTX_STMT_SCOPE) {
         if (!link_decls_stmts(l, stmt->u.scope.stmts, stmt->u.scope.nstmts))
            return false;
         continue;
      }
      if (stmt->kind != PTX_STMT_INSN)
         continue;

      for (j = 0; j < stmt->u.insn.noperands; j++) {
         const char *name = operand_symbol(&stmt->u.insn.operands[j]);
         const struct ptx_decl *have, *d;

         if (!name)
            continue;
         have = find_decl(l->m, name);
         d = find_decl(l->lib, name);
         if (have && d &&
             (have->space != d->space || have->type != d->type ||
              have->align != d->align || have->count != d->count ||
              have->vec != d->vec ||
              !same_init(have, d))) {
            snprintf(l->diag->msg, sizeof(l->diag->msg),
                     "the symbol %s is declared differently in the module "
                     "and in the libdevice", name);
            return false;
         }
         if (!have && d && !add_decl(l, d))
            return false;
      }
   }

   return true;
}

/*
 * Link a module against the libdevice: copy the functions its calls reach,
 * and the declarations those functions name.  A call that neither the module
 * nor the libdevice defines is left alone, so the builder refuses it with
 * the name of the function.
 */
bool
ptx_nir_link_module(void *mem_ctx, struct ptx_module *m,
                    const struct ptx_module *lib, struct ptx_diag *diag)
{
   struct ptx_nir_link l;
   unsigned i, n;

   memset(diag, 0, sizeof(*diag));
   l.mem_ctx = mem_ctx;
   l.m = m;
   l.lib = lib;
   l.diag = diag;
   l.depth = 0;

   n = m->nfuncs;
   for (i = 0; i < n; i++) {
      if (!walk_calls(&l, link_one_call, m->funcs[i].stmts,
                      m->funcs[i].nstmts))
         return false;
   }

   return true;
}

/* The names collected so far, and the modules to look them up in. */
struct unresolved {
   void *mem_ctx;
   const struct ptx_module *m;
   const struct ptx_module *lib;
   const char **names;
   unsigned n;
   struct hash_table *seen; /* the names walked, and the unresolved ones */
   unsigned depth;          /* how deep the walk is in the libdevice's calls */
};

/*
 * Collect the call when neither the module nor the libdevice defines it, and
 * walk into the libdevice function it names so that the calls of the copied
 * functions are checked too.  Every name is walked once.
 */
static bool
unresolved_one_call(void *ctx, const char *callee)
{
   struct unresolved *u = ctx;
   const struct ptx_func *f;
   const char **grown;

   if (_mesa_hash_table_search(u->seen, callee))
      return true;

   /* A prototype alone is not a body: the libdevice has to define it. */
   f = find_func(u->m, callee);
   if (f && f->has_body)
      return true;
   f = find_func(u->lib, callee);
   if (f && f->has_body) {
      bool ok;

      /*
       * Past the depth the link allows the walk stops: the build refuses the
       * chain with a diagnostic, and the report need not follow it.  The
       * function is not marked as seen then, so a shorter path to it still
       * walks its calls.
       */
      if (u->depth >= PTX_NIR_MAX_CALL_DEPTH)
         return true;
      _mesa_hash_table_insert(u->seen, callee, (void *)f);
      u->depth++;
      ok = walk_calls(u, unresolved_one_call, f->stmts, f->nstmts);
      u->depth--;
      return ok;
   }

   _mesa_hash_table_insert(u->seen, callee, NULL);
   grown = ralloc_array(u->mem_ctx, const char *, u->n + 1);
   if (!grown)
      return false;
   memcpy(grown, u->names, u->n * sizeof(*u->names));
   grown[u->n++] = callee;
   u->names = grown;
   return true;
}

/*
 * The calls of a module that neither it nor the libdevice defines, in the
 * order they are read: the dry run prints them, so a call that cannot be
 * linked is named before the build refuses it.
 */
const char **
ptx_nir_unresolved_calls(void *mem_ctx, const struct ptx_module *m,
                         const struct ptx_module *lib, unsigned *count)
{
   struct unresolved u = { mem_ctx, m, lib, NULL, 0, NULL, 0 };
   unsigned i;

   u.seen = _mesa_string_hash_table_create(mem_ctx);
   u.names = ralloc_array(mem_ctx, const char *, 1);
   for (i = 0; i < m->nfuncs; i++) {
      if (!walk_calls(&u, unresolved_one_call, m->funcs[i].stmts,
                      m->funcs[i].nstmts))
         break;
   }

   *count = u.n;
   return u.names;
}
