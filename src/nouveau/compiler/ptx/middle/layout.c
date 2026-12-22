/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/layout.c: the NIR builder of libnvptx (CloudBSD fork): the layout of
 * the state spaces: the size and the offset of every object.
 */

#include "ptx_nir_private.h"
#include "ptx_launch.h"

/*
 * The size and the alignment of an object of the module, in bytes.  The
 * parameters and the objects take their room the same way: an array takes
 * its count times the size of its type, and a scalar takes one.  The what is
 * "object" or "parameter", for the messages.
 */
bool
ptx_nir_decl_geometry(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                      unsigned line, const char *what, uint64_t *size,
                      unsigned *align)
{
   struct ptx_nir_ty ty;
   const char *why = "";

   if (!ptx_nir_ty_of_ptx_type(decl->type, &ty)) {
      ptx_nir_fail(ctx, line, "the type of the %s %s is not supported yet", what,
                   decl->name);
      return false;
   }

   /* CloudBSD fork: one source of sizes, shared with nvptx-compile. */
   if (!ptx_decl_geometry(decl, size, align, &why)) {
      ptx_nir_fail(ctx, line, "the %s %s has no size: %s", what, decl->name, why);
      return false;
   }

   return true;
}

/*
 * The elements of a .local object with values: each is a store at the start
 * of the function, so the count is bounded (a source of a few bytes would
 * otherwise ask for as many stores as the room allows bytes).
 */
#define PTX_NIR_MAX_LOCAL_INIT_ELEMS 4096

/* Take room in a state space: the offset of the room. */
static uint64_t
take_room(struct ptx_nir_arena *arena, uint64_t size, unsigned align)
{
   uint64_t offset = align64(arena->used, align);

   arena->used = offset + size;
   return offset;
}

/*
 * CloudBSD fork: the state space an object lives in.  False when the
 * declaration holds no object here (a register or an .extern declaration)
 * or is refused (ctx->failed): only .const, .global and
 * .local objects take an initializer (the PTX ISA).  The .const ones are
 * constant data (constdata.c), the .global ones are in the module data
 * region, and the .local ones are stored at the start of their function.
 */
static bool
decl_space(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line,
           enum ptx_nir_space *space)
{
   if (decl->has_init && decl->space != PTX_SPACE_CONST &&
       decl->space != PTX_SPACE_GLOBAL && decl->space != PTX_SPACE_LOCAL) {
      ptx_nir_fail(ctx, line, "initializer of %s: only .const, .global and "
                   ".local objects take an initializer", decl->name);
      return false;
   }

   switch (decl->space) {
   case PTX_SPACE_CONST:
      /* A .const object is constant data, zero when it has no values. */
      *space = PTX_NIR_CONST;
      return decl->linkage != PTX_LINKAGE_EXTERN;
   case PTX_SPACE_GLOBAL:
      /* A .global object is in the module data region (ptx_launch.h). */
      *space = PTX_NIR_GLOBAL;
      return decl->linkage != PTX_LINKAGE_EXTERN;
   case PTX_SPACE_SHARED:
      *space = PTX_NIR_SHARED;
      return true;
   case PTX_SPACE_LOCAL:
   case PTX_SPACE_PARAM:
      *space = PTX_NIR_LOCAL;
      return true;
   default:
      /* The other spaces hold no object. */
      return false;
   }
}

/*
 * The image names every .global and .const object once, so two functions may
 * not both declare one of the name.  The names are a set (a scan of all of
 * them for each new one would take the square of their number).
 */
