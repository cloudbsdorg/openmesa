/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/util.c: the NIR builder of libnvptx (CloudBSD fork): error reporting,
 * the types of values, scopes and the symbols of a module.
 */

#include "ptx_nir_private.h"
#include "ptx_nir_insns.h"

/* Report the first error of the build and stop. */
static void
vfail(struct ptx_nir_ctx *ctx, unsigned line, bool internal, const char *fmt, va_list ap)
{
   if (ctx->failed)
      return;

   ctx->failed = true;
   ctx->diag.line = line;
   ctx->diag.col = 1;
   ctx->diag.internal = internal;

   vsnprintf(ctx->diag.msg, sizeof(ctx->diag.msg), fmt, ap);
}

void
ptx_nir_fail(struct ptx_nir_ctx *ctx, unsigned line, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vfail(ctx, line, false, fmt, ap);
   va_end(ap);
}

void
ptx_nir_fail_internal(struct ptx_nir_ctx *ctx, unsigned line, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vfail(ctx, line, true, fmt, ap);
   va_end(ap);
}

/* The type of a PTX type. */
bool
ptx_nir_ty_of_ptx_type(enum ptx_type type, struct ptx_nir_ty *ty)
{
   ty->bits = 0;
   ty->is_float = false;
   ty->is_signed = false;
   ty->type = type;

   switch (type) {
   case PTX_TYPE_B8:
      ty->bits = 8;
      break;
   case PTX_TYPE_B16:
      ty->bits = 16;
      break;
   case PTX_TYPE_B32:
      ty->bits = 32;
      break;
   case PTX_TYPE_B64:
      ty->bits = 64;
      break;
   case PTX_TYPE_U8:
      ty->bits = 8;
      break;
   case PTX_TYPE_U16:
      ty->bits = 16;
      break;
   case PTX_TYPE_U32:
      ty->bits = 32;
      break;
   case PTX_TYPE_U64:
      ty->bits = 64;
      break;
   case PTX_TYPE_S8:
      ty->bits = 8;
      ty->is_signed = true;
      break;
   case PTX_TYPE_S16:
      ty->bits = 16;
      ty->is_signed = true;
      break;
   case PTX_TYPE_S32:
      ty->bits = 32;
      ty->is_signed = true;
      break;
   case PTX_TYPE_S64:
      ty->bits = 64;
      ty->is_signed = true;
      break;
   case PTX_TYPE_F16:
      ty->bits = 16;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_F16X2:
      ty->bits = 32;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_BF16:
      ty->bits = 16;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_BF16X2:
      ty->bits = 32;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_F32:
      ty->bits = 32;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_F64:
      ty->bits = 64;
      ty->is_float = true;
      ty->is_signed = true;
      break;
   case PTX_TYPE_PRED:
      /* A predicate lives in a 32-bit register and holds 0 or 1. */
      ty->bits = 32;
      break;
   default:
      return false;
   }

   return true;
}

/*
 * The type a modifier names ("b32", "u32", "s32", "f32", ...).
 *
 * The parser holds the table of the names of the types, so the builder asks
 * it for the name of every type it knows instead of keeping a table of its
 * own.  A type the builder does not build (a 128-bit type, a half float)
 * is refused by ptx_nir_ty_of_ptx_type.
 */
bool
ptx_nir_ty_of_modifier(const char *mod, struct ptx_nir_ty *ty)
{
   unsigned i;

   for (i = PTX_TYPE_NONE; i <= PTX_TYPE_LAST; i++) {
      if (!strcmp(mod, ptx_type_name(i)))
         return ptx_nir_ty_of_ptx_type(i, ty);
   }

   return false;
}

