/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_nir.c: the NIR builder of libnvptx, the PTX front end of native CUDA
 * (CloudBSD fork).
 *
 * The builder turns the syntax tree of a PTX module into NIR: every function
 * of the module becomes a NIR function and the entry functions of the module
 * become the entry points of a compute shader.
 *
 * The model
 * --------
 *
 * PTX has one flat address space: an address is a 64-bit integer and the
 * arithmetic on the addresses is integer arithmetic.  NIR has no flat
 * address space: a pointer names a memory space and the arithmetic on the
 * addresses is the arithmetic on the indices of an array.
 *
 * The builder therefore gives every state space of the module one NIR
 * variable: a byte-addressed array.  An address is a byte offset into the
 * variable of its space, so the arithmetic of PTX stays the arithmetic of
 * NIR: the offsets are 64-bit integers and they are added, subtracted and
 * multiplied as they are.
 *
 *   .param   the parameters of every function of the module
 *   .global  the memory the kernel works on
 *   .shared  the memory the invocations of a work group share
 *   .local   the memory of one invocation
 *
 * The parameter space holds the arguments of the kernels and the parameters
 * of the functions of the module.  It is a variable of its own because PTX
 * writes to it: a function that calls another one writes the arguments of
 * the call into the parameter space and the callee reads them there.
 *
 * The registers of a function are NIR variables of the mode
 * nir_var_function_temp.  They hold the value of the register until the
 * next instruction writes to it.  They are not SSA values yet: the pass
 * that turns the variables of a function into SSA values
 * (nir_lower_vars_to_ssa) needs a structured function, and the builder
 * does not build one yet.
 *
 * What the builder does not do: it does not call a function, it does not
 * synchronize the invocations of a work group and it does not touch the
 * vector types.  Each of them is refused with a message that names it.
 */

#include "ptx_nir.h"

#include "nir_builder.h"
#include "util/hash_table.h"
#include "util/u_math.h"
#include "util/u_string.h"

#include <limits.h>
#include <stdarg.h>
#include <string.h>

/* The state spaces of the module, one arena each. */
enum ptx_nir_space {
   PTX_NIR_PARAM,
   PTX_NIR_GLOBAL,
   PTX_NIR_SHARED,
   PTX_NIR_LOCAL,
   PTX_NIR_NSPACES,
};

/*
 * The largest space the builder lays out.  The size of a space is the
 * length of the array of the variable that holds it, and NIR keeps that
 * length in a signed int: a space of more than INT_MAX bytes cannot be
 * described, and the compiler must refuse it rather than build a variable
 * of a negative length.
 */
#define PTX_NIR_MAX_SPACE_BYTES INT_MAX

/* One state space: the variable that holds it and its layout. */
struct ptx_nir_arena {
   nir_variable_mode mode;
   nir_variable *var;
   uint64_t used; /* the bytes that are taken */
};

/* The type of a value: its width and what it holds. */
struct ptx_nir_ty {
   unsigned bits;
   bool is_float;
   bool is_signed;
   enum ptx_type type; /* the type the name of the type gave */
};

/* One register of the function being built. */
struct ptx_nir_reg {
   nir_variable *var;
   struct ptx_nir_ty ty;
   enum ptx_type type; /* the type the declaration named */
};

/* One object of the module: a shared or a local array. */
struct ptx_nir_symbol {
   uint64_t offset;
   uint64_t size;  /* the bytes the object takes */
   bool is_param;  /* a .param object of a call: it lives in local memory */
};

/*
 * A scope of objects: the objects a module or a block of a function
 * declares.  A name is found in the scope that declares it or in the ones
 * around it, so two blocks side by side may declare the same name.
 */
struct ptx_nir_scope {
   struct ptx_nir_scope *parent;
   struct hash_table *symbols; /* the name of an object to where it lives */
};

/*
 * The parameters and the objects of one function of the module.  They are
 * private to the function: another function may use the same names, and its
 * parameters start at offset zero of the parameter space.
 */
struct ptx_nir_layout {
   const struct ptx_func *func;
   struct hash_table *params;  /* the name of a parameter to its offset */
   struct ptx_nir_scope *scope; /* the objects of the body of the function */

   /*
    * CloudBSD fork: the parameters and the return values of a plain
    * function, as objects of local memory (the name to its symbol).  A call
    * replaces them with the objects of the caller.
    */
   struct hash_table *formals;
};

/* The state of the build. */
struct ptx_nir_ctx {
   void *mem_ctx;
   nir_shader *shader;

   /* The kernel to build alone, or NULL to build every function. */
   const char *only_entry;
   struct ptx_diag diag;
   bool failed;

   /* The arenas, one per state space. */
   struct ptx_nir_arena arenas[PTX_NIR_NSPACES];

   /* The objects of the module scope. */
   struct ptx_nir_scope *symbols;

   /* The scope of every block of a function: the statement to its scope. */
   struct hash_table *scope_of;

   /*
    * CloudBSD fork: the line of the declaration of every name of the
    * module: the name to the line of its first declaration.  A name that is
    * used where it is not in scope is declared somewhere else, and this
    * table says where, so that the diagnostic can name it.
    */
   struct hash_table *declared;

   /*
    * CloudBSD fork: the index of every function of the module: the name to
    * its index.  The walk of the calls looks the callees up in it.
    */
   struct hash_table *funcs_by_name;

   /* The scope of the statement being built. */
   const struct ptx_nir_scope *scope;

   /* The layouts of the functions of the module. */
   struct ptx_nir_layout *layouts;
   unsigned nlayouts;

   /* The function being built. */
   const struct ptx_nir_layout *layout;
   nir_function_impl *impl;
   nir_builder b;

   /* The registers of the function: the name of a register to its variable. */
   struct hash_table *regs;

   /* The labels of the function: the name of a label to its block. */
   struct hash_table *labels;

   /* The block the builder writes into, or NULL after a jump. */
   nir_block *block;

   /*
    * CloudBSD fork: calls are inlined.  The kernel that is built, the module
    * it is in, what the parameter names of the function being built stand
    * for (a hash table of ptx_nir_symbol), where a ret of an inlined
    * function goes, and how deep the inlining is.
    */
   const struct ptx_module *module;
   const struct ptx_func *root;
   struct hash_table *aliases;
   nir_block *ret_block;
   unsigned call_depth;

   /*
    * CloudBSD fork: the "extern .shared" arrays, whose size is set at launch.
    * They all start at the end of the static shared memory, padded to the
    * largest alignment of them (ptx_launch.h).
    */
   struct ptx_nir_symbol **dyn;
   unsigned ndyn;
   unsigned dyn_align;
   struct ptx_nir_out *out;
};

/*
 * The operands of a call: the return values, the function and the arguments
 * ("call.uni (retval0), f, (param0, param1);").
 */
struct ptx_nir_call {
   const struct ptx_operand *rets; /* a list, or NULL */
   const struct ptx_operand *args; /* a list, or NULL */
   const char *callee;
};

/* Defined further down: the lowerings call one another. */
static bool lower_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);
static bool decl_geometry(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
                          unsigned line, const char *what, uint64_t *size,
                          unsigned *align);
static int find_func(struct ptx_nir_ctx *ctx, const char *name);
static bool parse_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                       struct ptx_nir_call *call);

/* The options of the shader.  The shader keeps the pointer to them. */
static const struct nir_shader_compiler_options ptx_nir_options = { 0 };

/* Report the first error of the build and stop. */
static void
fail(struct ptx_nir_ctx *ctx, unsigned line, const char *fmt, ...)
{
   va_list ap;

   if (ctx->failed)
      return;

   ctx->failed = true;
   ctx->diag.line = line;
   ctx->diag.col = 1;

   va_start(ap, fmt);
   vsnprintf(ctx->diag.msg, sizeof(ctx->diag.msg), fmt, ap);
   va_end(ap);
}

/* The type of a PTX type. */
static bool
ty_of_ptx_type(enum ptx_type type, struct ptx_nir_ty *ty)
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
 * is refused by ty_of_ptx_type.
 */
static bool
ty_of_modifier(const char *mod, struct ptx_nir_ty *ty)
{
   unsigned i;

   for (i = PTX_TYPE_NONE; i <= PTX_TYPE_LAST; i++) {
      if (!strcmp(mod, ptx_type_name(i)))
         return ty_of_ptx_type(i, ty);
   }

   return false;
}

/* The glsl type of an access of the given type. */
static const struct glsl_type *
glsl_type_of_access(const struct ptx_nir_ty *ty)
{
   switch (ty->bits) {
   case 8:
      return glsl_uint8_t_type();
   case 16:
      return glsl_uint16_t_type();
   case 32:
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

/* The state space a modifier names ("param", "global", "shared", "local"). */
static bool
space_of_modifier(const char *mod, enum ptx_nir_space *space)
{
   if (!strcmp(mod, "param")) {
      *space = PTX_NIR_PARAM;
      return true;
   }
   if (!strcmp(mod, "global")) {
      *space = PTX_NIR_GLOBAL;
      return true;
   }
   if (!strcmp(mod, "shared")) {
      *space = PTX_NIR_SHARED;
      return true;
   }
   if (!strcmp(mod, "local")) {
      *space = PTX_NIR_LOCAL;
      return true;
   }

   return false;
}

/* Does the instruction have the given modifier? */
static bool
has_modifier(const struct ptx_insn *insn, const char *mod)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (!strcmp(insn->modifiers[i], mod))
         return true;
   }

   return false;
}

/* The type of an instruction: the modifier that names it. */
static bool
ty_of_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           struct ptx_nir_ty *ty)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (ty_of_modifier(insn->modifiers[i], ty))
         return true;
   }

   fail(ctx, insn->line,
        "the instruction %s does not name the type of its operands", insn->opcode);
   return false;
}

/* The data of an entry of a hash table, or NULL when there is none. */
static void *
hash_find(struct hash_table *ht, const char *key)
{
   struct hash_entry *entry = _mesa_hash_table_search(ht, key);

   return entry ? entry->data : NULL;
}

/* The register of the name, or NULL when there is none. */
static struct ptx_nir_reg *
find_reg(struct ptx_nir_ctx *ctx, const char *name)
{
   return hash_find(ctx->regs, name);
}

/* A new scope inside the parent scope, which is NULL for the module. */
static struct ptx_nir_scope *
scope_create(struct ptx_nir_ctx *ctx, struct ptx_nir_scope *parent)
{
   struct ptx_nir_scope *scope = ralloc(ctx->mem_ctx, struct ptx_nir_scope);

   scope->parent = parent;
   scope->symbols = _mesa_string_hash_table_create(ctx->mem_ctx);
   return scope;
}