static bool
name_is_new(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line)
{
   /* one limit for the names of both spaces: the image holds one list */
   if (strlen(decl->name) > PTX_MODDATA_NAME_MAX) {
      ptx_nir_fail(ctx, line, "the name of the object %.40s... (%zu bytes) is "
                   "longer than %u bytes: shorten it", decl->name,
                   strlen(decl->name), PTX_MODDATA_NAME_MAX);
      return false;
   }
   if (!ctx->modnames)
      ctx->modnames = _mesa_string_hash_table_create(ctx->mem_ctx);
   if (_mesa_hash_table_search(ctx->modnames, decl->name)) {
      ptx_nir_fail(ctx, line, "the object %s is declared twice (the first at "
                   "line %u): the image has one name space for the .global "
                   "and .const objects of a module, so rename one of them, "
                   "or declare it once at module scope if it is a .global "
                   "object in two functions", decl->name,
                   ptx_nir_declared_line(ctx, decl->name));
      return false;
   }
   _mesa_hash_table_insert(ctx->modnames, ralloc_strdup(ctx->mem_ctx, decl->name),
                           NULL);
   return true;
}

/*
 * CloudBSD fork: a .global object takes its room in the module data region
 * (ptx_launch.h) and is listed for the image of the compiler, with its
 * values when it has any.
 */
static bool
keep_region_object(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                   unsigned line, struct ptx_nir_symbol *sym, uint64_t size,
                   unsigned align)
{
   struct ptx_nir_modvar *var;
   uint8_t *init = NULL;

   if (!name_is_new(ctx, decl, line))
      return false;
   if (ctx->nmodvars >= PTX_MODDATA_MAX_VARS) {
      ptx_nir_fail(ctx, line, "the module holds more than %u .global objects: "
                   "merge small ones into an array", PTX_MODDATA_MAX_VARS);
      return false;
   }
   if (align > PTX_MODDATA_MAX_ALIGN) {
      ptx_nir_fail(ctx, line, "the alignment %u of the object %s is above the "
                   "limit %u: align it less", align, decl->name,
                   PTX_MODDATA_MAX_ALIGN);
      return false;
   }
   /* checked before the room is taken: a size near 2^64 must not wrap */
   if (size > PTX_MODDATA_MAX_BYTES ||
       align64(ctx->region.used, align) + size > PTX_MODDATA_MAX_BYTES) {
      ptx_nir_fail(ctx, line, "the .global object %s of %llu bytes does not "
                   "fit in the region: %llu bytes are taken before it, %u "
                   "at most; make it smaller, or put read-only data of up "
                   "to %u bytes in .const", decl->name,
                   (unsigned long long)size,
                   (unsigned long long)ctx->region.used,
                   PTX_MODDATA_MAX_BYTES, PTX_CBUF_CONST_MAX_BYTES);
      return false;
   }
   sym->offset = take_room(&ctx->region, size, align);
   sym->in_region = true;
   ctx->region_align = MAX2(ctx->region_align, align);

   /* an object of no bytes has no values to carry; the values of the module
    * are a table, and are the image's bytes */
   if (decl->has_init && size != 0) {
      if (size > PTX_MODDATA_MAX_INIT_BYTES ||
          ctx->init_bytes + size > PTX_MODDATA_MAX_INIT_BYTES) {
         ptx_nir_fail(ctx, line, "the values of the .global object %s are "
                      "%llu bytes and %llu are taken: the values of a module "
                      "may take %u bytes in all; leave the object without "
                      "values and write it from the host", decl->name,
                      (unsigned long long)size,
                      (unsigned long long)ctx->init_bytes,
                      PTX_MODDATA_MAX_INIT_BYTES);
         return false;
      }
      ctx->init_bytes += size;
      init = rzalloc_array(ctx->mem_ctx, uint8_t, size);
      if (!ptx_nir_encode_init(ctx, decl, line, init, size))
         return false;
   }

   ctx->modvars = reralloc(ctx->mem_ctx, ctx->modvars, struct ptx_nir_modvar,
                           ctx->nmodvars + 1);
   var = &ctx->modvars[ctx->nmodvars++];
   var->name = ralloc_strdup(ctx->mem_ctx, decl->name);
   var->offset = sym->offset;
   var->size = size;
   var->align = align;
   var->init = init;
   return true;
}

/*
 * CloudBSD fork: a .const object is listed with its offset in the constant
 * data, by a name that is the name of no other object of the module.
 */