/* The glsl type of an access of the given type. */
const struct glsl_type *
ptx_nir_glsl_type_of_access(const struct ptx_nir_ty *ty)
{
   switch (ty->bits) {
   case 8:
      return glsl_uint8_t_type();
   case 16:
      /*
       * A .f16 register holds a half; a .bf16 register holds the bits of one
       * (NIR's bf2f and f2bf read and write uint16 bits).
       */
      if (ty->type == PTX_TYPE_F16)
         return glsl_float16_t_type();
      return glsl_uint16_t_type();
   case 32:
      /*
       * A packed half register holds two halves as one 32-bit pattern; the
       * packed multiply unpacks it, so the variable holds the bits.
       */
      if (ty->type == PTX_TYPE_F16X2 || ty->type == PTX_TYPE_BF16X2)
         return glsl_uint_type();
      if (ty->is_float)
         return glsl_float_type();
      return ty->is_signed ? glsl_int_type() : glsl_uint_type();
   case 64:
      if (ty->is_float)
         return glsl_double_type();
      return ty->is_signed ? glsl_int64_t_type() : glsl_uint64_t_type();
   default:
      return NULL;
   }
}

/* The state space a modifier names ("param", "global", "shared", ...). */
bool
ptx_nir_space_of_modifier(const char *mod, enum ptx_nir_space *space)
{
   static const struct {
      const char *name;
      enum ptx_nir_space space;
   } names[] = {
      { "param", PTX_NIR_PARAM },   { "global", PTX_NIR_GLOBAL },
      { "shared", PTX_NIR_SHARED }, { "local", PTX_NIR_LOCAL },
      { "const", PTX_NIR_CONST },
      /* the aliases of the ISA: the memory of the block, the window of the cluster (one block: memsem.c), the parameters of a kernel and of a function */
      { "shared::cta", PTX_NIR_SHARED }, { "shared::cluster", PTX_NIR_SHARED },
      { "param::entry", PTX_NIR_PARAM },
      { "param::func", PTX_NIR_PARAM },
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(names); i++) {
      if (!strcmp(mod, names[i].name)) {
         *space = names[i].space;
         return true;
      }
   }

   return false;
}

/* Does the instruction have the given modifier? */
bool
ptx_nir_has_modifier(const struct ptx_insn *insn, const char *mod)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (!strcmp(insn->modifiers[i], mod))
         return true;
   }

   return false;
}

bool
ptx_nir_refuse_ftz(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   /* The instructions of the ISA that have a .ftz form (the float operations). */
   static const char *const ftz_opcodes[] = {
      "add", "sub", "mul", "mad", "fma", "div", "rcp", "sqrt", "rsqrt", "abs",
      "neg", "min", "max", "setp", "set", "cvt", "ex2", "lg2", "sin", "cos",
      "tanh",
   };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ftz_opcodes); i++) {
      if (!strcmp(insn->opcode, ftz_opcodes[i]))
         return true;
   }

   if (ptx_nir_has_modifier(insn, "ftz")) {
      ptx_nir_fail(ctx, insn->line, "the instruction %s has no .ftz form: it "
                            "does not flush denormals; drop .ftz",
                   insn->opcode);
      return false;
   }

   return true;
}

bool
ptx_nir_check_pair(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const struct ptx_operand *dst = &insn->operands[0];

   if (dst->name2 && !strcmp(dst->name, dst->name2)) {
      ptx_nir_fail(ctx, insn->line, "the pair %s|%s names one register twice: "
                            "the two destinations are two registers",
                   dst->name, dst->name2);
      return false;
   }

   return true;
}

/*
 * Does the module target an architecture that has the feature?  The PTX ISA
 * names the first target of each feature ("requires sm_90 or higher"); the
 * module has it when every .target it names is at least that (the parser
 * refuses a module that names none).
 */
bool
ptx_nir_require_sm(struct ptx_nir_ctx *ctx, unsigned line, unsigned min_sm,
                   const char *what)
{
   const struct ptx_module *m = ctx->module;
   unsigned i;

   /* The parser refuses a module with no .target; if one got here it fails. */
   if (!m->ntargets) {
      ptx_nir_fail(ctx, line, "%s needs a target of sm_%u or higher, and the "
                            "module has none", what, min_sm);
      return false;
   }

   for (i = 0; i < m->ntargets; i++) {
      if (m->targets[i].sm < min_sm) {
         ptx_nir_fail(ctx, line, "%s needs a target of sm_%u or higher, and "
                               "the module targets %s", what, min_sm,
                      m->targets[i].name);
         return false;
      }
   }

   return true;
}