/* The object of the name in the scope or the ones around it, or NULL. */
static struct ptx_nir_symbol *
scope_find(const struct ptx_nir_scope *scope, const char *name)
{
   for (; scope; scope = scope->parent) {
      struct ptx_nir_symbol *sym = hash_find(scope->symbols, name);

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
static void
remember_decl(struct ptx_nir_ctx *ctx, const char *name, unsigned line)
{
   if (hash_find(ctx->declared, name))
      return;

   _mesa_hash_table_insert(ctx->declared, name,
                           (void *)(uintptr_t)(line + 1));
}

/* The line of the declaration of a name, or 0 when it has none. */
static unsigned
declared_line(struct ptx_nir_ctx *ctx, const char *name)
{
   void *data = hash_find(ctx->declared, name);

   return data ? (unsigned)(uintptr_t)data - 1 : 0;
}

/* The offset of a symbol in the space it lives in. */
static bool
symbol_offset(struct ptx_nir_ctx *ctx, const char *name, uint64_t *offset)
{
   struct ptx_nir_symbol *sym;

   if (ctx->aliases) {
      sym = hash_find(ctx->aliases, name);
      if (sym) {
         *offset = sym->offset;
         return true;
      }
   }

   if (ctx->layout && ctx->layout->params) {
      uint64_t *param = hash_find(ctx->layout->params, name);

      if (param) {
         *offset = *param;
         return true;
      }
   }

   sym = scope_find(ctx->scope ? ctx->scope : ctx->symbols, name);
   if (sym) {
      *offset = sym->offset;
      return true;
   }

   return false;
}

/* A special register: its name, the system value it reads, its components. */
struct ptx_nir_sreg {
   const char *name;
   nir_def *(*load)(nir_builder *b);
   unsigned ncomp;
};

static nir_def *
load_tid(nir_builder *b)
{
   return nir_load_local_invocation_id(b);
}

static nir_def *
load_ctaid(nir_builder *b)
{
   return nir_load_workgroup_id(b);
}

static nir_def *
load_ntid(nir_builder *b)
{
   return nir_load_workgroup_size(b);
}

static nir_def *
load_nctaid(nir_builder *b)
{
   return nir_load_num_workgroups(b);
}

/*
 * The special registers of PTX and the system values of NIR:
 *
 *   %tid      the index of the invocation in its work group
 *   %ctaid    the index of the work group in the grid
 *   %ntid     the number of invocations in a work group
 *   %nctaid   the number of work groups in the grid
 *
 * The system values have three components.  %tid has a fourth one in PTX,
 * which the ISA calls unused and always zero: the builder gives it the
 * value zero.  A component beyond what a register has is refused.
 */
static const struct ptx_nir_sreg ptx_nir_sregs[] = {
   { "tid", load_tid, 4 },
   { "ctaid", load_ctaid, 3 },
   { "ntid", load_ntid, 3 },
   { "nctaid", load_nctaid, 3 },
};

/* The value of a special register ("%tid.x", "%ctaid.y", ...). */
static nir_def *
sreg_value(struct ptx_nir_ctx *ctx, const char *name, unsigned line)
{
   const char *base = name + 1;
   const char *dot = strchr(base, '.');
   size_t len = dot ? (size_t)(dot - base) : strlen(base);
   const struct ptx_nir_sreg *sreg = NULL;
   unsigned comp = 0;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_sregs); i++) {
      if (strlen(ptx_nir_sregs[i].name) == len &&
          !strncmp(base, ptx_nir_sregs[i].name, len))
         sreg = &ptx_nir_sregs[i];
   }

   if (!sreg) {
      fail(ctx, line, "the special register %s is not supported yet", name);
      return NULL;
   }

   if (dot) {
      static const char comps[] = "xyzw";
      const char *c = dot[1] ? strchr(comps, dot[1]) : NULL;

      /* One letter after the dot, and it names a component of the register. */
      if (!c || dot[2] || (unsigned)(c - comps) >= sreg->ncomp) {
         fail(ctx, line, "the special register %s does not exist", name);
         return NULL;
      }
      comp = c - comps;
   }

   if (comp == 3)
      return nir_imm_int(&ctx->b, 0);

   return nir_channel(&ctx->b, sreg->load(&ctx->b), comp);
}

/*
 * Can a register of the declared type hold a value of the type of an
 * instruction?  A register of an untyped bit vector (the .b types) holds a
 * value of any kind of that width: the PTX of the NVPTX back-end declares
 * the float values of a kernel that way (see the corpus of the test).  A
 * register of a float type holds a float and nothing else, and a register
 * of an integer type holds an integer.
 */
static bool
reg_holds_ty(const struct ptx_nir_reg *reg, const struct ptx_nir_ty *ty)
{
   if (reg->ty.bits != ty->bits)
      return false;

   /*
    * An instruction of an untyped bit type (mov.b32, and.b32) moves the bits
    * of a register of any type of that width: mov.b32 %r1, %f1 is the way
    * PTX reads the bits of a float.
    */
   switch (ty->type) {
   case PTX_TYPE_B8:
   case PTX_TYPE_B16:
   case PTX_TYPE_B32:
   case PTX_TYPE_B64:
      return true;
   default:
      break;
   }

   switch (reg->type) {
   case PTX_TYPE_B8:
   case PTX_TYPE_B16:
   case PTX_TYPE_B32:
   case PTX_TYPE_B64:
      return true;
   default:
      return reg->ty.is_float == ty->is_float;
   }
}

/* The value of an operand. */
static nir_def *
operand_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
              const struct ptx_nir_ty *ty, const struct ptx_insn *insn)
{
   unsigned line = insn->line;

   switch (op->kind) {
   case PTX_OPERAND_REG: {
      struct ptx_nir_reg *reg = find_reg(ctx, op->name);

      if (!reg) {
         fail(ctx, line, "the register %s is not declared", op->name);
         return NULL;
      }

      /*
       * The ISA says that the operands of an instruction have the type of
       * the instruction.  NIR checks the size of a value but not whether it
       * is a float or an integer, so the builder checks it: a float
       * operation on an integer register would add the bit patterns as if
       * they were floats.
       */
      if (!reg_holds_ty(reg, ty)) {
         fail(ctx, line, "the register %s is a %s: the instruction %s needs "
               "the type %s", op->name, ptx_type_name(reg->type),
               insn->opcode, ptx_type_name(ty->type));
         return NULL;
      }

      return nir_load_var(&ctx->b, reg->var);
   }

   case PTX_OPERAND_SREG:
      return sreg_value(ctx, op->name, line);

   case PTX_OPERAND_IMM_INT:
      return nir_imm_intN_t(&ctx->b, op->imm_bits, ty->bits);

   case PTX_OPERAND_IMM_FLOAT: {
      if (op->fwidth == 32) {
         uint32_t bits = (uint32_t)op->fbits;
         float f;

         memcpy(&f, &bits, sizeof(f));
         return nir_imm_floatN_t(&ctx->b, f, 32);
      } else {
         uint64_t bits = op->fbits;
         double d;

         memcpy(&d, &bits, sizeof(d));
         return nir_imm_floatN_t(&ctx->b, d, 64);
      }
   }

   case PTX_OPERAND_SYMBOL: {
      uint64_t offset;

      if (!symbol_offset(ctx, op->name, &offset)) {
         unsigned dline = declared_line(ctx, op->name);

         /*
          * CloudBSD fork: a name that is declared somewhere else is not
          * missing: it is in another scope, in another kernel, or in a block
          * that has closed.  The diagnostic says where it is declared, so
          * that the reader does not look for a name that is there.
          */
         if (dline) {
            fail(ctx, line, "the symbol %s is declared at line %u, not in "
                  "the scope of this use: it is in another scope, in another "
                  "kernel or in a block that has closed", op->name, dline);
         } else {
            fail(ctx, line, "the symbol %s is not declared", op->name);
         }
         return NULL;
      }
      return nir_imm_intN_t(&ctx->b, offset, 64);
   }

   default:
      fail(ctx, line, "the operand of the instruction is not supported yet");
      return NULL;
   }
}

/* The address of an address operand: its base and its offset. */
static nir_def *
address_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
              const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty = { 64, false, false, PTX_TYPE_B64 };
   nir_def *base = operand_value(ctx, op->base, &ty, insn);

   if (!base)
      return NULL;

   if (op->offset != 0) {
      base = nir_iadd(&ctx->b, base,
                      nir_imm_intN_t(&ctx->b, (uint64_t)op->offset, 64));
   }

   return base;
}

/*
 * The dereference of the variable of a state space.  Like
 * nir_build_deref_var, but a pointer of the builder is 64 bits wide: the
 * addresses of PTX are 64 bits and the index of an array dereference is as
 * wide as the pointer, so a pointer of 32 bits would cut the address.
 */
static nir_deref_instr *
build_deref_var64(struct ptx_nir_ctx *ctx, nir_variable *var)
{
   nir_deref_instr *deref =
      nir_deref_instr_create(ctx->shader, nir_deref_type_var);

   deref->modes = (nir_variable_mode)var->data.mode;
   deref->type = var->type;
   deref->var = var;
   nir_def_init(&deref->instr, &deref->def, 1, 64);
   nir_builder_instr_insert(&ctx->b, &deref->instr);

   return deref;
}

/* The dereference of an address in a state space. */
static nir_deref_instr *
deref_of_address(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
                 nir_def *addr, const struct ptx_nir_ty *ty)
{
   struct ptx_nir_arena *arena = &ctx->arenas[space];
   const struct glsl_type *type = glsl_type_of_access(ty);
   nir_deref_instr *base = build_deref_var64(ctx, arena->var);
   nir_deref_instr *elem;

   /* An address is 64 bits wide already: the index keeps all of it. */
   addr = nir_u2uN(&ctx->b, addr, 64);

   elem = nir_build_deref_array(&ctx->b, base, addr);
   return nir_build_deref_cast(&ctx->b, &elem->def, arena->mode, type, 0);
}

/* The type of the register of a name. */
static bool
reg_ty(struct ptx_nir_ctx *ctx, const char *name, struct ptx_nir_ty *ty,
       unsigned line)
{
   struct ptx_nir_reg *reg = find_reg(ctx, name);

   if (!reg) {
      fail(ctx, line, "the register %s is not declared", name);
      return false;
   }

   *ty = reg->ty;
   return true;
}

/* Store a value in a register. */
static bool
store_to_reg(struct ptx_nir_ctx *ctx, const char *name, nir_def *value,
             unsigned line)
{
   struct ptx_nir_reg *reg = find_reg(ctx, name);

   if (!reg) {
      fail(ctx, line, "the register %s is not declared", name);
      return false;
   }

   nir_store_var(&ctx->b, reg->var, value, 1);
   return true;
}

/* Widen a value to the given width. */
static nir_def *
widen(struct ptx_nir_ctx *ctx, nir_def *value, const struct ptx_nir_ty *ty,
      unsigned bits)
{
   if (ty->is_signed)
      return nir_i2iN(&ctx->b, value, bits);

   return nir_u2uN(&ctx->b, value, bits);
}

/*
 * The form of an instruction: how many operands it has and, when it has a
 * destination, that the first operand is a register.  Every lowering asks
 * before it reads an operand.
 */
static bool
check_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           unsigned noperands, bool has_dest)
{
   if (insn->noperands != noperands) {
      fail(ctx, insn->line, "the instruction %s takes %u operand%s, not %u",
           insn->opcode, noperands, noperands == 1 ? "" : "s",
           insn->noperands);
      return false;
   }

   if (has_dest && insn->operands[0].kind != PTX_OPERAND_REG) {
      fail(ctx, insn->line, "the first operand of the instruction %s is not a "
                            "register", insn->opcode);
      return false;
   }

   return true;
}

/*
 * The modifiers whose meaning the builder cannot give an operation: a
 * saturation, a rounding mode other than the default round to nearest and a
 * carry.  An operation that carries one is refused: ignoring it would
 * compute another value.
 */
static const char *const ptx_nir_unsupported_mods[] = {
   "sat", "rz", "rm", "rp", "rni", "rmi", "rpi", "cc",
};

static bool
refuse_modifiers(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 bool allow_sat)
{
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_unsupported_mods); i++) {
      if (allow_sat && !strcmp(ptx_nir_unsupported_mods[i], "sat"))
         continue;
      if (has_modifier(insn, ptx_nir_unsupported_mods[i])) {
         fail(ctx, insn->line, "the modifier %s of the instruction %s is not "
                               "supported yet", ptx_nir_unsupported_mods[i],
              insn->opcode);
         return false;
      }
   }

   return true;
}

/*
 * mov: the copy of a value.  cvta, the conversion of an address to the
 * address of a state space, is the same copy: an address is a byte offset
 * into the variable of its space, so the conversion does not change the
 * value, and the space of an address is named by the instruction that reads
 * or writes it.
 */
static bool
lower_mov(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   nir_def *value;

   if (!check_form(ctx, insn, 2, true) || !ty_of_insn(ctx, insn, &ty))
      return false;

   value = operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!value)
      return false;

   return store_to_reg(ctx, insn->operands[0].name, value, insn->line);
}

/*
 * An operation of the module: an arithmetic operation or a comparison.
 *
 * The tables below give the name of the operation and the NIR operation it
 * stands for on two floats, on two signed integers and on two unsigned
 * integers.  An operation of zero is one the operation does not have: the
 * comparisons of the unsigned integers have no float, rem has no float form
 * in PTX, and mad is a multiply and an add, so it has an operation of its
 * own.
 *
 * The operands go the other way round when the operation says so, because a
 * less-or-equal is a greater-or-equal with the operands the other way
 * round: NIR has no less-or-equal.  An operation with a has_hi form (mul and
 * mad) has a .hi form that keeps the high half of the product.
 */
struct ptx_nir_op {
   const char *name;
   nir_op float_op;
   nir_op signed_op;
   nir_op unsigned_op;
   bool swap;
   bool is_mad;
   bool has_hi;
};

/*
 * The arithmetic operations of the module.  The PTX ISA says div and rem
 * of the integers truncate toward zero, so a signed rem is irem, not imod.
 */
static const struct ptx_nir_op ptx_nir_ariths[] = {
   { "add", nir_op_fadd, nir_op_iadd, nir_op_iadd, false, false, false },
   { "sub", nir_op_fsub, nir_op_isub, nir_op_isub, false, false, false },
   { "mul", nir_op_fmul, nir_op_imul, nir_op_imul, false, false, true },
   { "mad", nir_op_ffma, 0, 0, false, true, true },
   { "fma", nir_op_ffma, 0, 0, false, true, false },
   { "div", nir_op_fdiv, nir_op_idiv, nir_op_udiv, false, false, false },
   { "rem", 0, nir_op_irem, nir_op_umod, false, false, false },
};