static bool
keep_const_object(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                  unsigned line, const struct ptx_nir_symbol *sym,
                  uint64_t size)
{
   struct ptx_nir_modvar *var;

   /* The objects are at most the bytes of one constant buffer, and each has
    * a byte at least (an array of no elements is refused), so they are never
    * more than the image's limit of objects. */
   _Static_assert(PTX_CBUF_CONST_MAX_BYTES <= PTX_MODDATA_MAX_VARS,
                  "the .const objects fit the limit of the image's list");
   if (!name_is_new(ctx, decl, line))
      return false;

   ctx->constvars = reralloc(ctx->mem_ctx, ctx->constvars,
                             struct ptx_nir_modvar, ctx->nconstvars + 1);
   var = &ctx->constvars[ctx->nconstvars++];
   var->name = ralloc_strdup(ctx->mem_ctx, decl->name);
   var->offset = sym->offset;
   var->size = size;
   var->align = 1;
   var->init = NULL;
   return true;
}

/*
 * CloudBSD fork: the values of the initializer of an object: the bytes of
 * its room in the constant data (a .const object), or (for a .local object)
 * a check now, so
 * that a refusal has the line of the declaration.
 */
static bool
keep_initializer(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                 unsigned line, struct ptx_nir_symbol *sym, uint64_t size,
                 enum ptx_nir_space space)
{
   if (space == PTX_NIR_CONST) {
      /* the bytes of the room are zero (ptx_nir_const_reserve) */
      return ptx_nir_const_reserve(ctx, line, ctx->arenas[space].used) &&
             (!decl->has_init ||
              ptx_nir_encode_init(ctx, decl, line,
                                  ctx->const_data + sym->offset, size));
   }

   if (decl->has_init && decl->space == PTX_SPACE_LOCAL) {
      /*
       * The room limit is checked before the bytes are allocated: an object
       * that cannot fit costs nothing.  The bytes are encoded once, here, and
       * the stores of the function read them from the symbol (constdata.c).
       */
      if ((decl->count ? decl->count : 1) > PTX_NIR_MAX_LOCAL_INIT_ELEMS) {
         ptx_nir_fail(ctx, line, "the initializer of the object %s has %llu "
                      "elements: the builder stores each of them at the start "
                      "of the function and takes %u at most; declare the "
                      "object without values and fill it with a loop",
                      decl->name,
                      (unsigned long long)(decl->count ? decl->count : 1),
                      PTX_NIR_MAX_LOCAL_INIT_ELEMS);
         return false;
      }
      if (ctx->arenas[space].used > PTX_NIR_MAX_SPACE_BYTES) {
         ptx_nir_fail(ctx, line, "the initializer of the object %s does not "
                      "fit: the local space would take %llu bytes and the "
                      "limit is %llu bytes", decl->name,
                      (unsigned long long)ctx->arenas[space].used,
                      (unsigned long long)PTX_NIR_MAX_SPACE_BYTES);
         return false;
      }
      sym->init = rzalloc_array(ctx->mem_ctx, uint8_t, size ? size : 1);
      return ptx_nir_encode_init(ctx, decl, line, sym->init, size);
   }

   return true;
}

/*
 * The declaration of an object: it takes room in its space and is known by
 * its name in the scope it is given, the one of the module or the one of the
 * block of a function that declares it.
 *
 * CloudBSD fork: a .param object of a call lives in local memory (the
 * caller and the callee both see it there).  An "extern .shared" array has
 * no size: it is put at the end of the static shared memory when the layout
 * is done (layout_dynamic_shared, in callgraph.c).
 */
bool
ptx_nir_layout_decl(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line,
                    struct ptx_nir_scope *scope)
{
   enum ptx_nir_space space;
   struct ptx_nir_symbol *sym;
   uint64_t size = 0;
   unsigned align = 1;
   bool dynamic = false;

   if (!decl_space(ctx, decl, line, &space))
      return !ctx->failed;

