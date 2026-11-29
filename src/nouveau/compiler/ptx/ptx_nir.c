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

#include <assert.h>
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
};

/* One register of the function being built. */
struct ptx_nir_reg {
   nir_variable *var;
   struct ptx_nir_ty ty;
};

/* One object of the module: a shared or a local array. */
struct ptx_nir_symbol {
   uint64_t offset;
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
};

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

/* The offset of a symbol in the space it lives in. */
static bool
symbol_offset(struct ptx_nir_ctx *ctx, const char *name, uint64_t *offset)
{
   struct ptx_nir_symbol *sym;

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

/* The value of an operand. */
static nir_def *
operand_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
              const struct ptx_nir_ty *ty, unsigned line)
{
   switch (op->kind) {
   case PTX_OPERAND_REG: {
      struct ptx_nir_reg *reg = find_reg(ctx, op->name);

      if (!reg) {
         fail(ctx, line, "the register %s is not declared", op->name);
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
         fail(ctx, line, "the symbol %s is not declared", op->name);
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
              unsigned line)
{
   struct ptx_nir_ty ty = { 64, false, false };
   nir_def *base = operand_value(ctx, op->base, &ty, line);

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
refuse_modifiers(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(ptx_nir_unsupported_mods); i++) {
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

   value = operand_value(ctx, &insn->operands[1], &ty, insn->line);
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

/* The arithmetic of the module: add, sub, mul, mad, div and rem. */
static bool
lower_arith(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
            const struct ptx_nir_op *op)
{
   struct ptx_nir_ty ty;
   struct ptx_nir_ty dst_ty;
   struct ptx_nir_ty src_ty;
   bool wide = has_modifier(insn, "wide");
   nir_def *a, *b, *c = NULL, *r;

   if (!check_form(ctx, insn, op->is_mad ? 4 : 3, true) ||
       !refuse_modifiers(ctx, insn) || !ty_of_insn(ctx, insn, &ty) ||
       !check_arith_form(ctx, insn, op, &ty))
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

   a = operand_value(ctx, &insn->operands[1], &src_ty, insn->line);
   b = operand_value(ctx, &insn->operands[2], &src_ty, insn->line);
   if (!a || !b)
      return false;

   if (op->is_mad) {
      c = operand_value(ctx, &insn->operands[3], &src_ty, insn->line);
      if (!c)
         return false;
   }

   if (wide) {
      a = widen(ctx, a, &src_ty, dst_ty.bits);
      b = widen(ctx, b, &src_ty, dst_ty.bits);
      if (c)
         c = widen(ctx, c, &src_ty, dst_ty.bits);
   }

   r = arith_result(ctx, op, &dst_ty, has_modifier(insn, "hi"), a, b, c);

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

   a = operand_value(ctx, &insn->operands[1], &ty, insn->line);
   b = operand_value(ctx, &insn->operands[2], &ty, insn->line);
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

   if (!check_form(ctx, insn, 2, true) || !refuse_modifiers(ctx, insn))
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

   value = operand_value(ctx, &insn->operands[1], &src, insn->line);
   if (!value)
      return false;

   r = convert_value(ctx, value, &src, &dst);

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

   addr = address_value(ctx, &insn->operands[addr_operand], insn->line);
   if (!addr)
      return false;

   if (is_load) {
      value = nir_load_deref(&ctx->b, deref_of_address(ctx, space, addr, &ty));
      return store_to_reg(ctx, insn->operands[0].name, value, insn->line);
   }

   value = operand_value(ctx, &insn->operands[1], &ty, insn->line);
   if (!value)
      return false;

   nir_store_deref(&ctx->b, deref_of_address(ctx, space, addr, &ty), value, 1);
   return true;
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

/* ret: the end of a function. */
static bool
lower_return(struct ptx_nir_ctx *ctx)
{
   nir_jump(&ctx->b, nir_jump_return);
   ctx->block = NULL;
   return true;
}

/* The instruction of a statement, without its guard. */
static bool
lower_unguarded(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn)
{
   const char *op = insn->opcode;
   const struct ptx_nir_op *arith;

   if (!strcmp(op, "mov") || !strcmp(op, "cvta"))
      return lower_mov(ctx, insn);

   arith = op_of_name(ptx_nir_ariths, ARRAY_SIZE(ptx_nir_ariths), op);
   if (arith)
      return lower_arith(ctx, insn, arith);

   if (!strcmp(op, "setp"))
      return lower_setp(ctx, insn);
   if (!strcmp(op, "cvt"))
      return lower_cvt(ctx, insn);
   if (!strcmp(op, "ld") || !strcmp(op, "st"))
      return lower_mem(ctx, insn);
   if (!strcmp(op, "bra"))
      return lower_branch(ctx, insn);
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

static void
flatten_body(struct ptx_nir_ctx *ctx, const struct ptx_stmt *stmts,
             unsigned nstmts, const struct ptx_nir_scope *scope,
             struct ptx_nir_flat *flat)
{
   unsigned i;

   for (i = 0; i < nstmts; i++) {
      const struct ptx_stmt *stmt = &stmts[i];

      if (stmt->kind == PTX_STMT_SCOPE) {
         flatten_body(ctx, stmt->u.scope.stmts, stmt->u.scope.nstmts,
                      _mesa_hash_table_search(ctx->scope_of, stmt)->data, flat);
         continue;
      }

      if (stmt->kind != PTX_STMT_DECL) {
         flat->scopes[flat->nstmts] = scope;
         flat->stmts[flat->nstmts++] = stmt;
      }
   }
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

/* The function of the module. */
static bool
lower_func(struct ptx_nir_ctx *ctx, const struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   nir_function *function = nir_function_create(ctx->shader, func->name);
   struct ptx_nir_flat flat;
   nir_block *start;
   unsigned n;

   ctx->layout = layout;
   ctx->scope = layout->scope;
   function->is_entrypoint = func->is_entry;
   ctx->impl = nir_function_impl_create(function);
   ctx->impl->structured = false;
   ctx->b = nir_builder_create(ctx->impl);
   ctx->regs = _mesa_string_hash_table_create(ctx->mem_ctx);
   ctx->labels = _mesa_string_hash_table_create(ctx->mem_ctx);

   /*
    * The implementation starts with a link from the start block to the end
    * block.  The body of the function replaces it.
    */
   start = nir_start_block(ctx->impl);
   nir_block_remove_pred(ctx->impl->end_block, start);
   start->successors[0] = NULL;
   ctx->block = start;
   ctx->b.cursor = nir_after_block(start);

   if (!declare_body(ctx, func->stmts, func->nstmts))
      return false;

   n = count_flat(func->stmts, func->nstmts);
   flat.stmts = ralloc_array(ctx->mem_ctx, const struct ptx_stmt *, n ? n : 1);
   flat.scopes = ralloc_array(ctx->mem_ctx, const struct ptx_nir_scope *,
                              n ? n : 1);
   flat.nstmts = 0;
   flatten_body(ctx, func->stmts, func->nstmts, layout->scope, &flat);

   if (!make_labels(ctx, &flat) || !lower_body(ctx, &flat))
      return false;

   end_blocks(ctx);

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
   unsigned bytes;

   if (!ty_of_ptx_type(decl->type, &ty)) {
      fail(ctx, line, "the type of the %s %s is not supported yet", what,
           decl->name);
      return false;
   }

   if (decl->unsized) {
      fail(ctx, line, "the %s %s has no size of its own, which is not "
                      "supported yet", what, decl->name);
      return false;
   }

   bytes = (ty.bits + 7) / 8;
   *size = (uint64_t)(decl->count ? decl->count : 1) * bytes;
   *align = MAX2(decl->align, bytes);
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
 */
static bool
layout_decl(struct ptx_nir_ctx *ctx, const struct ptx_decl *decl, unsigned line,
            struct ptx_nir_scope *scope)
{
   enum ptx_nir_space space;
   struct ptx_nir_symbol *sym;
   uint64_t size;
   unsigned align;

   switch (decl->space) {
   case PTX_SPACE_SHARED:
      space = PTX_NIR_SHARED;
      break;
   case PTX_SPACE_LOCAL:
      space = PTX_NIR_LOCAL;
      break;
   default:
      /* The other spaces hold no object. */
      return true;
   }

   if (!decl_geometry(ctx, decl, line, "object", &size, &align))
      return false;

   if (hash_find(scope->symbols, decl->name)) {
      fail(ctx, line, "the object %s is declared twice", decl->name);
      return false;
   }

   sym = ralloc(ctx->mem_ctx, struct ptx_nir_symbol);
   sym->offset = take_room(&ctx->arenas[space], size, align);
   _mesa_hash_table_insert(scope->symbols, decl->name, sym);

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

/* The parameters of a function take room in the parameter space. */
static bool
layout_params(struct ptx_nir_ctx *ctx, struct ptx_nir_layout *layout)
{
   const struct ptx_func *func = layout->func;
   unsigned i;

   for (i = 0; i < func->nparams; i++) {
      const struct ptx_decl *decl = &func->params[i];
      uint64_t size, *offset;
      unsigned align;

      if (!decl_geometry(ctx, decl, decl->line, "parameter", &size, &align))
         return false;

      offset = ralloc(ctx->mem_ctx, uint64_t);
      *offset = take_room(&ctx->arenas[PTX_NIR_PARAM], size, align);
      _mesa_hash_table_insert(layout->params, decl->name, offset);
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
      if (s == PTX_NIR_GLOBAL || ctx->arenas[s].used <= UINT32_MAX)
         continue;

      fail(ctx, line, "the %s space of %llu bytes is too large for %s %s: "
                      "the limit is %llu bytes", ptx_nir_space_names[s],
           (unsigned long long)ctx->arenas[s].used,
           !owner ? "the" : owner->is_entry ? "the kernel" : "the function",
           owner ? owner->name : "module",
           (unsigned long long)UINT32_MAX);
      return false;
   }

   return true;
}

/*
 * The layout of the module: where the objects and the parameters live.
 *
 * The objects of the module scope come first.  A function then lays out its
 * own parameters and objects from the end of those: the spaces of two
 * functions overlap, because a launch runs one kernel, and a space is as
 * large as the largest of them.
 */
static bool
layout_module(struct ptx_nir_ctx *ctx, const struct ptx_module *module)
{
   uint64_t base[PTX_NIR_NSPACES], high[PTX_NIR_NSPACES];
   unsigned i, s;

   ctx->nlayouts = 0;
   ctx->layouts = ralloc_array(ctx->mem_ctx, struct ptx_nir_layout,
                               module->nfuncs ? module->nfuncs : 1);

   for (i = 0; i < module->ndecls; i++) {
      if (!layout_decl(ctx, &module->decls[i], module->decls[i].line,
                       ctx->symbols) ||
          !check_room(ctx, NULL, module->decls[i].line))
         return false;
   }

   for (s = 0; s < PTX_NIR_NSPACES; s++) {
      base[s] = ctx->arenas[s].used;
      high[s] = ctx->arenas[s].used;
   }

   for (i = 0; i < module->nfuncs; i++) {
      struct ptx_nir_layout *layout = &ctx->layouts[ctx->nlayouts];

      /* CloudBSD fork: one kernel alone, with its own room in the spaces. */
      if (ctx->only_entry &&
          (!module->funcs[i].is_entry ||
           strcmp(module->funcs[i].name, ctx->only_entry) != 0))
         continue;

      ctx->nlayouts++;
      layout->func = &module->funcs[i];
      layout->params = _mesa_string_hash_table_create(ctx->mem_ctx);
      layout->scope = scope_create(ctx, ctx->symbols);

      for (s = 0; s < PTX_NIR_NSPACES; s++)
         ctx->arenas[s].used = base[s];

      if (!layout_params(ctx, layout) ||
          !layout_body(ctx, module->funcs[i].stmts, module->funcs[i].nstmts,
                       layout->scope) ||
          !check_room(ctx, layout->func, layout->func->line))
         return false;

      for (s = 0; s < PTX_NIR_NSPACES; s++)
         high[s] = MAX2(high[s], ctx->arenas[s].used);
   }

   for (s = 0; s < PTX_NIR_NSPACES; s++)
      ctx->arenas[s].used = high[s];

   if (ctx->only_entry && ctx->nlayouts == 0) {
      fail(ctx, 0, "the module has no kernel named %s", ctx->only_entry);
      return false;
   }

   return true;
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
           const char *name, nir_variable_mode mode, bool runtime_size)
{
   struct ptx_nir_arena *arena = &ctx->arenas[space];
   const struct glsl_type *type;

   arena->mode = mode;

   if (runtime_size) {
      type = glsl_array_type(glsl_uint8_t_type(), 0, 1);
   } else {
      /* layout_module has refused a space beyond 32 bits already. */
      assert(arena->used <= UINT32_MAX);
      type = glsl_array_type(glsl_uint8_t_type(),
                             arena->used ? (unsigned)arena->used : 1, 1);
   }

   arena->var = nir_variable_create(ctx->shader, mode, type, name);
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
         fail(ctx, func->line, "the %s size %u of the kernel %s is not between "
                               "1 and %u", directive, out[j], func->name,
              PTX_NIR_MAX_WG_COMPONENT);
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
   unsigned i;

   memset(&ctx, 0, sizeof(ctx));
   ctx.mem_ctx = mem_ctx;
   ctx.only_entry = params ? params->entry : NULL;
   ctx.symbols = scope_create(&ctx, NULL);
   ctx.scope_of = _mesa_pointer_hash_table_create(mem_ctx);

   if (!module) {
      fail(&ctx, 0, "there is no module to build");
      goto fail;
   }

   if (module->address_size != 64) {
      fail(&ctx, 0, "the address size %u is not supported yet",
           module->address_size);
      goto fail;
   }

   if (!layout_module(&ctx, module))
      goto fail;

   ctx.shader = nir_shader_create(mem_ctx, MESA_SHADER_COMPUTE,
                                  params && params->options ? params->options
                                                            : &ptx_nir_options);

   if (!make_arena(&ctx, PTX_NIR_PARAM, "param", nir_var_mem_ssbo, false) ||
       !make_arena(&ctx, PTX_NIR_GLOBAL, "global", nir_var_mem_global, true) ||
       !make_arena(&ctx, PTX_NIR_SHARED, "shared", nir_var_mem_shared, false) ||
       !make_arena(&ctx, PTX_NIR_LOCAL, "local", nir_var_shader_temp, false))
      goto fail;

   for (i = 0; i < ctx.nlayouts; i++) {
      if (!lower_func(&ctx, &ctx.layouts[i]))
         goto fail;
   }

   if (!set_workgroup_size(&ctx))
      goto fail;

   /* CloudBSD fork: the room the kernel takes in the shared and local space. */
   ctx.shader->info.shared_size = (unsigned)ctx.arenas[PTX_NIR_SHARED].used;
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