/* The operation of the module that a name names. */
static const struct ptx_nir_op *
op_of_name(const struct ptx_nir_op *ops, unsigned nops, const char *name)
{
   unsigned i;

   for (i = 0; i < nops; i++) {
      if (!strcmp(name, ops[i].name))
         return &ops[i];
   }

   return NULL;
}

/* The comparisons of the module. */
static const struct ptx_nir_op ptx_nir_cmps[] = {
   { "eq", nir_op_feq, nir_op_ieq, nir_op_ieq, false, false },
   { "ne", nir_op_fneo, nir_op_ine, nir_op_ine, false, false },
   { "lt", nir_op_flt, nir_op_ilt, nir_op_ult, false, false },
   { "le", nir_op_fge, nir_op_ige, nir_op_uge, true, false },
   { "gt", nir_op_flt, nir_op_ilt, nir_op_ult, true, false },
   { "ge", nir_op_fge, nir_op_ige, nir_op_uge, false, false },
   { "lo", 0, 0, nir_op_ult, false, false },
   { "ls", 0, 0, nir_op_uge, true, false },
   { "hi", 0, 0, nir_op_ult, true, false },
   { "hs", 0, 0, nir_op_uge, false, false },
};

/* The comparisons of PTX the builder does not build yet (the unordered ones). */
static const char *const ptx_nir_unordered_cmps[] = {
   "equ", "neu", "ltu", "leu", "gtu", "geu", "num", "nan",
};

/* The result of an arithmetic operation of the module. */
static nir_def *
arith_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
             const struct ptx_nir_ty *ty, bool hi, nir_def *a, nir_def *b,
             nir_def *c)
{
   nir_def *r;

   if (hi) {
      /* The high half of the product, and mad adds to it. */
      r = nir_build_alu2(&ctx->b,
                         ty->is_signed ? nir_op_imul_high : nir_op_umul_high,
                         a, b);
      return op->is_mad ? nir_iadd(&ctx->b, r, c) : r;
   }

   if (op->is_mad) {
      /* mad multiplies and adds: it is not one operation. */
      if (ty->is_float)
         return nir_build_alu3(&ctx->b, op->float_op, a, b, c);

      return nir_iadd(&ctx->b, nir_imul(&ctx->b, a, b), c);
   }

   if (ty->is_float)
      return nir_build_alu2(&ctx->b, op->float_op, a, b);
   if (ty->is_signed)
      return nir_build_alu2(&ctx->b, op->signed_op, a, b);

   return nir_build_alu2(&ctx->b, op->unsigned_op, a, b);
}

/*
 * Does the instruction ask for a form the operation has?  The .hi and .lo
 * halves exist for the integer mul and mad only, and a float has no rem.
 */
static bool
check_arith_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                 const struct ptx_nir_op *op, const struct ptx_nir_ty *ty)
{
   static const char *const halves[] = { "hi", "lo" };
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(halves); i++) {
      if (has_modifier(insn, halves[i]) && !op->has_hi) {
         fail(ctx, insn->line, "the instruction %s has no .%s form",
              insn->opcode, halves[i]);
         return false;
      }
   }

   if (has_modifier(insn, "hi") && has_modifier(insn, "wide")) {
      fail(ctx, insn->line, "the instruction %s names both .hi and .wide",
           insn->opcode);
      return false;
   }

   for (i = 0; i < ARRAY_SIZE(halves); i++) {
      if (ty->is_float && has_modifier(insn, halves[i])) {
         fail(ctx, insn->line, "the instruction %s with .%s needs an integer "
                               "type", insn->opcode, halves[i]);
         return false;
      }
   }

   if (ty->is_float && !op->float_op) {
      fail(ctx, insn->line, "the instruction %s has no form for floats",
           insn->opcode);
      return false;
   }

   return true;
}

/* Flush a denormal float (given as bits) to the zero of its sign. */
static nir_def *
flush_denormal(struct ptx_nir_ctx *ctx, nir_def *x)
{
   nir_builder *b = &ctx->b;
   nir_def *mag = nir_iand_imm(b, x, 0x7fffffff);

   return nir_bcsel(b, nir_ult(b, mag, nir_imm_int(b, 0x00800000)),
                    nir_iand_imm(b, x, 0x80000000), x);
}

/*
 * div.f32.  The ISA (div) has three forms: .rn is IEEE division, correctly
 * rounded to nearest even; .approx and .full may use the reciprocal, which
 * is what NAK makes of a plain fdiv.  A div.f32 with none of them is
 * refused: the ISA requires one of the three.  .ftz flushes the denormals
 * of the operands and of the result of the .rn form to zero.
 */
static nir_def *
div_f32(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn, nir_def *a,
        nir_def *b)
{
   bool ftz = has_modifier(insn, "ftz");
   nir_def *r;

   if (has_modifier(insn, "approx") || has_modifier(insn, "full"))
      return nir_fdiv(&ctx->b, a, b);

   if (!has_modifier(insn, "rn")) {
      fail(ctx, insn->line, "div.f32 needs a form: .rn (IEEE), .approx or "
                            ".full; write div.rn.f32 for IEEE division");
      return NULL;
   }

   if (ftz) {
      a = flush_denormal(ctx, a);
      b = flush_denormal(ctx, b);
   }
   r = ptx_nir_div_rn_f32(&ctx->b, a, b, NULL, NULL);
   return ftz ? flush_denormal(ctx, r) : r;
}

/*
 * The float forms of mad and fma.  Both are float operations of 32 or 64
 * bits and the ISA requires a rounding mode on them.  Only .rn can be
 * built: NIR has no rounding mode on one operation, so .rz, .rm and .rp are
 * refused by refuse_modifiers, never rounded to nearest.  .ftz and .sat are
 * the forms of f32 only.
 *
 * CloudBSD fork: the ISA gives mad a rounding mode of its own, .rn alone
 * (mad.rnd).  Without it the product is rounded to the precision of the
 * type before the addition, which is two roundings, and NIR has no
 * operation that rounds twice: mad.rn is the fused one, the same as
 * fma.rn.  A mad of floats without .rn is therefore refused rather than
 * built as the fused operation, which would round once.
 */
static bool
check_fmad_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_ty *ty)
{
   bool is_fma = !strcmp(insn->opcode, "fma");
   static const char *const f32_only[] = { "ftz", "sat" };
   unsigned i;

   if (is_fma && (!ty->is_float || (ty->bits != 32 && ty->bits != 64))) {
      fail(ctx, insn->line, "the instruction fma is supported for f32 and "
                            "f64 only");
      return false;
   }

   if (is_fma && !has_modifier(insn, "rn")) {
      fail(ctx, insn->line, "fma needs a rounding mode: write fma.rn.%s; "
                            "only .rn is supported",
           ty->bits == 64 ? "f64" : "f32");
      return false;
   }

   if (!is_fma && ty->is_float) {
      if (ty->bits != 32 && ty->bits != 64) {
         fail(ctx, insn->line, "the instruction mad is supported for f32 and "
                               "f64 only");
         return false;
      }

      if (!has_modifier(insn, "rn")) {
         fail(ctx, insn->line, "mad needs a rounding mode: write mad.rn.%s; "
                               "only .rn is supported",
              ty->bits == 64 ? "f64" : "f32");
         return false;
      }
   }

   for (i = 0; i < ARRAY_SIZE(f32_only); i++) {
      if (has_modifier(insn, f32_only[i]) &&
          (!ty->is_float || ty->bits != 32)) {
         fail(ctx, insn->line, "the modifier %s of the instruction %s needs "
                               "the type f32", f32_only[i], insn->opcode);
         return false;
      }
   }

   return true;
}

/*
 * The value of an arithmetic operation that is not div.  A float mad or fma
 * with .rn is fused and rounded once, to nearest even: the operation is
 * exact, so that no pass splits it into a multiply and an add.  .ftz
 * flushes the denormals of the operands and of the result, and .sat
 * saturates the result.
 */
static nir_def *
mad_result(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           const struct ptx_nir_op *op, const struct ptx_nir_ty *ty,
           const struct ptx_nir_ty *dst_ty, nir_def *a, nir_def *b,
           nir_def *c)
{
   bool fp_mad = op->is_mad && ty->is_float;
   bool ftz = fp_mad && ty->bits == 32 && has_modifier(insn, "ftz");
   uint32_t saved = ctx->b.fp_math_ctrl;
   nir_def *r;

   /*
    * CloudBSD fork: the float arithmetic of PTX is IEEE.  Every operation is
    * rounded once, to nearest even, and it is neither reassociated nor
    * contracted: the ISA says so of add, sub and mul, and a fused mad is
    * rounded once as well.  NIR reassociates the float arithmetic that is
    * not marked exact (the algebraic pass of NIR rewrites
    * fadd(fmul(a,b), fmul(a,c)) into fmul(a, fadd(b,c))), so every float
    * operation the builder makes is marked exact.  The division does the
    * same with nir_fp_no_fast_math.
    */
   if (ty->is_float)
      ctx->b.fp_math_ctrl |= nir_fp_exact;
   if (ftz) {
      a = flush_denormal(ctx, a);
      b = flush_denormal(ctx, b);
      c = flush_denormal(ctx, c);
   }
   r = arith_result(ctx, op, dst_ty, has_modifier(insn, "hi"), a, b, c);
   ctx->b.fp_math_ctrl = saved;
   if (ftz)
      r = flush_denormal(ctx, r);
   if (fp_mad && has_modifier(insn, "sat"))
      r = nir_fsat(&ctx->b, r);

   return r;
}

/* The checks of an arithmetic instruction; its type goes to ty. */
static bool
check_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_nir_op *op, struct ptx_nir_ty *ty)
{
   bool float_mad = op->is_mad && (has_modifier(insn, "f32") ||
                                   has_modifier(insn, "f64"));

   return check_form(ctx, insn, op->is_mad ? 4 : 3, true) &&
          refuse_modifiers(ctx, insn, float_mad) &&
          ty_of_insn(ctx, insn, ty) && check_arith_form(ctx, insn, op, ty) &&
          (!op->is_mad || check_fmad_form(ctx, insn, ty));
}