   if (decl->unsized && decl->space == PTX_SPACE_SHARED) {
      struct ptx_nir_ty ty;

      if (decl->linkage != PTX_LINKAGE_EXTERN) {
         ptx_nir_fail(ctx, line, "the object %s has no size: an array without a size "
                         "is the dynamic shared memory, which is declared "
                         ".extern .shared", decl->name);
         return false;
      }
      if (!ptx_nir_ty_of_ptx_type(decl->type, &ty)) {
         ptx_nir_fail(ctx, line, "the type of the object %s is not supported yet",
                      decl->name);
         return false;
      }
      dynamic = true;

      /*
       * CloudBSD fork: the alignment that was written must be a power of
       * two, as it is for the objects that have a size (ptx_decl_geometry):
       * the natural alignment of the type must not hide a bad one.  The
       * dynamic shared memory is aligned up to it at the end of the layout.
       */
      if (decl->align & (decl->align - 1)) {
         ptx_nir_fail(ctx, line, "the alignment %u of the object %s is not a power "
                         "of two", decl->align, decl->name);
         return false;
      }
      align = MAX2(decl->align, (ty.bits + 7) / 8);
   } else if (!ptx_nir_decl_geometry(ctx, decl, line, "object", &size, &align)) {
      return false;
   }

   if (ptx_nir_hash_find(scope->symbols, decl->name)) {
      ptx_nir_fail(ctx, line, "the object %s is declared twice", decl->name);
      return false;
   }

   sym = rzalloc(ctx->mem_ctx, struct ptx_nir_symbol);
   sym->size = size;
   sym->is_param = decl->space == PTX_SPACE_PARAM;
   sym->space = space;
   if (dynamic) {
      ctx->dyn = reralloc(ctx->mem_ctx, ctx->dyn, struct ptx_nir_symbol *,
                          ctx->ndyn + 1);
      ctx->dyn[ctx->ndyn++] = sym;
      ctx->dyn_align = MAX2(ctx->dyn_align, align);
   } else if (decl->space == PTX_SPACE_GLOBAL) {
      if (!keep_region_object(ctx, decl, line, sym, size, align))
         return false;
   } else {
      sym->offset = take_room(&ctx->arenas[space], size, align);
   }
   if (!sym->in_region && !keep_initializer(ctx, decl, line, sym, size, space))
      return false;
   /* a .const object of a function is the function's own: only those of the
    * module are listed (and are the same in every kernel) */
   if (space == PTX_NIR_CONST && !dynamic && scope == ctx->symbols &&
       !keep_const_object(ctx, decl, line, sym, size))
      return false;

   _mesa_hash_table_insert(scope->symbols, decl->name, sym);
   ptx_nir_remember_decl(ctx, decl->name, line);

   return true;
}

/* The declarations of a body of a function. */
bool
ptx_nir_layout_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
                    unsigned nstmts, struct ptx_nir_scope *scope)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      switch (stmt->kind) {
      case PTX_STMT_DECL:
         if (!ptx_nir_layout_decl(ctx, &stmt->u.decl, stmt->line, scope))
            return false;
         break;

      case PTX_STMT_SCOPE: {
         struct ptx_nir_scope *inner = ptx_nir_scope_create(ctx, scope);

         _mesa_hash_table_insert(ctx->scope_of, stmt, inner);
         if (!ptx_nir_layout_body(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts,
                                  inner))
            return false;
         break;
      }

      default:
         break;
      }
   }

   return true;
}

/*
 * The parameters and the return values of a plain function, built on its own
 * (the module is built whole): objects of local memory.  A call gives the
 * function the objects of its caller instead (ptx_nir_lower_call).
 */
static bool
layout_formals(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   unsigned i;

   /* A kernel build inlines the function: it has no room of its own. */
   if (ctx->only_entry)
      return true;

   layout->formals = _mesa_string_hash_table_create(ctx->mem_ctx);
   for (i = 0; i < func->nret_params + func->nparams; i++) {
      const struct ptx_decl *decl = i < func->nret_params
                                       ? &func->ret_params[i]
                                       : &func->params[i - func->nret_params];
      struct ptx_nir_symbol *sym;
      uint64_t size;
      unsigned align;

      if (!ptx_nir_decl_geometry(ctx, decl, decl->line, "parameter", &size, &align))
         return false;

      sym = rzalloc(ctx->mem_ctx, struct ptx_nir_symbol);
      sym->size = size;
      sym->is_param = true;
      sym->space = PTX_NIR_LOCAL;
      sym->offset = take_room(&ctx->arenas[PTX_NIR_LOCAL], size, align);
      _mesa_hash_table_insert(layout->formals, decl->name, sym);
   }

   return true;
}