/* The type of an instruction: the modifier that names it. */
bool
ptx_nir_ty_of_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                   struct ptx_nir_ty *ty)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ptx_nir_ty_of_modifier(insn->modifiers[i], ty))
         return true;
   }

   ptx_nir_fail(ctx, insn->line,
                "the instruction %s does not name the type of its operands", insn->opcode);
   return false;
}

/* The data of an entry of a hash table, or NULL when there is none. */
void *
ptx_nir_hash_find(struct hash_table *ht, const char *key)
{
   struct hash_entry *entry = _mesa_hash_table_search(ht, key);

   return entry ? entry->data : NULL;
}

/* The register of the name, or NULL when there is none. */
struct ptx_nir_reg *
ptx_nir_find_reg(struct ptx_nir_ctx *ctx, const char *name)
{
   return ptx_nir_hash_find(ctx->regs, name);
}

/* A new scope inside the parent scope, which is NULL for the module. */
struct ptx_nir_scope *
ptx_nir_scope_create(struct ptx_nir_ctx *ctx, struct ptx_nir_scope *parent)
{
   struct ptx_nir_scope *scope = ralloc(ctx->mem_ctx, struct ptx_nir_scope);

   scope->parent = parent;
   scope->symbols = _mesa_string_hash_table_create(ctx->mem_ctx);
   return scope;
}

/* The object of the name in the scope or the ones around it, or NULL. */
struct ptx_nir_symbol *
ptx_nir_scope_find(const struct ptx_nir_scope *scope, const char *name)
{
   for (; scope; scope = scope->parent) {
      struct ptx_nir_symbol *sym = ptx_nir_hash_find(scope->symbols, name);

      if (sym)
         return sym;
   }

   return NULL;
}

/*
 * Remember where a name is declared: the line of its first declaration.
 * The table is the whole module, so that a name used where it is not in
 * scope can be named with the place it is declared.
 */
void
ptx_nir_remember_decl(struct ptx_nir_ctx *ctx, const char *name, unsigned line)
{
   if (ptx_nir_hash_find(ctx->declared, name))
      return;

   _mesa_hash_table_insert(ctx->declared, name,
                           (void *)(uintptr_t)(line + 1));
}

/* The line of the declaration of a name, or 0 when it has none. */
unsigned
ptx_nir_declared_line(struct ptx_nir_ctx *ctx, const char *name)
{
   void *data = ptx_nir_hash_find(ctx->declared, name);

   return data ? (unsigned)(uintptr_t)data - 1 : 0;
}

/* The offset of a symbol in the space it lives in. */
bool
ptx_nir_symbol_offset(struct ptx_nir_ctx *ctx, const char *name, uint64_t *offset)
{
   struct ptx_nir_symbol *sym;

   if (ctx->aliases) {
      sym = ptx_nir_hash_find(ctx->aliases, name);
      if (sym) {
         *offset = sym->offset;
         return true;
      }
   }

   if (ctx->layout && ctx->layout->params) {
      uint64_t *param = ptx_nir_hash_find(ctx->layout->params, name);

      if (param) {
         *offset = *param;
         return true;
      }
   }

   sym = ptx_nir_scope_find(ctx->scope ? ctx->scope : ctx->symbols, name);
   if (sym) {
      *offset = sym->offset;
      return true;
   }

   return false;
}

/*
 * Is the form of this name switched on although its lowering is not proven on a card?  The environment variable
 * CUDA_NATIVE_PTX_UNVERIFIED holds the names of the forms, separated by commas (CUDA_NATIVE_PTX_UNVERIFIED=warp-sync); a form that is
 * not named is refused with a message that says what is unproven.
 */
bool
ptx_nir_unverified(const char *name)
{
   const char *list = getenv("CUDA_NATIVE_PTX_UNVERIFIED");
   size_t n = strlen(name);

   while (list && *list) {
      const char *end = strchr(list, ',');
      size_t len = end ? (size_t)(end - list) : strlen(list);

      if (len == n && !strncmp(list, name, n))
         return true;
      list += len + (end ? 1 : 0);
   }
   return false;
}