/* The arithmetic of the module: add, sub, mul, mad, fma, div and rem. */
static bool
lower_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_nir_op *op)
{
   struct ptx_nir_ty ty;
   struct ptx_nir_ty dst_ty;
   struct ptx_nir_ty src_ty;
   bool wide = has_modifier(insn, "wide");
   nir_def *a, *b, *c = NULL, *r;

   if (!check_arith(ctx, insn, op, &ty))
      return false;

   /*
    * The result has the width of the register it goes into: a widening
    * operation names 32-bit operands and writes 64 bits.  Its sign and its
    * kind come from the type of the instruction.
    */
   if (!reg_ty(ctx, insn->operands[0].name, &dst_ty, insn->line))
      return false;
   dst_ty.is_float = ty.is_float;
   dst_ty.is_signed = ty.is_signed;

   /* A widening operation takes 32-bit operands and gives a 64-bit result. */
   src_ty = ty;
   if (wide)
      src_ty.bits = 32;

   a = operand_value(ctx, &insn->operands[1], &src_ty, insn);
   b = operand_value(ctx, &insn->operands[2], &src_ty, insn);
   if (!a || !b)
      return false;

   if (op->is_mad) {
      c = operand_value(ctx, &insn->operands[3], &src_ty, insn);
      if (!c)
         return false;
   }

   if (wide) {
      a = widen(ctx, a, &src_ty, dst_ty.bits);
      b = widen(ctx, b, &src_ty, dst_ty.bits);
      if (c)
         c = widen(ctx, c, &src_ty, dst_ty.bits);
   }

   if (!strcmp(insn->opcode, "div") && ty.is_float && ty.bits == 32) {
      r = div_f32(ctx, insn, a, b);
      if (!r)
         return false;
   } else {
      r = mad_result(ctx, insn, op, &ty, &dst_ty, a, b, c);
   }

   return store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/*
 * and, or, xor, not, shl and shr.  The shifts follow the ISA: a shift count
 * of the width of the type or more gives zero (a signed shr gives the sign
 * bits), where NIR leaves the count modulo the width.
 */
static bool
lower_bitwise(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *op = insn->opcode;
   bool is_shift = !strcmp(op, "shl") || !strcmp(op, "shr");
   bool is_not = !strcmp(op, "not");
   nir_builder *b = &ctx->b;
   struct ptx_nir_ty ty, cnt_ty = { 32, false, false };
   nir_def *x, *y = NULL, *r;

   if (!check_form(ctx, insn, is_not ? 2 : 3, true) ||
       !ty_of_insn(ctx, insn, &ty))
      return false;

   if (ty.is_float) {
      fail(ctx, insn->line, "the instruction %s does not take a float type",
           op);
      return false;
   }

   x = operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!is_not)
      y = operand_value(ctx, &insn->operands[2], is_shift ? &cnt_ty : &ty,
                        insn);
   if (!x || (!is_not && !y))
      return false;

   if (is_not && insn->nmodifiers && has_modifier(insn, "pred")) {
      /* A predicate holds 0 or 1: its complement is 1 or 0, not all ones. */
      r = nir_b2i32(b, nir_ieq_imm(b, x, 0));
   } else if (is_not) {
      r = nir_inot(b, x);
   } else if (!strcmp(op, "and")) {
      r = nir_iand(b, x, y);
   } else if (!strcmp(op, "or")) {
      r = nir_ior(b, x, y);
   } else if (!strcmp(op, "xor")) {
      r = nir_ixor(b, x, y);
   } else {
      nir_def *over = nir_uge_imm(b, y, ty.bits);
      nir_def *count = nir_u2u32(b, nir_iand_imm(b, y, ty.bits - 1));

      if (!strcmp(op, "shl")) {
         r = nir_bcsel(b, over, nir_imm_intN_t(b, 0, ty.bits),
                       nir_ishl(b, x, count));
      } else if (ty.is_signed) {
         r = nir_bcsel(b, over, nir_ishr_imm(b, x, ty.bits - 1),
                       nir_ishr(b, x, count));
      } else {
         r = nir_bcsel(b, over, nir_imm_intN_t(b, 0, ty.bits),
                       nir_ushr(b, x, count));
      }
   }

   return store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* The result of a comparison of the module. */
static nir_def *
compare_result(struct ptx_nir_ctx *ctx, const struct ptx_nir_op *op,
               const struct ptx_nir_ty *ty, nir_def *a, nir_def *b, unsigned line)
{
   nir_op alu_op;
   nir_def *x = a;
   nir_def *y = b;

   if (ty->is_float)
      alu_op = op->float_op;
   else if (ty->is_signed && op->signed_op)
      alu_op = op->signed_op;
   else
      alu_op = op->unsigned_op;

   if (!alu_op) {
      fail(ctx, line, "the comparison %s does not exist for floats", op->name);
      return NULL;
   }

   if (op->swap) {
      x = b;
      y = a;
   }

   return nir_build_alu2(&ctx->b, alu_op, x, y);
}

/*
 * The comparison a setp names.  One of the modifiers names the comparison
 * and another one names the type.  A modifier that names neither is a name
 * the builder does not know: it is the comparison the instruction should
 * have named, and it is reported as one that is not supported yet when PTX
 * has it and as one that does not exist when PTX does not.
 */
static const struct ptx_nir_op *
setp_comparison(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *unknown = NULL;
   unsigned i, j;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *mod = insn->modifiers[i];
      struct ptx_nir_ty mod_ty;
      const struct ptx_nir_op *op =
         op_of_name(ptx_nir_cmps, ARRAY_SIZE(ptx_nir_cmps), mod);

      if (op)
         return op;

      if (!unknown && !ty_of_modifier(mod, &mod_ty))
         unknown = mod;
   }

   if (!unknown) {
      fail(ctx, insn->line, "the instruction setp does not name its "
                            "comparison");
      return NULL;
   }

   for (j = 0; j < ARRAY_SIZE(ptx_nir_unordered_cmps); j++) {
      if (!strcmp(unknown, ptx_nir_unordered_cmps[j])) {
         fail(ctx, insn->line, "the comparison %s is not supported yet",
              unknown);
         return NULL;
      }
   }

   fail(ctx, insn->line, "the comparison %s does not exist", unknown);
   return NULL;
}

/* setp: the comparison of two values. */
static bool
lower_setp(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   const struct ptx_nir_op *op;
   nir_def *a, *b, *r;

   if (!check_form(ctx, insn, 3, true) || !ty_of_insn(ctx, insn, &ty))
      return false;

   op = setp_comparison(ctx, insn);
   if (!op)
      return false;

   a = operand_value(ctx, &insn->operands[1], &ty, insn);
   b = operand_value(ctx, &insn->operands[2], &ty, insn);
   if (!a || !b)
      return false;

   r = compare_result(ctx, op, &ty, a, b, insn->line);
   if (!r)
      return false;

   /* A predicate is a 32-bit register that holds 0 or 1. */
   return store_to_reg(ctx, insn->operands[0].name, nir_b2i32(&ctx->b, r),
                        insn->line);
}

/* The value converted from the type of the source to the one of the result. */
static nir_def *
convert_value(struct ptx_nir_ctx *ctx, nir_def *value,
              const struct ptx_nir_ty *src, const struct ptx_nir_ty *dst)
{
   if (src->is_float && dst->is_float)
      return nir_f2fN(&ctx->b, value, dst->bits);
   if (src->is_float && dst->is_signed)
      return nir_f2iN(&ctx->b, value, dst->bits);
   if (src->is_float)
      return nir_f2uN(&ctx->b, value, dst->bits);
   if (dst->is_float && src->is_signed)
      return nir_i2fN(&ctx->b, value, dst->bits);
   if (dst->is_float)
      return nir_u2fN(&ctx->b, value, dst->bits);
   if (src->is_signed)
      return nir_i2iN(&ctx->b, value, dst->bits);

   return nir_u2uN(&ctx->b, value, dst->bits);
}

/* cvt: the conversion of a value. */
static bool
lower_cvt(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty dst, src;
   bool have_dst = false, have_src = false;
   nir_def *value, *r;
   unsigned i;

   if (!check_form(ctx, insn, 2, true) || !refuse_modifiers(ctx, insn, false))
      return false;

   /* The type modifiers name the destination and then the source. */
   for (i = 0; i < insn->nmodifiers; i++) {
      struct ptx_nir_ty ty;

      if (!ty_of_modifier(insn->modifiers[i], &ty))
         continue;

      if (!have_dst) {
         dst = ty;
         have_dst = true;
      } else if (!have_src) {
         src = ty;
         have_src = true;
      }
   }

   if (!have_dst) {
      fail(ctx, insn->line, "the instruction cvt does not name the type of "
                            "its result");
      return false;
   }

   if (!have_src)
      src = dst;

   /* rzi rounds to an integer: for an integer result f2i does it, no more. */
   if (dst.is_float && has_modifier(insn, "rzi")) {
      fail(ctx, insn->line, "the modifier rzi of the instruction cvt is not "
                            "supported yet for a float result");
      return false;
   }

   value = operand_value(ctx, &insn->operands[1], &src, insn);
   if (!value)
      return false;

   /*
    * CloudBSD fork: a conversion that touches a float is exact too: the
    * value of a float must not change under a pass of NIR.
    */
   if (src.is_float || dst.is_float) {
      uint32_t saved = ctx->b.fp_math_ctrl;

      ctx->b.fp_math_ctrl |= nir_fp_exact;
      r = convert_value(ctx, value, &src, &dst);
      ctx->b.fp_math_ctrl = saved;
   } else {
      r = convert_value(ctx, value, &src, &dst);
   }

   return store_to_reg(ctx, insn->operands[0].name, r, insn->line);
}

/* The state space the modifiers of an instruction name. */
static bool
space_of_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
              const char *verbs, enum ptx_nir_space *space)
{
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      if (space_of_modifier(insn->modifiers[i], space))
         return true;
   }

   fail(ctx, insn->line, "the instruction %s does not name the state space "
                         "it %s", insn->opcode, verbs);
   return false;
}

/*
 * The .param object of a call (or the parameter of an inlined function) that
 * an address names, or NULL: the address of a kernel parameter names none.
 */
static const struct ptx_nir_symbol *
param_object(struct ptx_nir_ctx *ctx, const struct ptx_operand *base)
{
   const struct ptx_nir_symbol *sym;

   if (!base || base->kind != PTX_OPERAND_SYMBOL)
      return NULL;

   sym = ctx->aliases ? hash_find(ctx->aliases, base->name) : NULL;
   if (!sym)
      sym = scope_find(ctx->scope ? ctx->scope : ctx->symbols, base->name);

   return sym && sym->is_param ? sym : NULL;
}

/*
 * ld: the read of a value.  st: the write of a value.
 *
 * A load and a store are the same instruction with the operands the other
 * way round: a load reads the address in its second operand and writes the
 * value in its first, a store writes the address in its first operand and
 * reads the value in its second.
 */
static bool
lower_mem(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_ty ty;
   enum ptx_nir_space space;
   bool is_load = !strcmp(insn->opcode, "ld");
   unsigned addr_operand = is_load ? 1 : 0;
   const char *verb = is_load ? "read" : "write";
   const char *verbs = is_load ? "reads" : "writes";
   nir_def *addr, *value;

   if (!check_form(ctx, insn, 2, is_load) || !ty_of_insn(ctx, insn, &ty) ||
       !space_of_insn(ctx, insn, verbs, &space))
      return false;

   if (insn->operands[addr_operand].kind != PTX_OPERAND_ADDRESS) {
      fail(ctx, insn->line, "the instruction %s does not %s an address",
           insn->opcode, verb);
      return false;
   }

   /* CloudBSD fork: a parameter of a call is an object of local memory. */
   if (space == PTX_NIR_PARAM &&
       param_object(ctx, insn->operands[addr_operand].base))
      space = PTX_NIR_LOCAL;

   addr = address_value(ctx, &insn->operands[addr_operand], insn);
   if (!addr)
      return false;

   if (is_load) {
      value = nir_load_deref(&ctx->b, deref_of_address(ctx, space, addr, &ty));
      return store_to_reg(ctx, insn->operands[0].name, value, insn->line);
   }

   value = operand_value(ctx, &insn->operands[1], &ty, insn);
   if (!value)
      return false;

   /*
    * CloudBSD fork: the parameters of a kernel are the ones of the launch:
    * they are read only.  The builder refuses the store with the line of
    * the instruction, which the lowering cannot give: the NIR it lowers
    * does not carry the line of the statement it came from.
    */
   if (space == PTX_NIR_PARAM) {
      fail(ctx, insn->line, "a store to the parameter space is not supported "
                            "yet");
      return false;
   }

   nir_store_deref(&ctx->b, deref_of_address(ctx, space, addr, &ty), value, 1);
   return true;
}

/* How a kernel names its work group size. */
enum ptx_nir_wg_kind {
   WG_NONE,  /* neither .reqntid nor .maxntid: the size is set at launch */
   WG_BOUND, /* .maxntid alone: an upper bound, the size is set at launch */
   WG_EXACT, /* .reqntid: the size */
};

/* One kernel's work group size: how it is named and the three components. */
struct ptx_nir_wg {
   enum ptx_nir_wg_kind kind;
   unsigned size[3];
};

/* The largest component of a work group size: NIR keeps it in 16 bits. */
#define PTX_NIR_MAX_WG_COMPONENT UINT16_MAX

/* A list of up to three sizes, the missing ones being 1. */
static bool
wg_sizes(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
         const char *directive, const unsigned *values, unsigned n,
         unsigned out[3])
{
   unsigned j;

   for (j = 0; j < 3; j++) {
      out[j] = j < n ? values[j] : 1;
      if (out[j] == 0 || out[j] > PTX_NIR_MAX_WG_COMPONENT) {
         /*
          * CloudBSD fork: the message names the component, as the message
          * of the .reqntid that is larger than the .maxntid does: the
          * reader must not count the components to find the one that is
          * wrong.
          */
         fail(ctx, func->line, "the %s component %c (%u) of the kernel %s is "
                               "not between 1 and %u", directive, "xyz"[j],
              out[j], func->name, PTX_NIR_MAX_WG_COMPONENT);
         return false;
      }
   }

   return true;
}

/*
 * The work group size a kernel names.  .reqntid is the exact size of the
 * work group.  .maxntid is only a bound the size may not go beyond, so a
 * kernel with it alone has a size set at launch.  A kernel that names both
 * must not ask for more than the bound.
 */
static bool
kernel_workgroup(struct ptx_nir_ctx *ctx, const struct ptx_func *func,
                 struct ptx_nir_wg *wg)
{
   unsigned bound[3], exact[3], j;

   memset(wg, 0, sizeof(*wg));

   if (func->nmaxntid &&
       !wg_sizes(ctx, func, ".maxntid", func->maxntid, func->nmaxntid, bound))
      return false;