/*
 * The parameters of a kernel take room in the parameter space, at the offsets
 * of ptx_param_layout (the one layout of the compiler).  The parameters of a
 * plain function take none: a call hands them over in memory of the caller.
 */
bool
ptx_nir_layout_params(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   struct ptx_param_slot *slots;
   char err[128];
   uint64_t total;
   unsigned i;

   if (!func->is_entry)
      return layout_formals(ctx, layout);

   for (i = 0; i < func->nparams; i++) {
      struct ptx_nir_ty ty;

      if (!ptx_nir_ty_of_ptx_type(func->params[i].type, &ty)) {
         ptx_nir_fail(ctx, func->params[i].line,
                      "the type of the parameter %s is not supported yet",
                      func->params[i].name);
         return false;
      }
   }

   slots = ralloc_array(ctx->mem_ctx, struct ptx_param_slot,
                        func->nparams ? func->nparams : 1);
   if (!ptx_param_layout(func->params, func->nparams, slots, &total, err,
                         sizeof(err))) {
      ptx_nir_fail(ctx, func->line, "%s", err);
      return false;
   }

   for (i = 0; i < func->nparams; i++) {
      uint64_t *offset = ralloc(ctx->mem_ctx, uint64_t);

      *offset = take_room(&ctx->arenas[PTX_NIR_PARAM], slots[i].size,
                          slots[i].align) ;

      /*
       * CloudBSD fork: the offset of the parameter must be the one the
       * layout of the compiler gives, because that is the offset the launch
       * puts the parameter at (ptx_launch.h).  A check that vanishes in a
       * release build would let the kernel read the wrong parameter, so it
       * is a diagnostic of the builder.
       */
      if (*offset != slots[i].offset) {
         ptx_nir_fail(ctx, func->params[i].line, "the parameter %s is at the offset "
               "%llu and the layout says %llu", func->params[i].name,
               (unsigned long long)*offset,
               (unsigned long long)slots[i].offset);
         return false;
      }

      _mesa_hash_table_insert(layout->params, func->params[i].name, offset);
      ptx_nir_remember_decl(ctx, func->params[i].name, func->params[i].line);
   }

   return true;
}

/* The names of the spaces, for the messages. */
const char *const ptx_nir_space_names[PTX_NIR_NSPACES] = {
   [PTX_NIR_PARAM] = "param",
   [PTX_NIR_GLOBAL] = "global",
   [PTX_NIR_SHARED] = "shared",
   [PTX_NIR_LOCAL] = "local",
   [PTX_NIR_CONST] = "const",
};

/*
 * A space whose array NIR sizes in 32 bits must fit in them.  The owner is
 * the function whose objects took the room, or NULL for the module scope.
 */
bool
ptx_nir_check_room(struct ptx_nir_ctx *ctx, const struct ptx_func *owner,
                   unsigned line)
{
   unsigned s;

   for (s = 0; s < PTX_NIR_NSPACES; s++) {
      uint64_t limit = s == PTX_NIR_CONST ? PTX_CBUF_CONST_MAX_BYTES
                                          : PTX_NIR_MAX_SPACE_BYTES;

      if (s == PTX_NIR_GLOBAL || ctx->arenas[s].used <= limit)
         continue;

      ptx_nir_fail(ctx, line, "the %s space of %llu bytes is too large for %s %s: "
                      "the limit is %llu bytes", ptx_nir_space_names[s],
                   (unsigned long long)ctx->arenas[s].used,
                   !owner ? "the" : owner->is_entry ? "the kernel" : "the function",
                   owner ? owner->name : "module",
                   (unsigned long long)limit);
      return false;
   }

   return true;
}