   if (func->nreqntid) {
      if (!wg_sizes(ctx, func, ".reqntid", func->reqntid, func->nreqntid,
                    exact))
         return false;

      for (j = 0; func->nmaxntid && j < 3; j++) {
         if (exact[j] > bound[j]) {
            fail(ctx, func->line, "the .reqntid component %c (%u) of the "
                                  "kernel %s is larger than its .maxntid (%u; "
                                  "a component that is not given is 1)",
                 "xyz"[j], exact[j], func->name, bound[j]);
            return false;
         }
      }

      wg->kind = WG_EXACT;
      memcpy(wg->size, exact, sizeof(exact));
   } else if (func->nmaxntid) {
      wg->kind = WG_BOUND;
      memcpy(wg->size, bound, sizeof(bound));
   }

   return true;
}

/*
 * CloudBSD fork: synchronization, atomics and shuffles.
 *
 * Everything here is a NIR operation NAK takes.  What PTX asks and NAK does
 * not have is refused with the reason: the barriers of NAK are the one
 * barrier of a block (OpBar), so a barrier number other than 0, a partial
 * barrier and the split arrive/wait of bar.arrive are refused; NIR has no
 * system scope, so a fence at .sys is refused rather than made weaker.
 */

/* The memory a barrier or a fence orders: shared and global. */
#define PTX_NIR_SYNC_MODES (nir_var_mem_shared | nir_var_mem_global)

static void
emit_barrier(struct ptx_nir_ctx *ctx, mesa_scope exec, mesa_scope mem,
             nir_memory_semantics semantics, nir_variable_mode modes)
{
   nir_barrier(&ctx->b, .execution_scope = exec, .memory_scope = mem,
               .memory_semantics = semantics, .memory_modes = modes);
}

/* The scope a modifier names ("cta", "gpu", "gl"); false when it is no scope. */
static bool
scope_of_modifier(const char *mod, mesa_scope *scope, bool *is_sys)
{
   *is_sys = false;
   if (!strcmp(mod, "cta")) {
      *scope = SCOPE_WORKGROUP;
      return true;
   }
   if (!strcmp(mod, "gpu") || !strcmp(mod, "gl")) {
      *scope = SCOPE_DEVICE;
      return true;
   }
   if (!strcmp(mod, "sys")) {
      *scope = SCOPE_DEVICE;
      *is_sys = true;
      return true;
   }
   return false;
}

/*
 * bar.sync and barrier.sync: every thread of the block waits for the others,
 * and the accesses they made to shared and global memory are ordered (the
 * ISA: the barrier orders the accesses of the threads that take part).
 */
static bool
lower_bar(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool sync = false;
   unsigned i;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "sync")) {
         sync = true;
      } else if (!strcmp(m, "aligned") || !strcmp(m, "cta")) {
         /* No change: the barrier of NAK waits for every thread. */
      } else if (!strcmp(m, "arrive") || !strcmp(m, "red")) {
         fail(ctx, insn->line, "%s.%s is not supported: NAK has one barrier "
                               "that arrives and waits together, with no "
                               "barrier that is only arrived at; use "
                               "%s.sync", insn->opcode, m, insn->opcode);
         return false;
      } else if (!strcmp(m, "warp")) {
         fail(ctx, insn->line, "%s.warp.sync is not supported: NAK has no "
                               "barrier among the threads of a warp",
              insn->opcode);
         return false;
      } else {
         fail(ctx, insn->line, "the modifier %s of the instruction %s is not "
                               "supported yet", m, insn->opcode);
         return false;
      }
   }

   if (!sync) {
      fail(ctx, insn->line, "the instruction %s needs .sync", insn->opcode);
      return false;
   }

   if (insn->noperands < 1 || insn->noperands > 2) {
      fail(ctx, insn->line, "the instruction %s.sync takes a barrier number "
                            "and optionally a thread count, not %u operands",
           insn->opcode, insn->noperands);
      return false;
   }

   if (insn->operands[0].kind != PTX_OPERAND_IMM_INT) {
      fail(ctx, insn->line, "the barrier number of %s.sync must be a "
                            "constant", insn->opcode);
      return false;
   }
   if (insn->operands[0].imm_bits != 0) {
      fail(ctx, insn->line, "the barrier %llu of %s.sync is not supported: "
                            "NAK has the barrier 0 only",
           (unsigned long long)insn->operands[0].imm_bits, insn->opcode);
      return false;
   }

   if (insn->noperands == 2) {
      /* A thread count is the whole block or a partial barrier. */
      struct ptx_nir_wg wg;
      const struct ptx_operand *count = &insn->operands[1];

      if (!ctx->root || !kernel_workgroup(ctx, ctx->root, &wg))
         return false;

      if (count->kind != PTX_OPERAND_IMM_INT || wg.kind != WG_EXACT ||
          count->imm_bits !=
             (uint64_t)wg.size[0] * wg.size[1] * wg.size[2]) {
         fail(ctx, insn->line, "the thread count of %s.sync is not supported "
                               "unless it is a constant equal to the .reqntid "
                               "size of the kernel: a partial barrier needs a "
                               "barrier NAK does not have", insn->opcode);
         return false;
      }
   }

   emit_barrier(ctx, SCOPE_WORKGROUP, SCOPE_WORKGROUP, NIR_MEMORY_ACQ_REL,
                PTX_NIR_SYNC_MODES);
   return true;
}

/* membar.{cta,gl,sys} and fence.{sc,acq_rel}.{cta,gpu,sys}: a memory fence. */
static bool
lower_fence(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool membar = !strcmp(insn->opcode, "membar");
   mesa_scope scope = SCOPE_NONE;
   bool have_sem = membar, have_scope = false, is_sys;
   unsigned i;

   if (insn->noperands != 0) {
      fail(ctx, insn->line, "the instruction %s takes no operand",
           insn->opcode);
      return false;
   }

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!membar && (!strcmp(m, "sc") || !strcmp(m, "acq_rel"))) {
         have_sem = true;
      } else if (scope_of_modifier(m, &scope, &is_sys)) {
         if (is_sys) {
            fail(ctx, insn->line, "the scope .sys of %s is not supported: "
                                  "NIR has no system scope, and a fence at "
                                  "the scope of the device would be weaker "
                                  "than the one asked for", insn->opcode);
            return false;
         }
         have_scope = true;
      } else {
         fail(ctx, insn->line, "the modifier %s of the instruction %s is not "
                               "supported yet", m, insn->opcode);
         return false;
      }
   }

   if (!have_sem || !have_scope) {
      fail(ctx, insn->line, "the instruction %s needs %s a scope (.cta, "
                            ".gpu%s)", insn->opcode,
           membar ? "" : "a semantic (.sc or .acq_rel) and", membar ? ".gl" : "");
      return false;
   }

   /*
    * NIR has no sequentially consistent semantic: .sc is built as acq_rel.
    * NAK makes both the one MEMBAR of the scope (OpMemBar has no other
    * form), which is the fence the hardware gives for membar and fence.sc.
    */
   emit_barrier(ctx, SCOPE_NONE, scope, NIR_MEMORY_ACQ_REL,
                PTX_NIR_SYNC_MODES);
   return true;
}

/* The lane of the thread in its warp. */
static nir_def *
lane_id(struct ptx_nir_ctx *ctx)
{
   return nir_load_subgroup_invocation(&ctx->b);
}

/*
 * shfl.sync.{up,down,bfly,idx}.b32 d, a, b, c, membermask: d is the value of
 * a in another lane of the warp.  The ISA: c holds the clamp in bits 0 to 4
 * and the segment mask in bits 8 to 12; maxLane = (lane & segmask) | (clamp &
 * ~segmask) and minLane = lane & segmask; the source lane j is lane + b
 * (down), lane - b (up), lane ^ b (bfly) or (b & ~segmask) | minLane (idx),
 * and the source is used when it is in range (j <= maxLane, or j >= minLane
 * for up), otherwise the lane keeps its own value.  The member mask is
 * assumed to name the threads that run the instruction.
 */
static bool
lower_shfl(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   static const char *const modes[] = { "up", "down", "bfly", "idx" };
   struct ptx_nir_ty ty32 = { 32, false, false };
   nir_builder *bld = &ctx->b;
   nir_def *a, *delta, *c, *lane, *clamp, *seg, *maxl, *minl, *j, *ok;
   unsigned mode = ARRAY_SIZE(modes), i, k;
   bool sync = false, have_b32 = false;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];

      if (!strcmp(m, "sync")) {
         sync = true;
         continue;
      }
      if (!strcmp(m, "b32")) {
         have_b32 = true;
         continue;
      }
      for (k = 0; k < ARRAY_SIZE(modes); k++) {
         if (!strcmp(m, modes[k]) && mode == ARRAY_SIZE(modes))
            mode = k;
      }
      if (mode == ARRAY_SIZE(modes) || strcmp(m, modes[mode])) {
         fail(ctx, insn->line, "the modifier %s of the instruction shfl is "
                               "not supported", m);
         return false;
      }
   }

   if (!sync || !have_b32 || mode == ARRAY_SIZE(modes)) {
      fail(ctx, insn->line, "the instruction shfl needs .sync and a mode "
                            "(.up, .down, .bfly or .idx) and the type .b32");
      return false;
   }

   if (!check_form(ctx, insn, 5, true))
      return false;

   a = operand_value(ctx, &insn->operands[1], &ty32, insn);
   delta = operand_value(ctx, &insn->operands[2], &ty32, insn);
   c = operand_value(ctx, &insn->operands[3], &ty32, insn);
   /* The member mask is read and not used. */
   if (!a || !delta || !c ||
       !operand_value(ctx, &insn->operands[4], &ty32, insn))
      return false;

   lane = lane_id(ctx);
   clamp = nir_iand_imm(bld, c, 31);
   seg = nir_iand_imm(bld, nir_ushr_imm(bld, c, 8), 31);
   maxl = nir_ior(bld, nir_iand(bld, lane, seg),
                  nir_iand(bld, clamp, nir_inot(bld, seg)));
   minl = nir_iand(bld, lane, seg);

   switch (mode) {
   case 0: /* up */
      j = nir_isub(bld, lane, nir_umin(bld, delta, nir_imm_int(bld, 32)));
      ok = nir_ige(bld, j, minl);
      break;
   case 1: /* down */
      j = nir_iadd(bld, lane, nir_umin(bld, delta, nir_imm_int(bld, 32)));
      ok = nir_uge(bld, maxl, j);
      break;
   case 2: /* bfly */
      j = nir_ixor(bld, lane, delta);
      ok = nir_uge(bld, maxl, j);
      break;
   default: /* idx */
      j = nir_ior(bld, nir_iand(bld, delta, nir_inot(bld, seg)), minl);
      ok = nir_uge(bld, maxl, j);
      break;
   }

   return store_to_reg(ctx, insn->operands[0].name,
                       nir_shuffle(bld, a, nir_bcsel(bld, ok, j, lane)),
                       insn->line);
}

/* The atomic operations of PTX and the NIR operation of each form. */
static const struct {
   const char *name;
   nir_atomic_op sop, uop, fop; /* signed, unsigned and float forms */
} ptx_nir_atomics[] = {
   { "add", nir_atomic_op_iadd, nir_atomic_op_iadd, nir_atomic_op_fadd },
   { "min", nir_atomic_op_imin, nir_atomic_op_umin, 0 },
   { "max", nir_atomic_op_imax, nir_atomic_op_umax, 0 },
   { "and", nir_atomic_op_iand, nir_atomic_op_iand, 0 },
   { "or", nir_atomic_op_ior, nir_atomic_op_ior, 0 },
   { "xor", nir_atomic_op_ixor, nir_atomic_op_ixor, 0 },
   { "exch", nir_atomic_op_xchg, nir_atomic_op_xchg, 0 },
   { "cas", nir_atomic_op_cmpxchg, nir_atomic_op_cmpxchg, 0 },
};

/* What the modifiers of an atom or a red say. */
struct ptx_nir_atom {
   unsigned op; /* an index of ptx_nir_atomics, or the count when none */
   struct ptx_nir_ty ty;
   bool have_ty, acquire, release, sys;
   enum ptx_nir_space space;
   mesa_scope scope;
};

/* The atomic operation a modifier names, or the count of them. */
static unsigned
atomic_of_modifier(const char *m)
{
   unsigned k;

   for (k = 0; k < ARRAY_SIZE(ptx_nir_atomics); k++) {
      if (!strcmp(m, ptx_nir_atomics[k].name))
         break;
   }
   return k;
}

static bool
parse_atom_mods(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                struct ptx_nir_atom *a)
{
   unsigned i;

   a->op = ARRAY_SIZE(ptx_nir_atomics);
   a->space = PTX_NIR_NSPACES;
   a->scope = SCOPE_DEVICE;
   a->have_ty = a->acquire = a->release = a->sys = false;

   for (i = 0; i < insn->nmodifiers; i++) {
      const char *m = insn->modifiers[i];
      mesa_scope s;
      bool is_sys;

      if (space_of_modifier(m, &a->space) || !strcmp(m, "relaxed")) {
         continue;
      } else if (!strcmp(m, "acquire")) {
         a->acquire = true;
      } else if (!strcmp(m, "release")) {
         a->release = true;
      } else if (!strcmp(m, "acq_rel")) {
         a->acquire = a->release = true;
      } else if (scope_of_modifier(m, &s, &is_sys)) {
         a->scope = s;
         a->sys = is_sys;
      } else if (ty_of_modifier(m, &a->ty)) {
         a->have_ty = true;
      } else if (atomic_of_modifier(m) < ARRAY_SIZE(ptx_nir_atomics)) {
         a->op = atomic_of_modifier(m);
      } else {
         fail(ctx, insn->line, "the atomic operation or modifier %s of the "
                               "instruction %s is not supported yet", m,
              insn->opcode);
         return false;
      }
   }

   return true;
}

/* Does the form of the atomic exist: its space, width and scope? */
static bool
check_atom_form(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                const struct ptx_nir_atom *a)
{
   if (a->op == ARRAY_SIZE(ptx_nir_atomics) || !a->have_ty) {
      fail(ctx, insn->line, "the instruction %s needs an operation and a "
                            "type", insn->opcode);
   } else if (a->space != PTX_NIR_GLOBAL && a->space != PTX_NIR_SHARED) {
      fail(ctx, insn->line, "the instruction %s needs .global or .shared: an "
                            "atomic of another memory is not supported",
           insn->opcode);
   } else if (a->ty.bits != 32 && a->ty.bits != 64) {
      fail(ctx, insn->line, "the instruction %s works on 32 and 64 bits, not "
                            "%u", insn->opcode, a->ty.bits);
   } else if (a->sys && (a->acquire || a->release)) {
      fail(ctx, insn->line, "the scope .sys of %s with an acquire or a "
                            "release is not supported: NIR has no system "
                            "scope", insn->opcode);
   } else if (a->ty.is_float && strcmp(ptx_nir_atomics[a->op].name, "add")) {
      fail(ctx, insn->line, "the operation %s is not supported on floats",
           ptx_nir_atomics[a->op].name);
   }

   return !ctx->failed;
}

/* The operands of the atomic: the destination, the address and the values. */
static bool
check_atom_operands(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                    const struct ptx_nir_atom *a, bool is_red, unsigned nsrc)
{
   unsigned first = is_red ? 0 : 1;

   if (insn->noperands != first + 1 + nsrc) {
      fail(ctx, insn->line, "the instruction %s %s takes %u operands, not %u",
           insn->opcode, ptx_nir_atomics[a->op].name, first + 1 + nsrc,
           insn->noperands);
   } else if (!is_red && insn->operands[0].kind != PTX_OPERAND_REG) {
      fail(ctx, insn->line, "the first operand of the instruction %s is not "
                            "a register", insn->opcode);
   } else if (insn->operands[first].kind != PTX_OPERAND_ADDRESS) {
      fail(ctx, insn->line, "the instruction %s does not name an address",
           insn->opcode);
   }

   return !ctx->failed;
}

/*
 * atom and red: an atomic read-modify-write of global or shared memory.
 * red is atom without the old value.  The semantic of the ISA (.release,
 * .acquire, .acq_rel) is a fence before, after or around the atomic;
 * .relaxed and none are the atomic alone.  The atomic is made at the scope
 * of the device whatever the scope says, which is enough for .cta and .gpu;
 * at .sys only a relaxed atomic is taken.
 */
static bool
lower_atom(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   bool is_red = !strcmp(insn->opcode, "red");
   unsigned first = is_red ? 0 : 1; /* the operand of the address */
   struct ptx_nir_atom a;
   nir_atomic_op aop;
   unsigned nsrc;
   nir_def *addr, *value, *cmp = NULL, *res;
   nir_variable_mode mode;
   nir_builder *bld = &ctx->b;

   if (!parse_atom_mods(ctx, insn, &a) || !check_atom_form(ctx, insn, &a))
      return false;

   if (a.ty.is_float)
      aop = ptx_nir_atomics[a.op].fop;
   else
      aop = a.ty.is_signed ? ptx_nir_atomics[a.op].sop
                           : ptx_nir_atomics[a.op].uop;

   nsrc = aop == nir_atomic_op_cmpxchg ? 2 : 1;
   if (!check_atom_operands(ctx, insn, &a, is_red, nsrc))
      return false;

   addr = address_value(ctx, &insn->operands[first], insn);
   value = operand_value(ctx, &insn->operands[first + 1], &a.ty, insn);
   if (nsrc == 2)
      cmp = operand_value(ctx, &insn->operands[first + 2], &a.ty, insn);
   if (!addr || !value || (nsrc == 2 && !cmp))
      return false;

   mode = a.space == PTX_NIR_SHARED ? nir_var_mem_shared : nir_var_mem_global;
   if (a.release)
      emit_barrier(ctx, SCOPE_NONE, a.scope, NIR_MEMORY_RELEASE, mode);

   if (a.space == PTX_NIR_SHARED) {
      nir_def *off = nir_u2u32(bld, addr);

      if (nsrc == 2)
         res = nir_shared_atomic_swap(bld, a.ty.bits, off, value, cmp,
                                      .base = 0, .atomic_op = aop);
      else
         res = nir_shared_atomic(bld, a.ty.bits, off, value, .base = 0,
                                 .atomic_op = aop);
   } else if (nsrc == 2) {
      res = nir_global_atomic_swap(bld, a.ty.bits, addr, value, cmp,
                                   .atomic_op = aop);
   } else {
      res = nir_global_atomic(bld, a.ty.bits, addr, value, .atomic_op = aop);
   }

   if (a.acquire)
      emit_barrier(ctx, SCOPE_NONE, a.scope, NIR_MEMORY_ACQUIRE, mode);

   return is_red ? true : store_to_reg(ctx, insn->operands[0].name, res,
                                       insn->line);
}

/* A new block at the end of the body of the function. */
static nir_block *
new_block(struct ptx_nir_ctx *ctx)
{
   nir_block *block = nir_block_create(ctx->impl);

   block->cf_node.parent = &ctx->impl->cf_node;
   exec_list_push_tail(&ctx->impl->body, &block->cf_node.node);
   return block;
}

/* The block a label names. */
static nir_block *
find_label(struct ptx_nir_ctx *ctx, const char *name)
{
   return hash_find(ctx->labels, name);
}

/* bra: the jump to a label. */
static bool
lower_branch(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   nir_block *target;

   if (!check_form(ctx, insn, 1, false))
      return false;

   target = find_label(ctx, insn->operands[0].name);
   if (!target) {
      fail(ctx, insn->line, "the label %s is not defined",
           insn->operands[0].name);
      return false;
   }

   nir_goto(&ctx->b, target);
   ctx->block = NULL;
   return true;
}

/*
 * ret: the end of a function.  In a function that a call inlined, the end of
 * the function is the block that goes on after the call.
 */
static bool
lower_return(struct ptx_nir_ctx *ctx)
{
   if (ctx->ret_block)
      nir_goto(&ctx->b, ctx->ret_block);
   else
      nir_jump(&ctx->b, nir_jump_return);
   ctx->block = NULL;
   return true;
}

/* The instructions that have a lowering of their own, by name. */
static const struct {
   const char *names[6]; /* the opcodes the lowering takes, NULL ends them */
   bool (*lower)(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn);
} ptx_nir_insns[] = {
   { { "mov", "cvta" }, lower_mov },
   { { "and", "or", "xor", "not", "shl", "shr" }, lower_bitwise },
   { { "setp" }, lower_setp },
   { { "cvt" }, lower_cvt },
   { { "ld", "st" }, lower_mem },
   { { "bra" }, lower_branch },
   { { "bar", "barrier" }, lower_bar },
   { { "membar", "fence" }, lower_fence },
   { { "atom", "red" }, lower_atom },
   { { "shfl" }, lower_shfl },
   { { "call" }, lower_call },
};

/* The instruction of a statement, without its guard. */
static bool
lower_unguarded(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *op = insn->opcode;
   const struct ptx_nir_op *arith;
   unsigned i, j;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_insns); i++) {
      for (j = 0; j < ARRAY_SIZE(ptx_nir_insns[i].names) &&
                  ptx_nir_insns[i].names[j]; j++) {
         if (!strcmp(op, ptx_nir_insns[i].names[j]))
            return ptx_nir_insns[i].lower(ctx, insn);
      }
   }

   arith = op_of_name(ptx_nir_ariths, ARRAY_SIZE(ptx_nir_ariths), op);
   if (arith)
      return lower_arith(ctx, insn, arith);

   if (!strcmp(op, "ret"))
      return lower_return(ctx);

   fail(ctx, insn->line, "the instruction %s is not supported yet", op);
   return false;
}

/*
 * A guarded instruction runs only when its predicate holds: a jump on the
 * predicate goes to a block that holds the instruction, or past it to the
 * block that goes on.  This is the same for every instruction, a bra and a
 * ret included: they jump or leave inside the block of the guard.
 */
static bool
lower_guarded(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_reg *reg = find_reg(ctx, insn->guard);
   nir_def *value, *cond;
   nir_block *body, *cont;

   if (!reg) {
      fail(ctx, insn->line, "the register %s is not declared", insn->guard);
      return false;
   }

   value = nir_load_var(&ctx->b, reg->var);
   if (insn->guard_neg)
      cond = nir_ieq(&ctx->b, value, nir_imm_int(&ctx->b, 0));
   else
      cond = nir_ine(&ctx->b, value, nir_imm_int(&ctx->b, 0));

   body = new_block(ctx);
   cont = new_block(ctx);
   nir_goto_if(&ctx->b, body, cond, cont);

   ctx->block = body;
   ctx->b.cursor = nir_after_block(body);
   if (!lower_unguarded(ctx, insn))
      return false;

   /* The instruction may have jumped or left: then nothing falls through. */
   if (ctx->block)
      nir_goto(&ctx->b, cont);

   ctx->block = cont;
   ctx->b.cursor = nir_after_block(cont);
   return true;
}

/* The instruction of a statement. */
static bool
lower_insn(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   if (insn->guard)
      return lower_guarded(ctx, insn);

   return lower_unguarded(ctx, insn);
}

/* The variables of the registers a declaration names. */
static bool
declare_regs(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
             unsigned line)
{
   struct ptx_nir_ty ty;
   unsigned count, i;

   if (!ty_of_ptx_type(decl->type, &ty)) {
      fail(ctx, line, "the type of the register %s is not supported yet",
           decl->name);
      return false;
   }

   count = decl->param_count ? decl->param_count : 1;
   for (i = 0; i < count; i++) {
      const struct glsl_type *type = glsl_type_of_access(&ty);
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
            fail(ctx, stmt->line, "the scope of the block at line %u is not "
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

/* The labels of a body get a block each. */
static bool
make_labels(struct ptx_nir_ctx *ctx, const struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < flat->nstmts; i++) {
      const struct ptx_stmt *stmt = flat->stmts[i];

      if (stmt->kind != PTX_STMT_LABEL)
         continue;

      if (find_label(ctx, stmt->u.label)) {
         fail(ctx, stmt->line, "the label %s is defined twice", stmt->u.label);
         return false;
      }

      _mesa_hash_table_insert(ctx->labels, stmt->u.label,
                              nir_block_create(ctx->impl));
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
         nir_block *label = find_label(ctx, stmt->u.label);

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
         ctx->block = new_block(ctx);
         ctx->b.cursor = nir_after_block(ctx->block);
      }

      ctx->scope = flat->scopes[i];
      if (!lower_insn(ctx, &stmt->u.insn))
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
static bool
lower_function_body(struct ptx_nir_ctx *ctx,
                    const struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   struct ptx_nir_flat flat;
   unsigned n;

   ctx->layout = layout;
   ctx->scope = layout->scope;
   ctx->regs = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->labels = _mesa_string_hash_table_create(ctx->mem_ctx);

   if (!declare_body(ctx, func->stmts, func->nstmts))
      return false;

   n = count_flat(func->stmts, func->nstmts);
   flat.stmts = ralloc_array(ctx->mem_ctx, const struct ptx_stmt *, n ? n : 1);
   flat.scopes = ralloc_array(ctx->mem_ctx, const struct ptx_nir_scope *,
                              n ? n : 1);
   flat.nstmts = 0;
   flatten_body(ctx, func->stmts, func->nstmts, layout->scope, &flat);
   if (ctx->failed)
      return false;

   return make_labels(ctx, &flat) && lower_body(ctx, &flat);
}

/* The function of the module. */
static bool
lower_func(struct ptx_nir_ctx *ctx, const struct ptx_nir_layout *layout)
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

   if (!lower_function_body(ctx, layout))
      return false;

   end_blocks(ctx);

   return true;
}

/*
 * call: the function is built where the call stands.  The objects the call
 * names are the caller's .param objects: the parameters and the return
 * values of the function become those objects (the names of the function
 * stand for the objects of the call), so a store of the caller is what the
 * function reads, and what the function stores is what the caller reads
 * after the call.  A ret of the function goes to the block after the call.
 * A function that calls itself, or calls one that calls it, is refused
 * before the build (scan_calls), so the inlining ends.
 */
static bool
bind_formals(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
             const struct ptx_decl *formals, unsigned nformals,
             const struct ptx_operand *list, const char *what,
             const char *callee, struct hash_table *aliases)
{
   unsigned n = list ? list->nelems : 0, i;

   if (n != nformals) {
      fail(ctx, insn->line, "the call of %s gives %u %s%s and the function "
                            "takes %u", callee, n, what, n == 1 ? "" : "s",
           nformals);
      return false;
   }

   for (i = 0; i < n; i++) {
      const struct ptx_operand *arg = &list->elems[i];
      const struct ptx_nir_symbol *actual;
      struct ptx_nir_symbol *sym;
      uint64_t size;
      unsigned align;

      if (arg->kind != PTX_OPERAND_SYMBOL) {
         fail(ctx, insn->line, "the %s %u of the call of %s is not a .param "
                               "object: a register or a constant is not "
                               "supported", what, i, callee);
         return false;
      }

      actual = param_object(ctx, arg);
      if (!actual) {
         fail(ctx, insn->line, "the %s %s of the call of %s is not a .param "
                               "object of the caller", what, arg->name, callee);
         return false;
      }

      if (!decl_geometry(ctx, &formals[i], insn->line, "parameter", &size,
                         &align))
         return false;

      if (size != actual->size) {
         fail(ctx, insn->line, "the %s %s of the call of %s takes %llu bytes "
                               "and %s of the function takes %llu",
              what, arg->name, callee, (unsigned long long)actual->size,
              formals[i].name, (unsigned long long)size);
         return false;
      }

      sym = rzalloc(ctx->mem_ctx, struct ptx_nir_symbol);
      *sym = *actual;
      _mesa_hash_table_insert(aliases, formals[i].name, sym);
   }

   return true;
}

/* The most functions that are inlined into one another. */
#define PTX_NIR_MAX_CALL_DEPTH 64

static bool
lower_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   struct ptx_nir_call call;
   const struct ptx_func *callee;
   const struct ptx_nir_layout *layout = NULL, *saved_layout = ctx->layout;
   const struct ptx_nir_scope *saved_scope = ctx->scope;
   struct hash_table *saved_regs = ctx->regs, *saved_labels = ctx->labels;
   struct hash_table *saved_aliases = ctx->aliases, *aliases;
   nir_block *saved_ret = ctx->ret_block, *cont;
   unsigned i;
   int target;

   if (!parse_call(ctx, insn, &call))
      return false;

   target = find_func(ctx, call.callee);
   if (target < 0 || !ctx->module->funcs[target].has_body) {
      fail(ctx, insn->line, "the function %s is not defined in the module",
           call.callee);
      return false;
   }
   callee = &ctx->module->funcs[target];

   for (i = 0; i < ctx->nlayouts; i++) {
      if (ctx->layouts[i].func == callee)
         layout = &ctx->layouts[i];
   }
   if (!layout) {
      fail(ctx, insn->line, "internal error: the function %s has no layout",
           call.callee);
      return false;
   }
   if (ctx->call_depth >= PTX_NIR_MAX_CALL_DEPTH) {
      fail(ctx, insn->line, "the call of %s is nested too deep: the limit is "
                            "%u calls", call.callee, PTX_NIR_MAX_CALL_DEPTH);
      return false;
   }

   aliases = _mesa_string_hash_table_create(ctx->mem_ctx);
   if (!bind_formals(ctx, insn, callee->ret_params, callee->nret_params,
                     call.rets, "return value", call.callee, aliases) ||
       !bind_formals(ctx, insn, callee->params, callee->nparams, call.args,
                     "argument", call.callee, aliases))
      return false;

   cont = nir_block_create(ctx->impl);
   ctx->aliases = aliases;
   ctx->ret_block = cont;
   ctx->call_depth++;

   if (!lower_function_body(ctx, layout))
      return false;

   /* The end of the body falls into the block after the call. */
   if (ctx->block)
      nir_goto(&ctx->b, cont);

   ctx->call_depth--;
   ctx->layout = saved_layout;
   ctx->scope = saved_scope;
   ctx->regs = saved_regs;
   ctx->labels = saved_labels;
   ctx->aliases = saved_aliases;
   ctx->ret_block = saved_ret;

   cont->cf_node.parent = &ctx->impl->cf_node;
   exec_list_push_tail(&ctx->impl->body, &cont->cf_node.node);
   ctx->b.cursor = nir_after_block(cont);
   ctx->block = cont;
   return true;
}

/*
 * The size and the alignment of an object of the module, in bytes.  The
 * parameters and the objects take their room the same way: an array takes
 * its count times the size of its type, and a scalar takes one.  The what is
 * "object" or "parameter", for the messages.
 */
static bool
decl_geometry(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl,
              unsigned line, const char *what, uint64_t *size,
              unsigned *align)
{
   struct ptx_nir_ty ty;
   const char *why = "";

   if (!ty_of_ptx_type(decl->type, &ty)) {
      fail(ctx, line, "the type of the %s %s is not supported yet", what,
           decl->name);
      return false;
   }

   /* CloudBSD fork: one source of sizes, shared with nvptx-compile. */
   if (!ptx_decl_geometry(decl, size, align, &why)) {
      fail(ctx, line, "the %s %s has no size: %s", what, decl->name, why);
      return false;
   }

   return true;
}

/* Take room in a state space: the offset of the room. */
static uint64_t
take_room(struct ptx_nir_arena *arena, uint64_t size, unsigned align)
{
   uint64_t offset = align64(arena->used, align);

   arena->used = offset + size;
   return offset;
}

/*
 * The declaration of an object: it takes room in its space and is known by
 * its name in the scope it is given, the one of the module or the one of the
 * block of a function that declares it.
 *
 * CloudBSD fork: a .param object of a call lives in local memory (the
 * caller and the callee both see it there).  An "extern .shared" array has
 * no size: it is put at the end of the static shared memory when the layout
 * is done (layout_dynamic_shared).
 */
static bool
layout_decl(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line,
            struct ptx_nir_scope *scope)
{
   enum ptx_nir_space space;
   struct ptx_nir_symbol *sym;
   uint64_t size = 0;
   unsigned align = 1;
   bool dynamic = false;

   switch (decl->space) {
   case PTX_SPACE_SHARED:
      space = PTX_NIR_SHARED;
      break;
   case PTX_SPACE_LOCAL:
   case PTX_SPACE_PARAM:
      space = PTX_NIR_LOCAL;
      break;
   default:
      /* The other spaces hold no object. */
      return true;
   }

   if (decl->unsized && decl->space == PTX_SPACE_SHARED) {
      struct ptx_nir_ty ty;

      if (decl->linkage != PTX_LINKAGE_EXTERN) {
         fail(ctx, line, "the object %s has no size: an array without a size "
                         "is the dynamic shared memory, which is declared "
                         ".extern .shared", decl->name);
         return false;
      }
      if (!ty_of_ptx_type(decl->type, &ty)) {
         fail(ctx, line, "the type of the object %s is not supported yet",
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
         fail(ctx, line, "the alignment %u of the object %s is not a power "
                         "of two", decl->align, decl->name);
         return false;
      }
      align = MAX2(decl->align, (ty.bits + 7) / 8);
   } else if (!decl_geometry(ctx, decl, line, "object", &size, &align)) {
      return false;
   }

   if (hash_find(scope->symbols, decl->name)) {
      fail(ctx, line, "the object %s is declared twice", decl->name);
      return false;
   }

   sym = rzalloc(ctx->mem_ctx, struct ptx_nir_symbol);
   sym->size = size;
   sym->is_param = decl->space == PTX_SPACE_PARAM;
   if (dynamic) {
      ctx->dyn = reralloc(ctx->mem_ctx, ctx->dyn, struct ptx_nir_symbol *,
                          ctx->ndyn + 1);
      ctx->dyn[ctx->ndyn++] = sym;
      ctx->dyn_align = MAX2(ctx->dyn_align, align);
   } else {
      sym->offset = take_room(&ctx->arenas[space], size, align);
   }
   _mesa_hash_table_insert(scope->symbols, decl->name, sym);
   remember_decl(ctx, decl->name, line);

   return true;
}

/* The declarations of a body of a function. */
static bool
layout_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
            unsigned nstmts, struct ptx_nir_scope *scope)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      switch (stmt->kind) {
      case PTX_STMT_DECL:
         if (!layout_decl(ctx, &stmt->u.decl, stmt->line, scope))
            return false;
         break;

      case PTX_STMT_SCOPE: {
         struct ptx_nir_scope *inner = scope_create(ctx, scope);

         _mesa_hash_table_insert(ctx->scope_of, stmt, inner);
         if (!layout_body(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts,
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
 * function the objects of its caller instead (lower_call).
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

      if (!decl_geometry(ctx, decl, decl->line, "parameter", &size, &align))
         return false;

      sym = rzalloc(ctx->mem_ctx, struct ptx_nir_symbol);
      sym->size = size;
      sym->is_param = true;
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
static bool
layout_params(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout)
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

      if (!ty_of_ptx_type(func->params[i].type, &ty)) {
         fail(ctx, func->params[i].line,
              "the type of the parameter %s is not supported yet",
              func->params[i].name);
         return false;
      }
   }

   slots = ralloc_array(ctx->mem_ctx, struct ptx_param_slot,
                        func->nparams ? func->nparams : 1);
   if (!ptx_param_layout(func->params, func->nparams, slots, &total, err,
                         sizeof(err))) {
      fail(ctx, func->line, "%s", err);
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
         fail(ctx, func->params[i].line, "the parameter %s is at the offset "
               "%llu and the layout says %llu", func->params[i].name,
               (unsigned long long)*offset,
               (unsigned long long)slots[i].offset);
         return false;
      }

      _mesa_hash_table_insert(layout->params, func->params[i].name, offset);
      remember_decl(ctx, func->params[i].name, func->params[i].line);
   }

   return true;
}

/* The names of the spaces, for the messages. */
static const char *const ptx_nir_space_names[PTX_NIR_NSPACES] = {
   [PTX_NIR_PARAM] = "param",
   [PTX_NIR_GLOBAL] = "global",
   [PTX_NIR_SHARED] = "shared",
   [PTX_NIR_LOCAL] = "local",
};

/*
 * A space whose array NIR sizes in 32 bits must fit in them.  The owner is
 * the function whose objects took the room, or NULL for the module scope.
 */
static bool
check_room(struct ptx_nir_ctx *ctx, const struct ptx_func *owner,
           unsigned line)
{
   unsigned s;

   for (s = 0; s < PTX_NIR_NSPACES; s++) {
      if (s == PTX_NIR_GLOBAL || ctx->arenas[s].used <= PTX_NIR_MAX_SPACE_BYTES)
         continue;

      fail(ctx, line, "the %s space of %llu bytes is too large for %s %s: "
                      "the limit is %llu bytes", ptx_nir_space_names[s],
           (unsigned long long)ctx->arenas[s].used,
           !owner ? "the" : owner->is_entry ? "the kernel" : "the function",
           owner ? owner->name : "module",
           (unsigned long long)PTX_NIR_MAX_SPACE_BYTES);
      return false;
   }

   return true;
}

/*
 * The index of the function of the name in the module, or -1.
 *
 * CloudBSD fork: the names of the functions are in a hash table, so that the
 * walk of the calls does not scan the functions of the module at every call:
 * a module of many functions with many calls made the walk quadratic.
 */
static int
find_func(struct ptx_nir_ctx *ctx, const char *name)
{
   void *data = hash_find(ctx->funcs_by_name, name);

   return data ? (int)(uintptr_t)data - 1 : -1;
}

/*
 * The operands of a call: the return values, the function and the arguments
 * ("call.uni (retval0), f, (param0, param1);").  Only a call of a named
 * function is built: a call through a register has a prototype or a list of
 * targets, which the builder does not take.
 */

static bool
parse_call(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
           struct ptx_nir_call *call)
{
   const struct ptx_operand *op;
   unsigned i = 0;

   memset(call, 0, sizeof(*call));

   if (insn->noperands && insn->operands[0].kind == PTX_OPERAND_LIST)
      call->rets = &insn->operands[i++];

   if (i >= insn->noperands) {
      fail(ctx, insn->line, "the instruction call does not name a function");
      return false;
   }

   op = &insn->operands[i++];
   if (op->kind == PTX_OPERAND_REG) {
      fail(ctx, insn->line, "a call through the register %s is not supported: "
                            "call the function by its name", op->name);
      return false;
   }
   if (op->kind != PTX_OPERAND_SYMBOL) {
      fail(ctx, insn->line, "the instruction call does not name a function");
      return false;
   }
   call->callee = op->name;

   if (i < insn->noperands && insn->operands[i].kind == PTX_OPERAND_LIST)
      call->args = &insn->operands[i++];

   if (i != insn->noperands) {
      fail(ctx, insn->line, "the call of %s has an operand after its "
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
};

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

      if (!parse_call(ctx, &stmt->u.insn, &call))
         return false;

      target = find_func(ctx, call.callee);
      if (target < 0) {
         fail(ctx, stmt->line, "the function %s is not defined in the module",
              call.callee);
         return false;
      }
      if (!module->funcs[target].has_body) {
         fail(ctx, stmt->line, "the function %s has no body in the module: "
                               "linking another module is not supported",
              call.callee);
         return false;
      }
      if (module->funcs[target].is_entry) {
         fail(ctx, stmt->line, "%s is a kernel: a kernel cannot be called",
              call.callee);
         return false;
      }
      if (visit[target] == VISIT_ACTIVE) {
         fail(ctx, stmt->line, "recursion is not supported: %s calls %s, "
                               "which is already being called",
              module->funcs[fidx].name, call.callee);
         return false;
      }
      if (visit[target] == VISIT_NEW) {
         if (depth >= PTX_NIR_MAX_CALL_DEPTH) {
            fail(ctx, stmt->line, "the call of %s is nested too deep: the "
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

/* The layout of one function: its parameters and its objects. */
static bool
layout_func(struct ptx_nir_ctx *ctx, const struct ptx_func *func)
{
   struct ptx_nir_layout *layout = &ctx->layouts[ctx->nlayouts++];

   layout->func = func;
   layout->params = _mesa_string_hash_table_create(ctx->mem_ctx);
   layout->scope = scope_create(ctx, ctx->symbols);
   layout->formals = NULL;

   return layout_params(ctx, layout) &&
          layout_body(ctx, func->stmts, func->nstmts, layout->scope) &&
          check_room(ctx, func, func->line);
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

      if (!layout_func(ctx, func))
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
static bool
layout_module(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   enum ptx_nir_visit *visit;
   unsigned *order, norder = 0, i;

   ctx->nlayouts = 0;
   ctx->layouts = ralloc_array(ctx->mem_ctx, struct ptx_nir_layout,
                               module->nfuncs ? module->nfuncs : 1);
   visit = rzalloc_array(ctx->mem_ctx, enum ptx_nir_visit,
                         module->nfuncs ? module->nfuncs : 1);
   order = ralloc_array(ctx->mem_ctx, unsigned,
                        module->nfuncs ? module->nfuncs : 1);

   for (i = 0; i < module->ndecls; i++) {
      if (!layout_decl(ctx, &module->decls[i], module->decls[i].line,
                       ctx->symbols) ||
          !check_room(ctx, NULL, module->decls[i].line))
         return false;
   }

   if (!scan_module(ctx, module, visit, order, &norder))
      return false;

   for (i = 0; i < norder; i++) {
      if (!layout_func(ctx, &module->funcs[order[i]]))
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
      fail(ctx, module->nfuncs ? module->funcs[0].line : 0,
           "the module has no kernel named %s", ctx->only_entry);
      return false;
   }

   layout_dynamic_shared(ctx);
   return check_room(ctx, NULL, 0);
}

/*
 * The variable that holds a state space.
 *
 * The global space stands for the memory the kernel works on.  Its size is
 * not known when the module is read, so the variable that holds it has the
 * size of a run time array and every access to it uses an index that is only
 * known at run time.  The other spaces are arrays of bytes whose length NIR
 * keeps in 32 bits: layout_module has refused a space that needs more.
 */
static bool
make_arena(struct ptx_nir_ctx *ctx, enum ptx_nir_space space,
           const char *name, nir_variable_mode mode, bool runtime_size,
           unsigned line)
{
   struct ptx_nir_arena *arena = &ctx->arenas[space];
   const struct glsl_type *type;

   arena->mode = mode;

   if (runtime_size) {
      type = glsl_array_type(glsl_uint8_t_type(), 0, 1);
   } else {
      /*
       * CloudBSD fork: the size of the space is the length of the array of
       * the variable, and NIR keeps that length in a signed int.  The check
       * of the room (check_room) has the owner of the space and the line of
       * the declaration that took it; this one is the last word of the
       * builder, and it must not vanish in a release build.
       */
      if (arena->used > PTX_NIR_MAX_SPACE_BYTES) {
         fail(ctx, line, "the %s space of %llu bytes is too large: the limit "
                         "is %llu bytes", ptx_nir_space_names[space],
              (unsigned long long)arena->used,
              (unsigned long long)PTX_NIR_MAX_SPACE_BYTES);
         return false;
      }

      type = glsl_array_type(glsl_uint8_t_type(),
                             arena->used ? (unsigned)arena->used : 1, 1);
   }

   arena->var = nir_variable_create(ctx->shader, mode, type, name);
   return true;
}

/*
 * The work group of the shader.  A shader has one work group size, so the
 * kernels of a module must agree: all of them name the same .reqntid, or the
 * same .maxntid, or none of them names one.  With .reqntid the size is
 * fixed.  Otherwise it is set at launch, and a .maxntid is kept as the bound
 * in the hint the shader info has for the size.
 */
static bool
set_workgroup_size(struct ptx_nir_ctx *ctx)
{
   struct ptx_nir_wg wg = { WG_NONE, { 0, 0, 0 } };
   const struct ptx_func *first = NULL;
   unsigned i, j;

   for (i = 0; i < ctx->nlayouts; i++) {
      const struct ptx_func *func = ctx->layouts[i].func;
      struct ptx_nir_wg mine;

      if (!func->is_entry)
         continue;

      if (!kernel_workgroup(ctx, func, &mine))
         return false;

      if (!first) {
         first = func;
         wg = mine;
         continue;
      }

      if ((mine.kind == WG_NONE) != (wg.kind == WG_NONE)) {
         const struct ptx_func *none = mine.kind == WG_NONE ? func : first;
         const struct ptx_func *named = mine.kind == WG_NONE ? first : func;

         fail(ctx, func->line, "the kernel %s names no work group size but "
                               "the kernel %s does: add .reqntid or .maxntid "
                               "to %s, or remove it from %s", none->name,
              named->name, none->name, named->name);
         return false;
      }

      if (mine.kind != wg.kind) {
         fail(ctx, func->line, "the kernel %s gives its work group size with "
                               "%s and the kernel %s with %s: use the same "
                               "directive in both", func->name,
              mine.kind == WG_EXACT ? ".reqntid" : ".maxntid", first->name,
              wg.kind == WG_EXACT ? ".reqntid" : ".maxntid");
         return false;
      }

      if (memcmp(mine.size, wg.size, sizeof(wg.size))) {
         fail(ctx, func->line, "the kernel %s names the work group size "
                               "%u, %u, %u and the kernel %s names %u, %u, %u",
              func->name, mine.size[0], mine.size[1], mine.size[2],
              first->name, wg.size[0], wg.size[1], wg.size[2]);
         return false;
      }
   }

   ctx->shader->info.workgroup_size_variable = wg.kind != WG_EXACT;
   for (j = 0; j < 3; j++) {
      ctx->shader->info.workgroup_size[j] = wg.kind == WG_EXACT ? wg.size[j] : 0;
      ctx->shader->info.cs.workgroup_size_hint[j] =
         wg.kind == WG_BOUND ? wg.size[j] : 0;
   }

   return true;
}

/*
 * The name of every function of the module, with its index: the walk of the
 * calls looks the callees up in it, so that it does not scan the functions
 * of the module at every call.
 */
static void
build_funcs_by_name(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   unsigned i;

   /* the first function of a name wins, as the scan it replaces did */
   for (i = 0; i < module->nfuncs; i++) {
      if (!hash_find(ctx->funcs_by_name, module->funcs[i].name))
         _mesa_hash_table_insert(ctx->funcs_by_name, module->funcs[i].name,
                                 (void *)(uintptr_t)(i + 1));
   }
}

/* The line of the module: the line of its first function. */
static unsigned
line_of_module(const struct ptx_module *module)
{
   return module && module->nfuncs ? module->funcs[0].line : 0;
}

/*
 * Build the NIR of a PTX module.
 *
 * See ptx_nir.h for what this returns and what it does with diag.
 */
struct nir_shader *
ptx_to_nir(void *mem_ctx, const struct ptx_module *module,
           struct ptx_diag *diag)
{
   return ptx_to_nir_ex(mem_ctx, module, NULL, diag);
}

/*
 * CloudBSD fork: the same build with the choices of a compiler: one kernel
 * of the module alone, and the options of the shader of the back end.
 */
struct nir_shader *
ptx_to_nir_ex(void *mem_ctx, const struct ptx_module *module,
              const struct ptx_nir_params *params, struct ptx_diag *diag)
{
   struct ptx_nir_ctx ctx;
   unsigned i, line;

   memset(&ctx, 0, sizeof(ctx));
   ctx.mem_ctx = mem_ctx;
   ctx.only_entry = params ? params->entry : NULL;
   ctx.out = params ? params->out : NULL;
   ctx.module = module;
   ctx.dyn_align = 1;
   ctx.symbols = scope_create(&ctx, NULL);
   ctx.scope_of = _mesa_pointer_hash_table_create(mem_ctx);
   ctx.declared = _mesa_string_hash_table_create(mem_ctx);
   ctx.funcs_by_name = _mesa_string_hash_table_create(mem_ctx);

   /* The line of the module: the line of its first function. */
   line = line_of_module(module);

   if (!module) {
      fail(&ctx, 0, "there is no module to build");
      goto fail;
   }

   if (module->address_size != 64) {
      fail(&ctx, 0, "the address size %u is not supported yet",
           module->address_size);
      goto fail;
   }

   /* The name of every function of the module, with its index. */
   build_funcs_by_name(&ctx, module);

   if (!layout_module(&ctx, module))
      goto fail;

   ctx.shader = nir_shader_create(mem_ctx, MESA_SHADER_COMPUTE,
                                  params && params->options ? params->options
                                                            : &ptx_nir_options);

   if (!make_arena(&ctx, PTX_NIR_PARAM, "param", nir_var_mem_ssbo, false,
                    line) ||
       !make_arena(&ctx, PTX_NIR_GLOBAL, "global", nir_var_mem_global, true,
                    line) ||
       !make_arena(&ctx, PTX_NIR_SHARED, "shared", nir_var_mem_shared, false,
                    line) ||
       !make_arena(&ctx, PTX_NIR_LOCAL, "local", nir_var_shader_temp, false,
                    line))
      goto fail;

   for (i = 0; i < ctx.nlayouts; i++) {
      /* A plain function is built where it is called, unless the module is
       * built whole. */
      if (ctx.only_entry && !ctx.layouts[i].func->is_entry)
         continue;
      if (!lower_func(&ctx, &ctx.layouts[i]))
         goto fail;
   }

   if (!set_workgroup_size(&ctx))
      goto fail;

   /* CloudBSD fork: the room the kernel takes in the shared and local space. */
   ctx.shader->info.shared_size = (unsigned)ctx.arenas[PTX_NIR_SHARED].used;
   if (ctx.out) {
      ctx.out->dynamic_shared = ctx.ndyn != 0;
      ctx.out->dynamic_shared_offset = ctx.shader->info.shared_size;
      ctx.out->dynamic_shared_align = ctx.dyn_align;
   }
   ctx.shader->scratch_size = (unsigned)ctx.arenas[PTX_NIR_LOCAL].used;

   /* The blocks of the functions are sorted and numbered, so that the NIR
    * can be checked and printed.
    */
   nir_foreach_function(func, ctx.shader) {
      nir_sort_unstructured_blocks(func->impl);
   }

   if (diag) {
      memset(diag, 0, sizeof(*diag));
   }

   return ctx.shader;

fail:
   if (diag) {
      *diag = ctx.diag;
   }

   return NULL;
}
